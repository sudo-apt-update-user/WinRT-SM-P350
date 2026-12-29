/*
 * Verified, Reversible GPT Partition Type GUID Patcher for Samsung SM-P350
 * (gt5note8wifi / APQ8016) Windows 8.1 RT Bring-Up.
 *
 * Only compiled/invoked when SM_P350_FIX_GPT_GUID is defined.
 *
 * Background (proven on live SM-P350 via CPU1 Tracer v2):
 *   Samsung stock Android GPT tags BOTH "cache" (P26, 0x00664000..0x006C7FFF)
 *   and "userdata" (P28, 0x006E6000..0x01D59FD7) with Linux Filesystem Data
 *   GUID (0FC63DAF-8483-4772-8E79-3D69D8477DE4). Windows 8.1 RT partmgr.sys /
 *   volmgr.sys refuses to mount 0FC63DAF partitions as Windows volumes.
 *
 * Safety Protocol:
 *   1. Validates Primary GPT header (LBA 1), Header CRC32, and Entry Array CRC32.
 *   2. Verifies exact SM-P350 LBAs for "cache" and "userdata" (aborts on any
 *      mismatch). NEVER touches any other partition or LBA boundary.
 *   3. Inspects Backup GPT; if Samsung PIT left Backup GPT missing/stale, safely
 *      synthesizes a spec-compliant Backup GPT ONLY if strictly beyond LastUsableLBA
 *      and userdata EndingLBA (0x01D59FD7) and within Disk->Media->LastBlock.
 *   4. Saves an exact binary backup (\gpt_orig_p350.bin) on the FAT32 ESP and
 *      reads it back byte-for-byte — proving MMCHSWriteBlocks works cleanly on
 *      this eMMC BEFORE touching a single GPT sector.
 *   5. Patches ONLY the 16-byte PartitionTypeGUID of "cache" -> EFI System
 *      (C12A7328-...) and "userdata" -> Basic Data (EBD0A0A2-...), clearing
 *      ReadOnly/Hidden/NoDriveLetter attribute bits on "userdata".
 *   6. Writes Backup GPT FIRST, reads back and verifies byte-for-byte.
 *   7. Only if Backup verified 100%, writes Primary GPT, reads back and
 *      verifies byte-for-byte.
 *   8. Always publishes compact telemetry at 0x80110200 ("GPTF") so CPU1 Tracer
 *      v2 displays the exact step, EFI_STATUS, and GPT header fields live.
 */

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>

#ifdef SM_P350_FIX_GPT_GUID

STATIC CONST EFI_GUID mGuidLinuxData = {
  0x0FC63DAF, 0x8483, 0x4772, { 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 }
};

STATIC CONST EFI_GUID mGuidEfiSystem = {
  0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B }
};

STATIC CONST EFI_GUID mGuidBasicData = {
  0xEBD0A0A2, 0xB9E5, 0x4433, { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 }
};

#define SM_P350_CACHE_FIRST_LBA  0x00664000ULL
#define SM_P350_CACHE_LAST_LBA   0x006C7FFFULL
#define SM_P350_USER_FIRST_LBA   0x006E6000ULL
#define SM_P350_USER_LAST_LBA    0x01D59FD7ULL

#define GPT_TRACER_HANDOFF_PHYS  0x80110200U
#define GPT_TRACER_HANDOFF_MAGIC 0x47505446U /* "GPTF" */
#define GPT_DIAG_HANDOFF_PHYS    0x80110260U
#define GPT_DIAG_HANDOFF_MAGIC   0x47464958U /* "GFIX" */

typedef struct {
  UINT32  Valid;
  UINT32  PartNum;
  UINT32  FirstLba;
  UINT32  LastLba;
  UINT32  TypeD0;
  UINT32  TypeD1;
  UINT32  TypeD2;
  UINT32  TypeD3;
} TRACER_GPT_INFO;

typedef struct {
  UINT32  Magic;     /* "GFIX" */
  UINT32  Step;      /* 1..17 = fail step, 98 = already patched, 99 = success */
  UINT32  Status;    /* low 32 bits of EFI_STATUS */
  UINT32  CntFl;     /* [15:0] = PriNumEntries, [23:16] = flags, [31:24] = esp_sub */
  UINT32  AltLba;    /* PriHdr->AlternateLBA low 32 */
  UINT32  LastBlk;   /* Disk->Media->LastBlock low 32 */
  UINT32  InfoA;     /* step-specific diagnostic A */
  UINT32  InfoB;     /* step-specific diagnostic B */
} GFIX_DIAG_INFO;

/* CntFl flags bits ([23:16]): */
#define GF_FL_PRI_CRC_OK    (1U << 0)
#define GF_FL_BAK_READ_OK   (1U << 1)
#define GF_FL_BAK_HDR_OK    (1U << 2)
#define GF_FL_BAK_ENT_OK    (1U << 3)
#define GF_FL_ESP_BAK_OK    (1U << 4)
#define GF_FL_BAK_WR_OK     (1U << 5)
#define GF_FL_PRI_WR_OK     (1U << 6)
#define GF_FL_SYNTH_BAK     (1U << 7)

STATIC BOOLEAN
GptNameEq (
  IN CONST CHAR16  *Name,
  IN CONST CHAR16  *Target
  )
{
  UINTN i = 0;
  while (Target[i] != L'\0' && i < 36) {
    CHAR16 a = Name[i];
    CHAR16 b = Target[i];
    if (a >= L'A' && a <= L'Z') a = (CHAR16)(a + 32);
    if (b >= L'A' && b <= L'Z') b = (CHAR16)(b + 32);
    if (a != b) return FALSE;
    i++;
  }
  return (Name[i] == L'\0');
}

STATIC UINT32
CalcGptHeaderCrc (
  IN CONST EFI_PARTITION_TABLE_HEADER  *Hdr
  )
{
  UINT8  Tmp[512];
  UINT32 Crc = 0;

  if (Hdr->Header.HeaderSize < 92 || Hdr->Header.HeaderSize > sizeof (Tmp)) {
    return 0;
  }
  CopyMem (Tmp, Hdr, Hdr->Header.HeaderSize);
  ((EFI_PARTITION_TABLE_HEADER *)Tmp)->Header.CRC32 = 0;
  gBS->CalculateCrc32 (Tmp, Hdr->Header.HeaderSize, &Crc);
  return Crc;
}

STATIC VOID
PublishGfixDiag (
  IN CONST GFIX_DIAG_INFO  *Diag
  )
{
  GFIX_DIAG_INFO *Dst = (GFIX_DIAG_INFO *)(UINTN)GPT_DIAG_HANDOFF_PHYS;
  CopyMem (Dst, Diag, sizeof (*Diag));
  Dst->Magic = GPT_DIAG_HANDOFF_MAGIC;
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)GPT_DIAG_HANDOFF_PHYS, 64);
}

STATIC VOID
PublishTracerGptHandoff (
  IN UINT32                     CacheIdx,
  IN CONST EFI_PARTITION_ENTRY  *CacheEnt,
  IN UINT32                     UserIdx,
  IN CONST EFI_PARTITION_ENTRY  *UserEnt
  )
{
  volatile UINT32 *Magic = (volatile UINT32 *)(UINTN)GPT_TRACER_HANDOFF_PHYS;
  TRACER_GPT_INFO *DstCache = (TRACER_GPT_INFO *)(UINTN)(GPT_TRACER_HANDOFF_PHYS + 4U);
  TRACER_GPT_INFO *DstUser  = (TRACER_GPT_INFO *)(UINTN)(GPT_TRACER_HANDOFF_PHYS + 4U + sizeof (TRACER_GPT_INFO));
  CONST UINT32    *Cg = (CONST UINT32 *)&CacheEnt->PartitionTypeGUID;
  CONST UINT32    *Ug = (CONST UINT32 *)&UserEnt->PartitionTypeGUID;

  DstCache->Valid    = 1U;
  DstCache->PartNum  = CacheIdx + 1U;
  DstCache->FirstLba = (UINT32)CacheEnt->StartingLBA;
  DstCache->LastLba  = (UINT32)CacheEnt->EndingLBA;
  DstCache->TypeD0   = Cg[0];
  DstCache->TypeD1   = Cg[1];
  DstCache->TypeD2   = Cg[2];
  DstCache->TypeD3   = Cg[3];

  DstUser->Valid     = 1U;
  DstUser->PartNum   = UserIdx + 1U;
  DstUser->FirstLba  = (UINT32)UserEnt->StartingLBA;
  DstUser->LastLba   = (UINT32)UserEnt->EndingLBA;
  DstUser->TypeD0    = Ug[0];
  DstUser->TypeD1    = Ug[1];
  DstUser->TypeD2    = Ug[2];
  DstUser->TypeD3    = Ug[3];

  *Magic = GPT_TRACER_HANDOFF_MAGIC;
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)GPT_TRACER_HANDOFF_PHYS, 96);
}

STATIC BOOLEAN
SaveAndVerifyBackupOnEsp (
  IN CONST UINT8   *PriHdr512,
  IN CONST UINT8   *PriEntries,
  IN UINTN         EntBytes,
  OUT UINT32       *OutSub,
  OUT EFI_STATUS   *OutStatus,
  OUT UINT32       *OutSz
  )
{
  EFI_STATUS                       Status;
  UINTN                            Count = 0;
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            i;
  UINTN                            TotalLen = 512 + EntBytes;
  UINT8                            *Blob = NULL;
  UINT8                            *Check = NULL;
  BOOLEAN                          Ok = FALSE;

  *OutSub    = 0;
  *OutStatus = EFI_SUCCESS;
  *OutSz     = (UINT32)TotalLen;

  Blob = AllocatePool (TotalLen);
  Check = AllocatePool (TotalLen);
  if (Blob == NULL || Check == NULL) {
    *OutSub = 1;
    *OutStatus = EFI_OUT_OF_RESOURCES;
    goto Done;
  }
  CopyMem (Blob, PriHdr512, 512);
  CopyMem (Blob + 512, PriEntries, EntBytes);

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || Count == 0) {
    *OutSub = 2;
    *OutStatus = Status;
    Print (L"[GPT-FIX] ERR: No FAT32 ESP found for backup (%r)\n", Status);
    goto Done;
  }

  *OutSub = 3; /* Default: no volume had BCD/bootmgfw.efi */
  for (i = 0; i < Count && !Ok; i++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
    EFI_FILE_PROTOCOL               *Root = NULL;
    EFI_FILE_PROTOCOL               *File = NULL;
    EFI_FILE_PROTOCOL               *BootCheck = NULL;
    UINTN                           Sz;

    Status = gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || Fs == NULL) continue;
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || Root == NULL) continue;

    /* Identify the Windows ESP via BCD or bootmgfw.efi */
    Status = Root->Open (Root, &BootCheck, L"\\EFI\\Microsoft\\Boot\\BCD", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      Status = Root->Open (Root, &BootCheck, L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", EFI_FILE_MODE_READ, 0);
    }
    if (EFI_ERROR (Status)) {
      Root->Close (Root);
      continue;
    }
    BootCheck->Close (BootCheck);

    /* Preserve any valid existing original backup without overwriting */
    Status = Root->Open (Root, &File, L"\\gpt_orig_p350.bin", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
    if (!EFI_ERROR (Status)) {
      Sz = TotalLen;
      ZeroMem (Check, TotalLen);
      if (!EFI_ERROR (File->Read (File, &Sz, Check)) && Sz == TotalLen &&
          AsciiStrnCmp ((CONST CHAR8 *)Check, "EFI PART", 8) == 0) {
        Print (L"[GPT-FIX] Existing \\gpt_orig_p350.bin verified (%u B)\n", (UINT32)Sz);
        File->Close (File);
        Root->Close (Root);
        *OutSub = 9;
        *OutStatus = EFI_SUCCESS;
        *OutSz = (UINT32)Sz;
        Ok = TRUE;
        break;
      }
      /* Invalid/partial file: delete before recreating */
      File->Delete (File);
    }

    Status = Root->Open (
                     Root,
                     &File,
                     L"\\gpt_orig_p350.bin",
                     EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                     0
                     );
    if (EFI_ERROR (Status)) {
      *OutSub = 4;
      *OutStatus = Status;
      Print (L"[GPT-FIX] ERR: Create backup failed (%r)\n", Status);
      Root->Close (Root);
      continue;
    }
    Sz = TotalLen;
    Status = File->Write (File, &Sz, Blob);
    if (!EFI_ERROR (Status) && Sz == TotalLen) {
      Status = File->Flush (File);
    }
    File->Close (File);

    if (EFI_ERROR (Status) || Sz != TotalLen) {
      *OutSub = 5;
      *OutStatus = Status;
      *OutSz = (UINT32)Sz;
      Print (L"[GPT-FIX] ERR: Write backup failed (%r, %u/%u)\n", Status, (UINT32)Sz, (UINT32)TotalLen);
      Root->Close (Root);
      continue;
    }

    /* Read-back verification proves eMMC write path works 100% before touching GPT */
    Status = Root->Open (Root, &File, L"\\gpt_orig_p350.bin", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      *OutSub = 6;
      *OutStatus = Status;
    } else {
      Sz = TotalLen;
      ZeroMem (Check, TotalLen);
      Status = File->Read (File, &Sz, Check);
      File->Close (File);
      if (!EFI_ERROR (Status) && Sz == TotalLen && CompareMem (Blob, Check, TotalLen) == 0) {
        Print (L"[GPT-FIX] Backup \\gpt_orig_p350.bin written & verified (%u B)\n", (UINT32)Sz);
        *OutSub = 8;
        *OutStatus = EFI_SUCCESS;
        *OutSz = (UINT32)Sz;
        Ok = TRUE;
      } else {
        *OutSub = 7;
        *OutStatus = Status;
        *OutSz = (UINT32)Sz;
        Print (L"[GPT-FIX] ERR: Backup readback mismatch (%r)\n", Status);
      }
    }
    Root->Close (Root);
  }

Done:
  if (Handles != NULL) FreePool (Handles);
  if (Blob != NULL) FreePool (Blob);
  if (Check != NULL) FreePool (Check);
  return Ok;
}

VOID
PlatformFixWinRtGptTypeGuids (
  VOID
  )
{
  EFI_STATUS                  Status;
  UINTN                       HandleCount = 0;
  EFI_HANDLE                  *Handles = NULL;
  EFI_BLOCK_IO_PROTOCOL       *Disk = NULL;
  UINT8                       *PriHdrBuf = NULL;
  UINT8                       *BakHdrBuf = NULL;
  UINT8                       *PriEntBuf = NULL;
  UINT8                       *BakEntBuf = NULL;
  UINT8                       *VerifyBuf = NULL;
  EFI_PARTITION_TABLE_HEADER  *PriHdr;
  EFI_PARTITION_TABLE_HEADER  *BakHdr;
  UINT32                      EntCount = 0, EntSz = 0, EntCrcBytes = 0, EntDiskBytes = 0, EntSectors = 0;
  UINT32                      CrcCalc;
  UINT32                      CacheIdx = MAX_UINT32;
  UINT32                      UserIdx  = MAX_UINT32;
  EFI_PARTITION_ENTRY         *CacheEnt;
  EFI_PARTITION_ENTRY         *UserEnt;
  BOOLEAN                     BakValid = FALSE;
  UINT32                      Flags = 0;
  UINT32                      EspSub = 0;
  EFI_STATUS                  EspSt = EFI_SUCCESS;
  UINT32                      EspSz = 0;
  GFIX_DIAG_INFO              Diag;
  UINTN                       i;

  ZeroMem (&Diag, sizeof (Diag));
  Diag.Magic = GPT_DIAG_HANDOFF_MAGIC;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status) || HandleCount == 0) {
    Diag.Step = 1; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: No BlockIo handles (%r)\n", Status);
    goto PublishCleanup;
  }

  for (i = 0; i < HandleCount; i++) {
    EFI_BLOCK_IO_PROTOCOL *Blk = NULL;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Blk))) continue;
    if (Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent) continue;
    if (Blk->Media->LogicalPartition || Blk->Media->BlockSize != 512) continue;
    if (Blk->Media->LastBlock < 0x01D00000ULL) continue;
    Disk = Blk;
    break;
  }
  FreePool (Handles);

  if (Disk == NULL) {
    Diag.Step = 2; Diag.InfoA = (UINT32)HandleCount;
    Print (L"[GPT-FIX] ERR: Raw 16GB eMMC handle not found!\n");
    goto StallCleanup;
  }
  Diag.LastBlk = (UINT32)Disk->Media->LastBlock;

  PriHdrBuf = AllocateAlignedPages (1, 4096);
  BakHdrBuf = AllocateAlignedPages (1, 4096);
  if (PriHdrBuf == NULL || BakHdrBuf == NULL) {
    Diag.Step = 3; Diag.Status = (UINT32)EFI_OUT_OF_RESOURCES;
    goto PublishCleanup;
  }

  /* 1. Read & verify Primary GPT Header (LBA 1) */
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, 1, 512, PriHdrBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 3; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Read LBA 1 failed (%r)\n", Status);
    goto StallCleanup;
  }
  PriHdr = (EFI_PARTITION_TABLE_HEADER *)PriHdrBuf;
  Diag.AltLba = (UINT32)PriHdr->AlternateLBA;
  EntCount    = PriHdr->NumberOfPartitionEntries;
  EntSz       = PriHdr->SizeOfPartitionEntry;

  if (PriHdr->Header.Signature != EFI_PTAB_HEADER_ID ||
      PriHdr->Header.HeaderSize != 92 ||
      PriHdr->MyLBA != 1ULL ||
      EntSz != 128 ||
      EntCount < 28 ||
      EntCount > 256) {
    Diag.Step  = 4;
    Diag.InfoA = (PriHdr->Header.HeaderSize & 0xFFFFU) | ((EntSz & 0xFFFFU) << 16);
    Diag.InfoB = (UINT32)PriHdr->MyLBA;
    Print (L"[GPT-FIX] ERR: Unexpected Primary GPT header (cnt=%u sz=%u hsz=%u)\n",
           EntCount, EntSz, PriHdr->Header.HeaderSize);
    goto StallCleanup;
  }
  CrcCalc = CalcGptHeaderCrc (PriHdr);
  if (CrcCalc != PriHdr->Header.CRC32) {
    Diag.Step  = 5;
    Diag.InfoA = CrcCalc;
    Diag.InfoB = PriHdr->Header.CRC32;
    Print (L"[GPT-FIX] ERR: Primary GPT Header CRC mismatch (%08x != %08x)\n", CrcCalc, PriHdr->Header.CRC32);
    goto StallCleanup;
  }
  Flags |= GF_FL_PRI_CRC_OK;

  /* 2. Read & verify Primary Partition Entry Array */
  EntCrcBytes  = EntCount * EntSz;
  EntDiskBytes = ((EntCrcBytes + 511U) / 512U) * 512U;
  EntSectors   = EntDiskBytes / 512U;

  PriEntBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  BakEntBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  VerifyBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  if (PriEntBuf == NULL || BakEntBuf == NULL || VerifyBuf == NULL) {
    Diag.Step = 6; Diag.Status = (UINT32)EFI_OUT_OF_RESOURCES;
    goto PublishCleanup;
  }

  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, PriEntBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 6; Diag.Status = (UINT32)Status;
    Diag.InfoA = (UINT32)PriHdr->PartitionEntryLBA;
    Diag.InfoB = EntDiskBytes;
    Print (L"[GPT-FIX] ERR: Read Primary entries failed (%r)\n", Status);
    goto StallCleanup;
  }
  CrcCalc = 0;
  gBS->CalculateCrc32 (PriEntBuf, EntCrcBytes, &CrcCalc);
  if (CrcCalc != PriHdr->PartitionEntryArrayCRC32) {
    Diag.Step  = 6;
    Diag.InfoA = CrcCalc;
    Diag.InfoB = PriHdr->PartitionEntryArrayCRC32;
    Print (L"[GPT-FIX] ERR: Primary entries CRC mismatch (%08x != %08x)\n",
           CrcCalc, PriHdr->PartitionEntryArrayCRC32);
    goto StallCleanup;
  }

  /* 3. Locate exact SM-P350 "cache" and "userdata" entries */
  for (i = 0; i < EntCount; i++) {
    EFI_PARTITION_ENTRY *P = (EFI_PARTITION_ENTRY *)(PriEntBuf + i * EntSz);
    if (GptNameEq (P->PartitionName, L"cache"))    CacheIdx = (UINT32)i;
    if (GptNameEq (P->PartitionName, L"userdata")) UserIdx  = (UINT32)i;
  }
  if (CacheIdx == MAX_UINT32 || UserIdx == MAX_UINT32) {
    Diag.Step = 7; Diag.InfoA = CacheIdx; Diag.InfoB = UserIdx;
    Print (L"[GPT-FIX] ERR: cache/userdata not found\n");
    goto StallCleanup;
  }

  CacheEnt = (EFI_PARTITION_ENTRY *)(PriEntBuf + CacheIdx * EntSz);
  UserEnt  = (EFI_PARTITION_ENTRY *)(PriEntBuf + UserIdx  * EntSz);
  if (CacheEnt->StartingLBA != SM_P350_CACHE_FIRST_LBA ||
      CacheEnt->EndingLBA   != SM_P350_CACHE_LAST_LBA  ||
      UserEnt->StartingLBA  != SM_P350_USER_FIRST_LBA  ||
      UserEnt->EndingLBA    != SM_P350_USER_LAST_LBA) {
    Diag.Step  = 7;
    Diag.InfoA = (UINT32)CacheEnt->StartingLBA;
    Diag.InfoB = (UINT32)UserEnt->StartingLBA;
    Print (L"[GPT-FIX] ERR: LBA range mismatch! Aborting safely.\n");
    goto StallCleanup;
  }

  if (CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidEfiSystem) &&
      CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidBasicData)) {
    Diag.Step = 98;
    Print (L"[GPT-FIX] Already patched: cache=ESP, userdata=BasicData!\n");
    PublishTracerGptHandoff (CacheIdx, CacheEnt, UserIdx, UserEnt);
    gBS->Stall (1000000);
    goto PublishCleanup;
  }

  if ((!CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidLinuxData) &&
       !CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidEfiSystem)) ||
      (!CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidLinuxData) &&
       !CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidBasicData))) {
    CONST UINT32 *Ug = (CONST UINT32 *)&UserEnt->PartitionTypeGUID;
    Diag.Step  = 7;
    Diag.InfoA = Ug[2];
    Diag.InfoB = Ug[3];
    Print (L"[GPT-FIX] ERR: Unexpected TypeGUID! Aborting safely.\n");
    goto StallCleanup;
  }

  /* 4. Inspect Backup GPT; safely synthesize if Samsung PIT left Backup stale/missing */
  BakHdr = (EFI_PARTITION_TABLE_HEADER *)BakHdrBuf;
  if (PriHdr->AlternateLBA >= 34ULL && PriHdr->AlternateLBA <= Disk->Media->LastBlock) {
    Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->AlternateLBA, 512, BakHdrBuf);
    if (!EFI_ERROR (Status)) {
      Flags |= GF_FL_BAK_READ_OK;
      if (BakHdr->Header.Signature == EFI_PTAB_HEADER_ID &&
          BakHdr->Header.HeaderSize == 92 &&
          BakHdr->MyLBA == PriHdr->AlternateLBA &&
          BakHdr->AlternateLBA == 1ULL &&
          BakHdr->NumberOfPartitionEntries == EntCount &&
          BakHdr->SizeOfPartitionEntry == EntSz &&
          CalcGptHeaderCrc (BakHdr) == BakHdr->Header.CRC32 &&
          BakHdr->PartitionEntryLBA > PriHdr->LastUsableLBA &&
          BakHdr->PartitionEntryLBA + EntSectors <= BakHdr->MyLBA) {
        Flags |= GF_FL_BAK_HDR_OK;
        Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->PartitionEntryLBA, EntDiskBytes, BakEntBuf);
        if (!EFI_ERROR (Status) &&
            BakHdr->PartitionEntryArrayCRC32 == PriHdr->PartitionEntryArrayCRC32 &&
            CompareMem (PriEntBuf, BakEntBuf, EntCrcBytes) == 0) {
          Flags |= GF_FL_BAK_ENT_OK;
          BakValid = TRUE;
        }
      }
    }
  }

  if (!BakValid) {
    UINT64 TargetBakLba = (PriHdr->AlternateLBA <= Disk->Media->LastBlock &&
                           PriHdr->AlternateLBA > PriHdr->LastUsableLBA + EntSectors)
                          ? PriHdr->AlternateLBA
                          : Disk->Media->LastBlock;
    UINT64 TargetBakEntLba = (TargetBakLba > EntSectors) ? (TargetBakLba - EntSectors) : 0ULL;

    if (TargetBakLba > Disk->Media->LastBlock ||
        TargetBakEntLba <= PriHdr->LastUsableLBA ||
        TargetBakEntLba <= SM_P350_USER_LAST_LBA) {
      Diag.Step  = 8;
      Diag.InfoA = (UINT32)PriHdr->LastUsableLBA;
      Diag.InfoB = (UINT32)TargetBakEntLba;
      Print (L"[GPT-FIX] ERR: Unsafe Backup GPT geometry (last=%lu alt=%lu)\n",
             Disk->Media->LastBlock, TargetBakLba);
      goto StallCleanup;
    }

    /* Synthesize spec-compliant Backup GPT header from verified Primary GPT */
    CopyMem (BakHdrBuf, PriHdrBuf, 512);
    BakHdr->MyLBA             = TargetBakLba;
    BakHdr->AlternateLBA      = 1ULL;
    BakHdr->PartitionEntryLBA = TargetBakEntLba;
    PriHdr->AlternateLBA      = TargetBakLba;
    Flags |= GF_FL_SYNTH_BAK;
    Print (L"[GPT-FIX] Note: Samsung Backup GPT missing/stale; rebuilding at LBA %lu\n", TargetBakLba);
  }

  /* 5. Write & verify original Primary GPT backup on FAT32 ESP FIRST */
  if (!SaveAndVerifyBackupOnEsp (PriHdrBuf, PriEntBuf, EntDiskBytes, &EspSub, &EspSt, &EspSz)) {
    Diag.Step   = 9;
    Diag.Status = (UINT32)EspSt;
    Diag.InfoA  = EspSub;
    Diag.InfoB  = EspSz;
    Print (L"[GPT-FIX] ABORTED before touching GPT (ESP backup sub=%u st=%r).\n", EspSub, EspSt);
    goto StallCleanup;
  }
  Flags |= GF_FL_ESP_BAK_OK;

  /* 6. Patch ONLY the 16-byte TypeGUIDs (and clear RO/Hidden/NoDriveLetter bits on userdata) */
  Print (L"[GPT-FIX] Patching P%u(cache)->ESP, P%u(userdata)->BasicData...\n",
         CacheIdx + 1U, UserIdx + 1U);
  CopyGuid (&CacheEnt->PartitionTypeGUID, &mGuidEfiSystem);
  CopyGuid (&UserEnt->PartitionTypeGUID,  &mGuidBasicData);
  UserEnt->Attributes &= ~((1ULL << 60) | (1ULL << 62) | (1ULL << 63));
  CopyMem (BakEntBuf, PriEntBuf, EntDiskBytes);

  CrcCalc = 0;
  gBS->CalculateCrc32 (PriEntBuf, EntCrcBytes, &CrcCalc);
  PriHdr->PartitionEntryArrayCRC32 = CrcCalc;
  BakHdr->PartitionEntryArrayCRC32 = CrcCalc;
  PriHdr->Header.CRC32 = CalcGptHeaderCrc (PriHdr);
  BakHdr->Header.CRC32 = CalcGptHeaderCrc (BakHdr);

  /* 7. Write BACKUP GPT FIRST and verify byte-for-byte */
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, BakHdr->PartitionEntryLBA, EntDiskBytes, BakEntBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 10; Diag.Status = (UINT32)Status;
    Diag.InfoA = (UINT32)BakHdr->PartitionEntryLBA; Diag.InfoB = EntDiskBytes;
    Print (L"[GPT-FIX] ERR: Write Backup entries failed (%r) - Primary untouched!\n", Status);
    goto StallCleanup;
  }
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, BakHdr->MyLBA, 512, BakHdrBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 11; Diag.Status = (UINT32)Status;
    Diag.InfoA = (UINT32)BakHdr->MyLBA;
    Print (L"[GPT-FIX] ERR: Write Backup header failed (%r) - Primary untouched!\n", Status);
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, EntDiskBytes);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->PartitionEntryLBA, EntDiskBytes, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, BakEntBuf, EntDiskBytes) != 0) {
    Diag.Step = 12; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Backup entries readback failed - Primary untouched!\n");
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, 512);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->MyLBA, 512, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, BakHdrBuf, 512) != 0) {
    Diag.Step = 13; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Backup header readback failed - Primary untouched!\n");
    goto StallCleanup;
  }
  Flags |= GF_FL_BAK_WR_OK;

  /* 8. Backup verified 100%! Now write PRIMARY GPT and verify byte-for-byte */
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, PriEntBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 14; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Write Primary entries failed (%r)\n", Status);
    goto StallCleanup;
  }
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, 1, 512, PriHdrBuf);
  if (EFI_ERROR (Status)) {
    Diag.Step = 15; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Write Primary header failed (%r)\n", Status);
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, EntDiskBytes);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, PriEntBuf, EntDiskBytes) != 0) {
    Diag.Step = 16; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Primary entries readback mismatch!\n");
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, 512);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, 1, 512, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, PriHdrBuf, 512) != 0) {
    Diag.Step = 17; Diag.Status = (UINT32)Status;
    Print (L"[GPT-FIX] ERR: Primary header readback mismatch!\n");
    goto StallCleanup;
  }
  Flags |= GF_FL_PRI_WR_OK;

  Diag.Step  = 99;
  Diag.InfoA = CrcCalc;
  Diag.InfoB = (UINT32)BakHdr->MyLBA;
  PublishTracerGptHandoff (CacheIdx, CacheEnt, UserIdx, UserEnt);
  Print (L"[GPT-FIX] SUCCESS! Primary+Backup GPT verified (CRC=%08x). Booting WinRT...\n", CrcCalc);
  gBS->Stall (2000000);
  goto PublishCleanup;

StallCleanup:
  gBS->Stall (3000000);

PublishCleanup:
  Diag.CntFl = (EntCount & 0xFFFFU) | ((Flags & 0xFFU) << 16) | ((EspSub & 0xFFU) << 24);
  PublishGfixDiag (&Diag);

  if (PriHdrBuf != NULL) FreeAlignedPages (PriHdrBuf, 1);
  if (BakHdrBuf != NULL) FreeAlignedPages (BakHdrBuf, 1);
  if (PriEntBuf != NULL) FreeAlignedPages (PriEntBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
  if (BakEntBuf != NULL) FreeAlignedPages (BakEntBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
  if (VerifyBuf != NULL) FreeAlignedPages (VerifyBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
}

#endif /* SM_P350_FIX_GPT_GUID */
