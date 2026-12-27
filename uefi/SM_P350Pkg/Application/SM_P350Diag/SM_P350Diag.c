/*
 * SM_P350Diag.efi — ARM32 UEFI Bring-Up & Pre-Flight Diagnostic Tool for
 * Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016) Windows 8.1 RT Port.
 *
 * Checks live hardware & firmware readiness before handing off to bootarm.efi:
 *   1. GOP framebuffer base, dimensions, and BGRX32 format + live MDP5 SSPP state
 *   2. UEFI Memory Map audit: verifies 0 overlaps with Samsung TIMA/TZ (0x85500000-0x867FFFFF)
 *   3. ACPI 5.0 table audit: checks RSDT/XSDT for FACP, APIC, GTDT, CSRT, DSDT, DBG2, SPCR
 *   4. TLMM GPIO snapshot (Vol+ 107, Home 109, microSD CD 38, Hall 52, Zinitix 13, Wacom 49)
 *   5. FAT32 filesystem scan (eMMC/microSD) for \EFI\Boot\bootarm.efi & \EFI\Microsoft\Boot\bootmgfw.efi
 */

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <IndustryStandard/Acpi.h>
#include <Guid/Acpi.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#define TZ_RESERVE_START               0x85500000ULL
#define TZ_RESERVE_END                 0x86800000ULL

#define APQ8016_MDSS_GDSCR             0x0184D078U  /* MDP_GDSCR = REG_MM(0x4D078) */
#define APQ8016_MDP_BASE               0x01A00000U
#define APQ8016_MDP_VP_0_VIG_0_BASE    (APQ8016_MDP_BASE + 0x5000U)
#define APQ8016_MDP_VP_0_RGB_0_BASE    (APQ8016_MDP_BASE + 0x15000U)
#define APQ8016_MDP_VP_0_DMA_0_BASE    (APQ8016_MDP_BASE + 0x25000U)
#define APQ8016_TLMM_BASE              0x01000000U

STATIC CONST EFI_GUID mBasicDataPartGuid = {
  0xEBD0A0A2, 0xB9E5, 0x4433, { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 }
};

STATIC CONST EFI_GUID mEfiSystemPartGuid = {
  0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B }
};

STATIC
BOOLEAN
IsMmioMapped (
  IN UINT64 PhysAddr
  )
{
  EFI_STATUS            Status;
  UINTN                 MapSize  = 0;
  UINTN                 MapKey   = 0;
  UINTN                 DescSize = 0;
  UINT32                DescVer  = 0;
  EFI_MEMORY_DESCRIPTOR *Map     = NULL;
  UINTN                 Offset;
  BOOLEAN               Mapped   = FALSE;

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return FALSE;
  }
  MapSize += 4 * DescSize;
  Map = AllocatePool (MapSize);
  if (Map == NULL) {
    return FALSE;
  }
  if (!EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer))) {
    for (Offset = 0; Offset < MapSize; Offset += DescSize) {
      EFI_MEMORY_DESCRIPTOR *D = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
      UINT64 Start = D->PhysicalStart;
      UINT64 End   = Start + LShiftU64 (D->NumberOfPages, EFI_PAGE_SHIFT);
      if ((D->Type == EfiMemoryMappedIO || D->Type == EfiMemoryMappedIOPortSpace) &&
          PhysAddr >= Start && PhysAddr < End) {
        Mapped = TRUE;
        break;
      }
    }
  }
  FreePool (Map);
  return Mapped;
}

STATIC
VOID
CheckDisplayAndMdp5 (
  VOID
  )
{
  EFI_STATUS                   Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = NULL;
  UINT32                       Gdscr;

  Print (L"\n[1] Display & MDP5 Check\n");
  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&Gop);
  if (EFI_ERROR (Status) || Gop == NULL || Gop->Mode == NULL || Gop->Mode->Info == NULL) {
    Print (L"  [WARN] GOP not found (%r)\n", Status);
  } else {
    Print (
      L"  GOP: %ux%u (stride=%u), Base=0x%08lx, Size=0x%x, Format=%u (%s)\n",
      Gop->Mode->Info->HorizontalResolution,
      Gop->Mode->Info->VerticalResolution,
      Gop->Mode->Info->PixelsPerScanLine,
      Gop->Mode->FrameBufferBase,
      (UINT32)Gop->Mode->FrameBufferSize,
      Gop->Mode->Info->PixelFormat,
      (Gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor)
        ? L"BGRX32 OK for WinRT"
        : L"WARN: Not BGRX32!"
    );
  }

  if (!IsMmioMapped (APQ8016_MDSS_GDSCR) || !IsMmioMapped (APQ8016_MDP_BASE)) {
    Print (L"  [INFO] APQ8016 MDSS/MDP5 MMIO not mapped (non-SM-P350/QEMU host) - skipping probe\n");
    return;
  }

  Gdscr = MmioRead32 (APQ8016_MDSS_GDSCR);
  Print (L"  MDSS_GDSCR=0x%08x (power=%s)\n", Gdscr, (Gdscr & (1U << 31)) ? L"ON" : L"OFF");
  if ((Gdscr & (1U << 31)) != 0) {
    CONST struct { CONST CHAR16 *Name; UINT32 Base; } Pipes[] = {
      { L"RGB_0", APQ8016_MDP_VP_0_RGB_0_BASE },
      { L"VIG_0", APQ8016_MDP_VP_0_VIG_0_BASE },
      { L"DMA_0", APQ8016_MDP_VP_0_DMA_0_BASE },
    };
    UINTN i;
    for (i = 0; i < ARRAY_SIZE (Pipes); i++) {
      UINT32 Addr = MmioRead32 (Pipes[i].Base + 0x14);
      if (Addr != 0) {
        UINT32 Img = MmioRead32 (Pipes[i].Base + 0x04);
        UINT32 Str = MmioRead32 (Pipes[i].Base + 0x24);
        UINT32 Fmt = MmioRead32 (Pipes[i].Base + 0x30);
        UINT32 Pat = MmioRead32 (Pipes[i].Base + 0x34);
        Print (
          L"  Pipe %s: SRC0=0x%08x IMG=%ux%u YSTRIDE=%u FMT=0x%08x UNPACK=0x%08x\n",
          Pipes[i].Name, Addr, Img & 0xFFFFU, (Img >> 16) & 0xFFFFU, Str, Fmt, Pat
        );
      }
    }
  }
}

STATIC
VOID
CheckMemoryMapSafety (
  VOID
  )
{
  EFI_STATUS            Status;
  UINTN                 MapSize = 0;
  UINTN                 MapKey  = 0;
  UINTN                 DescSize = 0;
  UINT32                DescVer = 0;
  EFI_MEMORY_DESCRIPTOR *Map = NULL;
  UINTN                 Offset;
  UINT64                ConventionalBytes = 0;
  UINTN                 TzCollisions = 0;

  Print (L"\n[2] UEFI Memory Map & Samsung TIMA/TZ Isolation Audit\n");
  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    Print (L"  [FAIL] GetMemoryMap probe returned %r\n", Status);
    return;
  }
  MapSize += 4 * DescSize;
  Map = AllocatePool (MapSize);
  if (Map == NULL) {
    Print (L"  [FAIL] Out of memory\n");
    return;
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    Print (L"  [FAIL] GetMemoryMap returned %r\n", Status);
    FreePool (Map);
    return;
  }

  for (Offset = 0; Offset < MapSize; Offset += DescSize) {
    EFI_MEMORY_DESCRIPTOR *D = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
    UINT64 Start = D->PhysicalStart;
    UINT64 End   = Start + LShiftU64 (D->NumberOfPages, EFI_PAGE_SHIFT);

    if (D->Type == EfiConventionalMemory) {
      ConventionalBytes += (End - Start);
      if (Start < TZ_RESERVE_END && End > TZ_RESERVE_START) {
        TzCollisions++;
        Print (L"  [DANGER] Conventional RAM 0x%08lx-0x%08lx overlaps TZ!\n", Start, End);
      }
    }
  }

  Print (
    L"  Conventional RAM: %lu MB | TZ/TIMA (0x85500000-0x867FFFFF) overlaps: %u (%s)\n",
    RShiftU64 (ConventionalBytes, 20),
    (UINT32)TzCollisions,
    (TzCollisions == 0) ? L"SAFE" : L"UNSAFE!"
  );

  FreePool (Map);
}

STATIC
VOID
CheckAcpiTables (
  VOID
  )
{
  EFI_ACPI_5_0_ROOT_SYSTEM_DESCRIPTION_POINTER *Rsdp = NULL;
  EFI_ACPI_DESCRIPTION_HEADER                  *Xsdt;
  UINTN                                        Count;
  UINTN                                        i;
  UINT64                                       *Entries;

  Print (L"\n[3] ACPI 5.0 Tables Audit\n");
  EfiGetSystemConfigurationTable (&gEfiAcpi20TableGuid, (VOID **)&Rsdp);
  if (Rsdp == NULL) {
    EfiGetSystemConfigurationTable (&gEfiAcpiTableGuid, (VOID **)&Rsdp);
  }
  if (Rsdp == NULL) {
    Print (L"  [FAIL] No RSDP in UEFI Configuration Table!\n");
    return;
  }

  Print (
    L"  RSDP @ 0x%08x (Rev=%u, XSDT=0x%08lx)\n",
    (UINTN)Rsdp, Rsdp->Revision, Rsdp->XsdtAddress
  );

  Xsdt = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Rsdp->XsdtAddress;
  if (Xsdt == NULL || Xsdt->Length < sizeof (EFI_ACPI_DESCRIPTION_HEADER)) {
    Print (L"  [FAIL] Invalid XSDT\n");
    return;
  }

  Count   = (Xsdt->Length - sizeof (EFI_ACPI_DESCRIPTION_HEADER)) / sizeof (UINT64);
  Entries = (UINT64 *)((UINT8 *)Xsdt + sizeof (EFI_ACPI_DESCRIPTION_HEADER));

  for (i = 0; i < Count; i++) {
    EFI_ACPI_DESCRIPTION_HEADER *T = (EFI_ACPI_DESCRIPTION_HEADER *)(UINTN)Entries[i];
    UINT8  Sum = 0;
    UINTN  b;
    CHAR8  Sig[5];
    CHAR8  Oem[7];

    if (T == NULL) {
      continue;
    }
    for (b = 0; b < T->Length; b++) {
      Sum += ((UINT8 *)T)[b];
    }
    CopyMem (Sig, &T->Signature, 4);
    Sig[4] = '\0';
    CopyMem (Oem, T->OemId, 6);
    Oem[6] = '\0';
    Print (
      L"  Table %a: rev=%u len=%4u oem=\"%a\" cksum=%s\n",
      Sig, T->Revision, T->Length, Oem, (Sum == 0) ? L"OK" : L"BAD"
    );
  }
}

STATIC
VOID
CheckGpios (
  VOID
  )
{
  CONST struct { CONST CHAR16 *Name; UINT32 Pin; } Pins[] = {
    { L"VolUp",      107 },
    { L"Home",       109 },
    { L"uSD_CD",      38 },
    { L"Hall",        52 },
    { L"ZinitixIRQ",  13 },
    { L"WacomIRQ",    49 },
    { L"WacomSense",  31 },
  };
  UINTN i;

  Print (L"\n[4] TLMM GPIO Snapshot (APQ8016 stride 0x1000)\n");
  if (!IsMmioMapped (APQ8016_TLMM_BASE)) {
    Print (L"  [INFO] APQ8016 TLMM MMIO not mapped (non-SM-P350/QEMU host) - skipping GPIO read\n");
    return;
  }
  Print (L"  ");
  for (i = 0; i < ARRAY_SIZE (Pins); i++) {
    UINT32 Val = MmioRead32 (APQ8016_TLMM_BASE + (Pins[i].Pin * 0x1000U) + 4U) & 1U;
    Print (L"%s(%u)=%u  ", Pins[i].Name, Pins[i].Pin, Val);
  }
  Print (L"\n");
}

STATIC
BOOLEAN
CaseInsensitiveEq16 (
  IN CONST CHAR16 *A,
  IN CONST CHAR16 *B
  )
{
  while (*A != L'\0' && *B != L'\0') {
    CHAR16 Ca = (*A >= L'A' && *A <= L'Z') ? (*A + (L'a' - L'A')) : *A;
    CHAR16 Cb = (*B >= L'A' && *B <= L'Z') ? (*B + (L'a' - L'A')) : *B;
    if (Ca != Cb) {
      return FALSE;
    }
    A++;
    B++;
  }
  return (*A == L'\0' && *B == L'\0');
}

STATIC
BOOLEAN
IsInterestingGptName (
  IN CONST CHAR16 *Name
  )
{
  CONST CHAR16 *Watch[] = {
    L"boot", L"recovery", L"efs", L"cache", L"system", L"userdata",
    L"SMP350_ESP", L"WinRT_P350", L"ESP", L"WINRT"
  };
  UINTN idx;
  for (idx = 0; idx < ARRAY_SIZE (Watch); idx++) {
    if (CaseInsensitiveEq16 (Name, Watch[idx])) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
VOID
CheckBlockIoAndGpt (
  VOID
  )
{
  EFI_STATUS Status;
  UINTN      HandleCount = 0;
  EFI_HANDLE *Handles    = NULL;
  UINTN      i;
  UINTN      DiskNum     = 0;

  Print (L"\n[5] eMMC / microSD BlockIO & GPT Inspector\n");
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                );
  if (EFI_ERROR (Status) || HandleCount == 0) {
    Print (L"  [WARN] No BlockIo devices found (%r)\n", Status);
    return;
  }

  for (i = 0; i < HandleCount; i++) {
    EFI_BLOCK_IO_PROTOCOL *Blk = NULL;
    UINT32                BlkSize;
    UINT64                TotalMiB;
    UINT8                 *HdrBuf;
    EFI_PARTITION_TABLE_HEADER *Gpt;

    Status = gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Blk);
    if (EFI_ERROR (Status) || Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent) {
      continue;
    }
    if (Blk->Media->LogicalPartition) {
      continue;
    }

    BlkSize  = Blk->Media->BlockSize;
    TotalMiB = RShiftU64 (MultU64x32 (Blk->Media->LastBlock + 1, BlkSize), 20);
    Print (
      L"  Disk #%u: %lu MiB (blk=%u, removable=%u)\n",
      (UINT32)DiskNum++, TotalMiB, BlkSize, Blk->Media->RemovableMedia ? 1 : 0
    );

    if (BlkSize < 512 || BlkSize > 4096) {
      continue;
    }

    HdrBuf = AllocateZeroPool (BlkSize);
    if (HdrBuf == NULL) {
      continue;
    }
    Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, 1, BlkSize, HdrBuf);
    if (!EFI_ERROR (Status)) {
      Gpt = (EFI_PARTITION_TABLE_HEADER *)HdrBuf;
      if (Gpt->Header.Signature == EFI_PTAB_HEADER_ID &&
          Gpt->NumberOfPartitionEntries > 0 &&
          Gpt->SizeOfPartitionEntry >= sizeof (EFI_PARTITION_ENTRY))
      {
        UINTN  NumEntries = MIN ((UINTN)Gpt->NumberOfPartitionEntries, 128U);
        UINTN  EntBytes   = NumEntries * Gpt->SizeOfPartitionEntry;
        UINTN  ReadBytes  = ((EntBytes + BlkSize - 1) / BlkSize) * BlkSize;
        UINT8  *EntBuf    = AllocateZeroPool (ReadBytes);

        Print (L"    GPT DiskGUID: %g (%u entries)\n", &Gpt->DiskGUID, (UINT32)NumEntries);

        if (EntBuf != NULL) {
          Status = Blk->ReadBlocks (Blk, Blk->Media->MediaId, Gpt->PartitionEntryLBA, ReadBytes, EntBuf);
          if (!EFI_ERROR (Status)) {
            UINTN e;
            for (e = 0; e < NumEntries; e++) {
              EFI_PARTITION_ENTRY *P = (EFI_PARTITION_ENTRY *)(EntBuf + e * Gpt->SizeOfPartitionEntry);
              if (P->StartingLBA == 0 && P->EndingLBA == 0) {
                continue;
              }
              if (IsInterestingGptName (P->PartitionName)) {
                UINT64 PartMiB = RShiftU64 (MultU64x32 ((P->EndingLBA - P->StartingLBA) + 1, BlkSize), 20);
                CONST CHAR16 *TypeTag = L"Other";
                if (CompareGuid (&P->PartitionTypeGUID, &mBasicDataPartGuid)) {
                  TypeTag = L"BasicData";
                } else if (CompareGuid (&P->PartitionTypeGUID, &mEfiSystemPartGuid)) {
                  TypeTag = L"ESP";
                }
                Print (
                  L"    p%-2u %-10s %5lu MiB [%s] %g\n",
                  (UINT32)(e + 1),
                  P->PartitionName,
                  PartMiB,
                  TypeTag,
                  &P->UniquePartitionGUID
                );
              }
            }
          }
          FreePool (EntBuf);
        }
      }
    }
    FreePool (HdrBuf);
  }

  FreePool (Handles);
}

STATIC
VOID
ScanWindowsBootLoaders (
  VOID
  )
{
  EFI_STATUS Status;
  UINTN      HandleCount = 0;
  EFI_HANDLE *Handles    = NULL;
  UINTN      i;
  CONST CHAR16 *Targets[] = {
    L"\\EFI\\Boot\\bootarm.efi",
    L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi",
    L"\\EFI\\Microsoft\\Boot\\BCD",
  };

  Print (L"\n[6] FAT32 Storage Scan (eMMC / microSD) for Windows 8.1 RT\n");
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                );
  if (EFI_ERROR (Status) || HandleCount == 0) {
    Print (L"  No FAT32 SimpleFileSystem volumes detected yet (%r).\n", Status);
    return;
  }

  for (i = 0; i < HandleCount; i++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs   = NULL;
    EFI_FILE_PROTOCOL               *Root = NULL;
    UINTN                           t;

    Status = gBS->HandleProtocol (Handles[i], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || Fs == NULL) {
      continue;
    }
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || Root == NULL) {
      continue;
    }

    Print (L"  Volume FS%u:\n", (UINT32)i);
    for (t = 0; t < ARRAY_SIZE (Targets); t++) {
      EFI_FILE_PROTOCOL *File = NULL;
      if (!EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Targets[t], EFI_FILE_MODE_READ, 0))) {
        Print (L"    [FOUND] %s\n", Targets[t]);
        File->Close (File);
      }
    }
    Root->Close (Root);
  }

  FreePool (Handles);
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage = NULL;
  BOOLEAN                   ShouldPause  = FALSE;

  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage)) &&
      LoadedImage != NULL &&
      LoadedImage->LoadOptions != NULL &&
      LoadedImage->LoadOptionsSize >= 6)
  {
    if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"pause") != NULL) {
      ShouldPause = TRUE;
    }
  }

  Print (L"====================================================================\n");
  Print (L" SM-P350 (gt5note8wifi / APQ8016) Windows 8.1 RT UEFI Pre-Flight\n");
  Print (L"====================================================================\n");

  CheckDisplayAndMdp5 ();
  CheckMemoryMapSafety ();
  CheckAcpiTables ();
  CheckGpios ();
  CheckBlockIoAndGpt ();
  ScanWindowsBootLoaders ();

  if (ShouldPause && gST->ConIn != NULL) {
    EFI_INPUT_KEY Key;
    UINTN         Idx;
    Print (L"\n[Pulsa HOME / Vol+ / Vol- o cualquier tecla para abrir UEFI Shell]\n");
    gST->ConIn->Reset (gST->ConIn, FALSE);
    gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &Idx);
    gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  } else {
    Print (L"\nDone. Boot Windows via UEFI Boot Manager (not from UEFI Shell).\n");
  }
  return EFI_SUCCESS;
}
