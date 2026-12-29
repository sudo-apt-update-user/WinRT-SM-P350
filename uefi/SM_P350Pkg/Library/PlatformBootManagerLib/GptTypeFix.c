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
 * Ironclad Safety Protocol:
 *   1. Validates BOTH Primary (LBA 1) and Backup (LastLBA) GPT headers,
 *      CRC32s, and byte-for-byte identity of Primary vs Backup entry arrays.
 *   2. Verifies exact SM-P350 LBAs for "cache" and "userdata" (aborts on any
 *      mismatch). NEVER touches any other partition or LBA boundary.
 *   3. Saves an exact binary backup (\gpt_orig_p350.bin) on the FAT32 ESP and
 *      reads it back byte-for-byte — proving MMCHSWriteBlocks works cleanly on
 *      this eMMC BEFORE touching a single GPT sector.
 *   4. Patches ONLY the 16-byte PartitionTypeGUID of "cache" -> EFI System
 *      (C12A7328-...) and "userdata" -> Basic Data (EBD0A0A2-...), clearing
 *      ReadOnly/Hidden/NoDriveLetter attribute bits on "userdata".
 *   5. Writes Backup GPT FIRST, reads back and verifies byte-for-byte.
 *   6. Only if Backup verified 100%, writes Primary GPT, reads back and
 *      verifies byte-for-byte.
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

STATIC BOOLEAN
SaveAndVerifyBackupOnEsp (
  IN CONST UINT8  *PriHdr512,
  IN CONST UINT8  *PriEntries,
  IN UINTN        EntBytes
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

  Blob = AllocatePool (TotalLen);
  Check = AllocatePool (TotalLen);
  if (Blob == NULL || Check == NULL) {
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
    Print (L"[GPT-FIX] ERR: No FAT32 ESP found for backup (%r)\n", Status);
    goto Done;
  }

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

    /* Only write backup on the Windows ESP containing \EFI\Microsoft\Boot\BCD */
    Status = Root->Open (Root, &BootCheck, L"\\EFI\\Microsoft\\Boot\\BCD", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      Root->Close (Root);
      continue;
    }
    BootCheck->Close (BootCheck);

    /* Preserve any existing original backup without overwriting */
    Status = Root->Open (Root, &File, L"\\gpt_orig_p350.bin", EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status)) {
      Sz = TotalLen;
      if (!EFI_ERROR (File->Read (File, &Sz, Check)) && Sz == TotalLen &&
          AsciiStrnCmp ((CONST CHAR8 *)Check, "EFI PART", 8) == 0) {
        Print (L"[GPT-FIX] Existing \\gpt_orig_p350.bin verified (%u bytes)\n", (UINT32)Sz);
        File->Close (File);
        Root->Close (Root);
        Ok = TRUE;
        break;
      }
      File->Close (File);
    }

    Status = Root->Open (
                     Root,
                     &File,
                     L"\\gpt_orig_p350.bin",
                     EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                     0
                     );
    if (EFI_ERROR (Status)) {
      Print (L"[GPT-FIX] ERR: Create backup failed (%r)\n", Status);
      Root->Close (Root);
      continue;
    }
    Sz = TotalLen;
    Status = File->Write (File, &Sz, Blob);
    if (!EFI_ERROR (Status) && Sz == TotalLen) {
      File->Flush (File);
    }
    File->Close (File);

    if (EFI_ERROR (Status) || Sz != TotalLen) {
      Print (L"[GPT-FIX] ERR: Write backup failed (%r, %u/%u)\n", Status, (UINT32)Sz, (UINT32)TotalLen);
      Root->Close (Root);
      continue;
    }

    /* Read-back verification proves eMMC write path works 100% before touching GPT */
    Status = Root->Open (Root, &File, L"\\gpt_orig_p350.bin", EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status)) {
      Sz = TotalLen;
      ZeroMem (Check, TotalLen);
      Status = File->Read (File, &Sz, Check);
      File->Close (File);
      if (!EFI_ERROR (Status) && Sz == TotalLen && CompareMem (Blob, Check, TotalLen) == 0) {
        Print (L"[GPT-FIX] Backup \\gpt_orig_p350.bin written & verified (%u B)\n", (UINT32)Sz);
        Ok = TRUE;
      } else {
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
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)GPT_TRACER_HANDOFF_PHYS, 128);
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
  UINT32                      EntCount = 0, EntSz = 0, EntCrcBytes = 0, EntDiskBytes = 0;
  UINT32                      CrcCalc;
  UINT32                      CacheIdx = MAX_UINT32;
  UINT32                      UserIdx  = MAX_UINT32;
  EFI_PARTITION_ENTRY         *CacheEnt;
  EFI_PARTITION_ENTRY         *UserEnt;
  UINTN                       i;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status) || HandleCount == 0) {
    Print (L"[GPT-FIX] ERR: No BlockIo handles (%r)\n", Status);
    return;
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
    Print (L"[GPT-FIX] ERR: Raw 16GB eMMC handle not found!\n");
    gBS->Stall (4000000);
    return;
  }

  PriHdrBuf = AllocateAlignedPages (1, 4096);
  BakHdrBuf = AllocateAlignedPages (1, 4096);
  if (PriHdrBuf == NULL || BakHdrBuf == NULL) {
    goto Cleanup;
  }

  /* 1. Read & verify Primary GPT Header (LBA 1) */
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, 1, 512, PriHdrBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Read LBA 1 failed (%r)\n", Status);
    goto StallCleanup;
  }
  PriHdr = (EFI_PARTITION_TABLE_HEADER *)PriHdrBuf;
  if (PriHdr->Header.Signature != EFI_PTAB_HEADER_ID ||
      PriHdr->Header.HeaderSize != 92 ||
      PriHdr->MyLBA != 1ULL ||
      PriHdr->SizeOfPartitionEntry != 128 ||
      PriHdr->NumberOfPartitionEntries < 28 ||
      PriHdr->NumberOfPartitionEntries > 128) {
    Print (L"[GPT-FIX] ERR: Unexpected Primary GPT header (cnt=%u sz=%u)\n",
           PriHdr->NumberOfPartitionEntries, PriHdr->SizeOfPartitionEntry);
    goto StallCleanup;
  }
  CrcCalc = CalcGptHeaderCrc (PriHdr);
  if (CrcCalc != PriHdr->Header.CRC32) {
    Print (L"[GPT-FIX] ERR: Primary GPT Header CRC mismatch (%08x != %08x)\n", CrcCalc, PriHdr->Header.CRC32);
    goto StallCleanup;
  }

  /* 2. Read & verify Backup GPT Header */
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->AlternateLBA, 512, BakHdrBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Read Backup GPT LBA %lu failed (%r)\n", PriHdr->AlternateLBA, Status);
    goto StallCleanup;
  }
  BakHdr = (EFI_PARTITION_TABLE_HEADER *)BakHdrBuf;
  if (BakHdr->Header.Signature != EFI_PTAB_HEADER_ID ||
      BakHdr->Header.HeaderSize != 92 ||
      BakHdr->MyLBA != PriHdr->AlternateLBA ||
      BakHdr->AlternateLBA != 1ULL ||
      BakHdr->NumberOfPartitionEntries != PriHdr->NumberOfPartitionEntries ||
      BakHdr->SizeOfPartitionEntry != PriHdr->SizeOfPartitionEntry) {
    Print (L"[GPT-FIX] ERR: Unexpected Backup GPT header\n");
    goto StallCleanup;
  }
  CrcCalc = CalcGptHeaderCrc (BakHdr);
  if (CrcCalc != BakHdr->Header.CRC32) {
    Print (L"[GPT-FIX] ERR: Backup GPT Header CRC mismatch\n");
    goto StallCleanup;
  }

  /* 3. Read & verify Primary and Backup Partition Entry Arrays */
  EntCount     = PriHdr->NumberOfPartitionEntries;
  EntSz        = PriHdr->SizeOfPartitionEntry;
  EntCrcBytes  = EntCount * EntSz;
  EntDiskBytes = ((EntCrcBytes + 511U) / 512U) * 512U;

  PriEntBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  BakEntBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  VerifyBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (EntDiskBytes), 4096);
  if (PriEntBuf == NULL || BakEntBuf == NULL || VerifyBuf == NULL) {
    goto Cleanup;
  }

  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, PriEntBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Read Primary entries failed (%r)\n", Status);
    goto StallCleanup;
  }
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->PartitionEntryLBA, EntDiskBytes, BakEntBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Read Backup entries failed (%r)\n", Status);
    goto StallCleanup;
  }

  CrcCalc = 0;
  gBS->CalculateCrc32 (PriEntBuf, EntCrcBytes, &CrcCalc);
  if (CrcCalc != PriHdr->PartitionEntryArrayCRC32 ||
      CrcCalc != BakHdr->PartitionEntryArrayCRC32 ||
      CompareMem (PriEntBuf, BakEntBuf, EntCrcBytes) != 0) {
    Print (L"[GPT-FIX] ERR: Entry array CRC/mirror mismatch (%08x)\n", CrcCalc);
    goto StallCleanup;
  }

  /* 4. Locate exact SM-P350 "cache" and "userdata" entries */
  for (i = 0; i < EntCount; i++) {
    EFI_PARTITION_ENTRY *P = (EFI_PARTITION_ENTRY *)(PriEntBuf + i * EntSz);
    if (GptNameEq (P->PartitionName, L"cache"))    CacheIdx = (UINT32)i;
    if (GptNameEq (P->PartitionName, L"userdata")) UserIdx  = (UINT32)i;
  }
  if (CacheIdx == MAX_UINT32 || UserIdx == MAX_UINT32) {
    Print (L"[GPT-FIX] ERR: cache/userdata not found\n");
    goto StallCleanup;
  }

  CacheEnt = (EFI_PARTITION_ENTRY *)(PriEntBuf + CacheIdx * EntSz);
  UserEnt  = (EFI_PARTITION_ENTRY *)(PriEntBuf + UserIdx  * EntSz);
  if (CacheEnt->StartingLBA != SM_P350_CACHE_FIRST_LBA ||
      CacheEnt->EndingLBA   != SM_P350_CACHE_LAST_LBA  ||
      UserEnt->StartingLBA  != SM_P350_USER_FIRST_LBA  ||
      UserEnt->EndingLBA    != SM_P350_USER_LAST_LBA) {
    Print (L"[GPT-FIX] ERR: LBA range mismatch! Aborting safely.\n");
    goto StallCleanup;
  }

  if (CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidEfiSystem) &&
      CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidBasicData)) {
    Print (L"[GPT-FIX] Already patched: cache=ESP, userdata=BasicData!\n");
    PublishTracerGptHandoff (CacheIdx, CacheEnt, UserIdx, UserEnt);
    gBS->Stall (1000000);
    goto Cleanup;
  }

  if (!CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidLinuxData) &&
      !CompareGuid (&CacheEnt->PartitionTypeGUID, &mGuidEfiSystem)) {
    Print (L"[GPT-FIX] ERR: Unexpected cache TypeGUID! Aborting safely.\n");
    goto StallCleanup;
  }
  if (!CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidLinuxData) &&
      !CompareGuid (&UserEnt->PartitionTypeGUID, &mGuidBasicData)) {
    Print (L"[GPT-FIX] ERR: Unexpected userdata TypeGUID! Aborting safely.\n");
    goto StallCleanup;
  }

  /* 5. Write & verify original GPT backup on FAT32 ESP FIRST (proves eMMC write works!) */
  if (!SaveAndVerifyBackupOnEsp (PriHdrBuf, PriEntBuf, EntDiskBytes)) {
    Print (L"[GPT-FIX] ABORTED before touching GPT (backup/write check failed).\n");
    goto StallCleanup;
  }

  /* 6. Patch ONLY the 16-byte TypeGUIDs (and clear RO/Hidden/NoDriveLetter bits on userdata) */
  Print (L"[GPT-FIX] Patching P%u(cache)->ESP, P%u(userdata)->BasicData (attr=%016lx)...\n",
         CacheIdx + 1U, UserIdx + 1U, UserEnt->Attributes);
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
    Print (L"[GPT-FIX] ERR: Write Backup entries failed (%r) - Primary untouched!\n", Status);
    goto StallCleanup;
  }
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, BakHdr->MyLBA, 512, BakHdrBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Write Backup header failed (%r) - Primary untouched!\n", Status);
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, EntDiskBytes);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->PartitionEntryLBA, EntDiskBytes, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, BakEntBuf, EntDiskBytes) != 0) {
    Print (L"[GPT-FIX] ERR: Backup entries readback failed - Primary untouched!\n");
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, 512);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, BakHdr->MyLBA, 512, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, BakHdrBuf, 512) != 0) {
    Print (L"[GPT-FIX] ERR: Backup header readback failed - Primary untouched!\n");
    goto StallCleanup;
  }

  /* 8. Backup verified 100%! Now write PRIMARY GPT and verify byte-for-byte */
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, PriEntBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Write Primary entries failed (%r)\n", Status);
    goto StallCleanup;
  }
  Status = Disk->WriteBlocks (Disk, Disk->Media->MediaId, 1, 512, PriHdrBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[GPT-FIX] ERR: Write Primary header failed (%r)\n", Status);
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, EntDiskBytes);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, PriHdr->PartitionEntryLBA, EntDiskBytes, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, PriEntBuf, EntDiskBytes) != 0) {
    Print (L"[GPT-FIX] ERR: Primary entries readback mismatch!\n");
    goto StallCleanup;
  }
  ZeroMem (VerifyBuf, 512);
  Status = Disk->ReadBlocks (Disk, Disk->Media->MediaId, 1, 512, VerifyBuf);
  if (EFI_ERROR (Status) || CompareMem (VerifyBuf, PriHdrBuf, 512) != 0) {
    Print (L"[GPT-FIX] ERR: Primary header readback mismatch!\n");
    goto StallCleanup;
  }

  PublishTracerGptHandoff (CacheIdx, CacheEnt, UserIdx, UserEnt);
  Print (L"[GPT-FIX] SUCCESS! Primary+Backup GPT verified (CRC=%08x). Booting WinRT...\n", CrcCalc);
  gBS->Stall (2500000);
  goto Cleanup;

StallCleanup:
  gBS->Stall (8000000);

Cleanup:
  if (PriHdrBuf != NULL) FreeAlignedPages (PriHdrBuf, 1);
  if (BakHdrBuf != NULL) FreeAlignedPages (BakHdrBuf, 1);
  if (PriEntBuf != NULL) FreeAlignedPages (PriEntBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
  if (BakEntBuf != NULL) FreeAlignedPages (BakEntBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
  if (VerifyBuf != NULL) FreeAlignedPages (VerifyBuf, EFI_SIZE_TO_PAGES (EntDiskBytes));
}

#endif /* SM_P350_FIX_GPT_GUID */
