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
#include <Library/CacheMaintenanceLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/HardwareInterrupt.h>
#include <Protocol/HardwareInterrupt2.h>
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
#define APQ8016_GCC_SDCC1_BASE         0x01842000U
#define APQ8016_SDC1_MCI_BASE          0x07824000U
#define APQ8016_SDC1_HC_BASE           0x07824900U
#define APQ8016_GICD_BASE              0x0B000000U
#define APQ8016_GSIV_SDC1_HC           155U
#define APQ8016_GSIV_SDC1_PWRCTL       170U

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

STATIC volatile UINT32 mIrq155Count     = 0;
STATIC volatile UINT32 mIrq155BrrCnt    = 0;
STATIC volatile UINT32 mIrq155GuardBase = 0;
STATIC volatile UINT32 mIrq155Storm     = 0;
STATIC volatile UINT16 mIrq155Nrml      = 0;
STATIC volatile UINT16 mIrq155Err       = 0;
STATIC volatile UINT16 mIrq155Slot      = 0;
STATIC EFI_HARDWARE_INTERRUPT_PROTOCOL *mDiagIntr = NULL;

STATIC
VOID
EFIAPI
DiagSdc1Isr (
  IN HARDWARE_INTERRUPT_SOURCE  Source,
  IN EFI_SYSTEM_CONTEXT         SystemContext
  )
{
  UINT16 Slot;
  UINT16 Nrml;
  UINT16 Err;

  (VOID)SystemContext;
  Slot = MmioRead16 (APQ8016_SDC1_HC_BASE + 0xFCU);
  Nrml = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x30U);
  Err  = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x32U);
  mIrq155Count++;
  if ((Nrml & 0x0020U) != 0) {
    mIrq155BrrCnt++;
  }
  mIrq155Slot |= Slot;
  mIrq155Nrml |= Nrml;
  mIrq155Err  |= Err;
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, Nrml);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, Err);
  if ((mIrq155Count - mIrq155GuardBase) > 500U) {
    mIrq155Storm++;
    MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x38U, 0x0000U);
    MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x3AU, 0x0000U);
  }
  MemoryFence ();
  if (mDiagIntr != NULL) {
    mDiagIntr->EndOfInterrupt (mDiagIntr, Source);
  }
}

STATIC
UINT32
DiagClearPwrctl (
  VOID
  )
{
  UINT32 Sts;
  UINT32 Ack;
  UINT32 Retry;

  Sts = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFU;
  if (Sts == 0) {
    return 0;
  }
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE4U, Sts);
  for (Retry = 10; Retry > 0; Retry--) {
    if ((MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & Sts) == 0) {
      break;
    }
    MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE4U, Sts);
    MicroSecondDelay (10);
  }
  Ack = 0;
  if ((Sts & 0x3U) != 0) {
    Ack |= 0x1U; /* BUS_SUCCESS */
  }
  if ((Sts & 0xCU) != 0) {
    Ack |= 0x4U; /* IO_SUCCESS */
  }
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE8U, Ack);
  MemoryFence ();
  return Sts;
}

STATIC
BOOLEAN
DiagDoResetMask (
  IN  UINT8  Mask,
  OUT UINT32 *OutUs
  )
{
  UINT32 T;

  MmioWrite8 (APQ8016_SDC1_HC_BASE + 0x2FU, Mask);
  MemoryFence ();
  for (T = 0; T < 100000U; T += 100U) {
    if ((MmioRead8 (APQ8016_SDC1_HC_BASE + 0x2FU) & Mask) == 0) {
      if (OutUs != NULL) {
        *OutUs = T;
      }
      return TRUE;
    }
    MicroSecondDelay (100);
  }
  if (OutUs != NULL) {
    *OutUs = T;
  }
  return FALSE;
}

STATIC
VOID
DiagSetClkSdbus (
  IN  UINT16 DivByte,
  OUT UINT16 *OutClk1,
  OUT UINT16 *OutClk2
  )
{
  UINT16 Clk1;
  UINT16 Clk2;

  /* Exact sdbus.sys SdhcSetClock sequence: clear bits 0&2 -> 50ms -> div|1 -> 50ms -> |4 */
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU,
               MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) & (UINT16)~0x05U);
  MemoryFence ();
  MicroSecondDelay (50000);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU, (UINT16)(((UINT32)DivByte << 8) | 0x01U));
  MemoryFence ();
  MicroSecondDelay (50000);
  Clk1 = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU, Clk1 | 0x04U);
  MemoryFence ();
  MicroSecondDelay (5000);
  Clk2 = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU);

  if (OutClk1 != NULL) {
    *OutClk1 = Clk1;
  }
  if (OutClk2 != NULL) {
    *OutClk2 = Clk2;
  }
}

STATIC
VOID
DiagWaitInhibitClear (
  IN UINT32 Mask
  )
{
  UINT32 T;

  for (T = 0; T < 50000U; T += 50U) {
    if ((MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U) & Mask) == 0) {
      break;
    }
    MicroSecondDelay (50);
  }
}

STATIC
BOOLEAN
DiagSendCmdEx (
  IN  UINT16 CmdReg,
  IN  UINT32 Arg,
  IN  UINT16 WaitMask,
  OUT UINT32 *OutResp0,
  OUT UINT16 *OutNrml,
  OUT UINT16 *OutErr,
  OUT UINT16 *OutSlot,
  OUT UINT32 *OutIrqs,
  OUT UINT32 *OutUs
  )
{
  UINT32 WaitUs;
  UINT32 StartCnt;
  UINT16 Nrml = 0;
  UINT16 Err  = 0;

  DiagWaitInhibitClear (0x03U);

  mIrq155Slot      = 0;
  mIrq155Nrml      = 0;
  mIrq155Err       = 0;
  mIrq155BrrCnt    = 0;
  StartCnt         = mIrq155Count;
  mIrq155GuardBase = StartCnt;

  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x34U, 0x003BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x36U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x38U, 0x003BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x3AU, 0xFFFFU);
  MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x2EU, 0x0EU);
  MemoryFence ();

  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x08U, Arg);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0CU, 0x0000U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0EU, CmdReg);
  MemoryFence ();

  for (WaitUs = 0; WaitUs < 200000U; WaitUs += 50U) {
    Nrml = mIrq155Nrml;
    Err  = mIrq155Err;
    if (Err != 0 || ((Nrml & WaitMask) == WaitMask)) {
      break;
    }
    MicroSecondDelay (50);
  }
  if (OutResp0 != NULL) {
    *OutResp0 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10U);
  }
  if (OutNrml != NULL) {
    *OutNrml = Nrml;
  }
  if (OutErr != NULL) {
    *OutErr = Err;
  }
  if (OutSlot != NULL) {
    *OutSlot = mIrq155Slot;
  }
  if (OutIrqs != NULL) {
    *OutIrqs = mIrq155Count - StartCnt;
  }
  if (OutUs != NULL) {
    *OutUs = WaitUs;
  }
  return (((Nrml & WaitMask) == WaitMask) && Err == 0);
}

STATIC
BOOLEAN
DiagSendPioRead (
  IN  UINT16 CmdReg,
  IN  UINT32 Arg,
  IN  UINT16 XferMode,
  IN  UINT16 BlkCountReg,
  IN  UINT32 Arg2Reg,
  IN  UINT32 NumBlocks,
  OUT UINT32 *Buf32,
  OUT UINT32 *OutBrrCnt,
  OUT UINT16 *OutNrml,
  OUT UINT16 *OutErr,
  OUT UINT32 *OutIrqs
  )
{
  UINT32  WaitUs;
  UINT32  StartCnt;
  UINT32  Blk;
  UINT32  Word;
  BOOLEAN AllBlocksOk = TRUE;

  DiagWaitInhibitClear (0x03U);

  mIrq155Slot      = 0;
  mIrq155Nrml      = 0;
  mIrq155Err       = 0;
  mIrq155BrrCnt    = 0;
  StartCnt         = mIrq155Count;
  mIrq155GuardBase = StartCnt;

  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x34U, 0x003BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x36U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x38U, 0x003BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x3AU, 0xFFFFU);
  MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x2EU, 0x0EU);
  MemoryFence ();

  /* Exact sdbus.sys SdhcSetTransferMode (0x14aec) register sequence */
  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x00U, Arg2Reg);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x04U, 0x0200U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x06U, BlkCountReg);
  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x08U, Arg);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0CU, XferMode);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0EU, CmdReg);
  MemoryFence ();

  for (Blk = 0; Blk < NumBlocks; Blk++) {
    for (WaitUs = 0; WaitUs < 200000U; WaitUs += 20U) {
      if (mIrq155Err != 0 || mIrq155BrrCnt > Blk) {
        break;
      }
      MicroSecondDelay (20);
    }
    if (mIrq155Err != 0 || mIrq155BrrCnt <= Blk) {
      AllBlocksOk = FALSE;
      break;
    }
    for (Word = 0; Word < 128U; Word++) {
      Buf32[Blk * 128U + Word] = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x20U);
    }
  }

  if (AllBlocksOk) {
    for (WaitUs = 0; WaitUs < 200000U; WaitUs += 20U) {
      if (mIrq155Err != 0 || (mIrq155Nrml & 0x0002U) != 0) {
        break;
      }
      MicroSecondDelay (20);
    }
  }

  if (OutBrrCnt != NULL) {
    *OutBrrCnt = mIrq155BrrCnt;
  }
  if (OutNrml != NULL) {
    *OutNrml = mIrq155Nrml;
  }
  if (OutErr != NULL) {
    *OutErr = mIrq155Err;
  }
  if (OutIrqs != NULL) {
    *OutIrqs = mIrq155Count - StartCnt;
  }
  return (AllBlocksOk && ((mIrq155Nrml & 0x0002U) != 0) && mIrq155Err == 0);
}

STATIC
UINT32
DiagPollMciStatus2 (
  OUT UINT32 *OutLastVal
  )
{
  UINT32 T;
  UINT32 V = 0;

  for (T = 0; T < 50000U; T += 10U) {
    V = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x6CU);
    if ((V & 0x1U) == 0) {
      break;
    }
    MicroSecondDelay (10);
  }
  if (OutLastVal != NULL) {
    *OutLastVal = V;
  }
  return T;
}

STATIC
VOID
DiagPrepareExitBsState (
  IN UINT32 Caps1Override,
  IN UINT32 Caps2Override
  )
{
  UINT32 Us;

  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0x0U);
  DiagClearPwrctl ();
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0x0U);
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0x78U, 0x2001U); /* HC_MODE_EN | FF_CLK_SW_RST_DIS */
  MemoryFence ();
  DiagDoResetMask (0x01U, &Us);
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0x0U);
  DiagClearPwrctl ();
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0x0U);
  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x11CU, Caps1Override);
  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x120U, Caps2Override);
  MemoryFence ();
}

STATIC
VOID
DiagRunFullReplay (
  IN BOOLEAN      WithQcomAck,
  IN CONST CHAR16 *Tag
  )
{
  UINT32  Us = 0;
  UINT32  Irqs = 0;
  UINT32  Resp0 = 0;
  UINT32  Ocr = 0;
  UINT32  Sts13 = 0;
  UINT16  Nrml = 0, Err = 0, Slot = 0;
  UINT16  C5Err = 0, C8Err = 0, C55Err = 0;
  UINT16  C7Nrml = 0, C7Err = 0;
  UINT16  Clk1 = 0, Clk2 = 0;
  UINT32  Psts1, Psts2, Mci2;
  UINT32  Tries;
  BOOLEAN RstOk, R5, R8, R55;
  BOOLEAN C0Ok, C1Ok = FALSE, C2Ok, C3Ok, C9Ok, C7Ok, C13Ok, C16Ok;
  BOOLEAN ExtOk0, ExtOk1 = FALSE;
  BOOLEAN C17Ok0, C17Ok1 = FALSE;
  BOOLEAN C18Ok;
  UINT32  ExtBrr = 0, C17Brr = 0, C18Brr = 0;
  UINT16  ExtN0 = 0, ExtE0 = 0, ExtNrml = 0, ExtErr = 0;
  UINT16  C17N0 = 0, C17E0 = 0, C17Nrml = 0, C17Err = 0;
  UINT16  C18Nrml = 0, C18Err = 0;
  UINT32  ExtBuf[128];
  UINT32  C17Buf[128];
  UINT32  C18Buf[512];
  UINT8   *ExtBytes = (UINT8 *)ExtBuf;
  UINT8   *C18Bytes = (UINT8 *)C18Buf;
  UINT32  SecCnt = 0;
  UINT16  MbrSig = 0;
  UINT32  GptSig = 0;

  ZeroMem (ExtBuf, sizeof (ExtBuf));
  ZeroMem (C17Buf, sizeof (C17Buf));
  ZeroMem (C18Buf, sizeof (C18Buf));

  /* Exact probe-1bit-pio ExitBootServices state: CAPS1=0x4200C8B2, CAPS2=0 */
  DiagPrepareExitBsState (0x4200C8B2U, 0x00000000U);

  if (!WithQcomAck) {
    RstOk = DiagDoResetMask (0x01U, &Us);
    Psts1 = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x2EU, 0x0EU);
    MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x34U, 0xFFFFFEFFU);
    MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x29U, 0x0CU);
    MemoryFence ();
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x29U, 0x0DU);
    MemoryFence ();
    MicroSecondDelay (50000);
    Psts2 = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
  } else {
    MmioWrite8 (APQ8016_SDC1_HC_BASE + 0x2FU, 0x01U);
    MemoryFence ();
    MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x10CU,
                 MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10CU) | 0x02U);
    MemoryFence ();
    DiagPollMciStatus2 (&Mci2);
    MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE8U,
                 MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xE8U) | 0x05U);
    MemoryFence ();
    RstOk = FALSE;
    for (Us = 0; Us < 100000U; Us += 100U) {
      if ((MmioRead8 (APQ8016_SDC1_HC_BASE + 0x2FU) & 0x07U) == 0) {
        RstOk = TRUE;
        break;
      }
      MicroSecondDelay (100);
    }
    Psts1 = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x2EU, 0x0FU);
    MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x34U, 0xFFFFFEFFU);
    MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x29U, 0x0CU);
    MemoryFence ();
    MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x29U, 0x0DU);
    MemoryFence ();
    DiagPollMciStatus2 (&Mci2);
    MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE8U,
                 MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xE8U) | 0x05U);
    MemoryFence ();
    MicroSecondDelay (50000);
    Psts2 = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
  }

  /* 400 kHz ident clock */
  DiagSetClkSdbus (250, &Clk1, &Clk2);

  /* Probe sequence exactly as sdbus.sys: CMD0 -> CMD5/CMD8(SD)/CMD55 + SOFT_RESET_CMD */
  C0Ok = DiagSendCmdEx (0x0000U, 0x00000000U, 0x0001U, &Resp0, &Nrml, &Err, &Slot, &Irqs, &Us);

  DiagSendCmdEx (0x0502U, 0x00000000U, 0x0001U, &Resp0, &Nrml, &C5Err, &Slot, &Irqs, &Us);
  R5 = DiagDoResetMask (0x02U, &Us);

  DiagSendCmdEx (0x081AU, 0x000001AAU, 0x0001U, &Resp0, &Nrml, &C8Err, &Slot, &Irqs, &Us);
  R8 = DiagDoResetMask (0x02U, &Us);

  DiagSendCmdEx (0x371AU, 0x00000000U, 0x0001U, &Resp0, &Nrml, &C55Err, &Slot, &Irqs, &Us);
  R55 = DiagDoResetMask (0x02U, &Us);

  /* eMMC init: CMD1 -> CMD2 -> CMD3 -> CMD9 -> CMD7 (R1b: expect 0x0003!) */
  for (Tries = 0; Tries < 50U; Tries++) {
    C1Ok = DiagSendCmdEx (0x0102U, 0x40FF8080U, 0x0001U, &Ocr, &Nrml, &Err, &Slot, &Irqs, &Us);
    if (C1Ok && (Ocr & 0x80000000U) != 0) {
      break;
    }
    MicroSecondDelay (10000);
  }
  C2Ok = DiagSendCmdEx (0x0209U, 0x00000000U, 0x0001U, &Resp0, &Nrml, &Err, &Slot, &Irqs, &Us);
  C3Ok = DiagSendCmdEx (0x031AU, 0x00010000U, 0x0001U, &Resp0, &Nrml, &Err, &Slot, &Irqs, &Us);
  C9Ok = DiagSendCmdEx (0x0909U, 0x00010000U, 0x0001U, &Resp0, &Nrml, &Err, &Slot, &Irqs, &Us);
  C7Ok = DiagSendCmdEx (0x071BU, 0x00010000U, 0x0003U, &Resp0, &C7Nrml, &C7Err, &Slot, &Irqs, &Us);

  /* PIO CMD8 (SEND_EXT_CSD, 512B, 1-bit @ 400 kHz): first exact sdbus.sys BlkCnt=0, then BlkCnt=1 if failed */
  ExtOk0 = DiagSendPioRead (0x083AU, 0x00000000U, 0x0010U, 0x0000U, 0x00000000U,
                            1U, ExtBuf, &ExtBrr, &ExtN0, &ExtE0, &Irqs);
  ExtNrml = ExtN0;
  ExtErr  = ExtE0;
  if (!ExtOk0) {
    DiagDoResetMask (0x06U, &Us);
    ExtOk1 = DiagSendPioRead (0x083AU, 0x00000000U, 0x0010U, 0x0001U, 0x00000000U,
                              1U, ExtBuf, &ExtBrr, &ExtNrml, &ExtErr, &Irqs);
  }
  if (ExtOk0 || ExtOk1) {
    SecCnt = (UINT32)ExtBytes[212] |
             ((UINT32)ExtBytes[213] << 8) |
             ((UINT32)ExtBytes[214] << 16) |
             ((UINT32)ExtBytes[215] << 24);
  }

  /* Switch clock to 25 MHz (div=4 -> 0x0407) + CMD13 + CMD16 */
  DiagSetClkSdbus (4, &Clk1, &Clk2);
  C13Ok = DiagSendCmdEx (0x0D1AU, 0x00010000U, 0x0001U, &Sts13, &Nrml, &Err, &Slot, &Irqs, &Us);
  C16Ok = DiagSendCmdEx (0x101AU, 512U, 0x0001U, &Resp0, &Nrml, &Err, &Slot, &Irqs, &Us);

  /* PIO CMD17 (LBA 0, 1 block @ 25 MHz): test exact sdbus.sys BlkCnt=0, then BlkCnt=1 if failed */
  C17Ok0 = DiagSendPioRead (0x113AU, 0x00000000U, 0x0010U, 0x0000U, 0x00000000U,
                            1U, C17Buf, &C17Brr, &C17N0, &C17E0, &Irqs);
  C17Nrml = C17N0;
  C17Err  = C17E0;
  if (!C17Ok0) {
    DiagDoResetMask (0x06U, &Us);
    C17Ok1 = DiagSendPioRead (0x113AU, 0x00000000U, 0x0010U, 0x0001U, 0x00000000U,
                              1U, C17Buf, &C17Brr, &C17Nrml, &C17Err, &Irqs);
  }

  /* PIO CMD18 (LBA 0..3, 4 blocks @ 25 MHz, AUTO_CMD12, exact sdbus.sys Arg2=4 BlkCnt=4 Xfer=0x0036) */
  C18Ok = DiagSendPioRead (0x123AU, 0x00000000U, 0x0036U, 0x0004U, 0x00000004U,
                           4U, C18Buf, &C18Brr, &C18Nrml, &C18Err, &Irqs);
  if (C18Ok) {
    MbrSig = (UINT16)((UINT16)C18Bytes[510] | ((UINT16)C18Bytes[511] << 8));
    GptSig = (UINT32)C18Bytes[512] |
             ((UINT32)C18Bytes[513] << 8) |
             ((UINT32)C18Bytes[514] << 16) |
             ((UINT32)C18Bytes[515] << 24);
  }

  Print (L"%s: rst=%u psts=%02x->%02x C1=%08x C2=%08x V10C=%04x\n",
         Tag, RstOk, Psts1, Psts2,
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U),
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U),
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10CU) & 0xFFFFU);
  Print (L"  PRB: C0=%u C5e=%04x(r%u) C8e=%04x(r%u) C55e=%04x(r%u)\n",
         C0Ok, C5Err, R5, C8Err, R8, C55Err, R55);
  Print (L"  INI: C1=%u(n=%u,ocr=%08x) C2=%u C3=%u C9=%u C7=%u(n=%04x,e=%04x)\n",
         C1Ok, Tries, Ocr, C2Ok, C3Ok, C9Ok, C7Ok, C7Nrml, C7Err);
  Print (L"  EXT: b0=%u(%04x/%04x) b1=%u(%04x/%04x) brr=%u rev=%u typ=%02x sec=%08x\n",
         ExtOk0, ExtN0, ExtE0, ExtOk1, ExtNrml, ExtErr, ExtBrr,
         ExtBytes[192], ExtBytes[196], SecCnt);
  Print (L"  25M: CLK=%04x->%04x C13=%u(%08x) C16=%u C17:b0=%u(%04x/%04x) b1=%u(%04x/%04x)\n",
         Clk1, Clk2, C13Ok, Sts13, C16Ok,
         C17Ok0, C17N0, C17E0, C17Ok1, C17Nrml, C17Err);
  Print (L"  C18: ok=%u brr=%u n=%04x e=%04x mbr=%04x gpt=%08x PRSNT=%08x\n",
         C18Ok, C18Brr, C18Nrml, C18Err, MbrSig, GptSig,
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U));
}

STATIC
VOID
RunSdc1XrayDiag (
  VOID
  )
{
  EFI_HARDWARE_INTERRUPT2_PROTOCOL *Intr2 = NULL;
  EFI_STATUS                       Status;

  if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }

  Print (L"=== SM-P350 SDC1 X-RAY v5 (FULL EMMC+PIO+25MHZ sdbus.sys REPLAY) ===\n");
  Print (L"[0] PRE: VER=%04x C1=%08x C2=%08x V10C=%08x HC=%04x\n",
         MmioRead16 (APQ8016_SDC1_HC_BASE + 0xFEU),
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U),
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U),
         MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10CU),
         MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x78U) & 0xFFFFU);

  /* Hook GIC155 and disable GIC170 (PWRCTL) */
  Status = gBS->LocateProtocol (&gHardwareInterruptProtocolGuid, NULL, (VOID **)&mDiagIntr);
  gBS->LocateProtocol (&gHardwareInterrupt2ProtocolGuid, NULL, (VOID **)&Intr2);
  if (!EFI_ERROR (Status) && mDiagIntr != NULL) {
    mDiagIntr->DisableInterruptSource (mDiagIntr, APQ8016_GSIV_SDC1_PWRCTL);
    mDiagIntr->DisableInterruptSource (mDiagIntr, APQ8016_GSIV_SDC1_HC);
    if (Intr2 != NULL) {
      Intr2->SetTriggerType (Intr2, APQ8016_GSIV_SDC1_HC, EFI_HARDWARE_INTERRUPT2_TRIGGER_LEVEL_HIGH);
    }
    mDiagIntr->RegisterInterruptSource (mDiagIntr, APQ8016_GSIV_SDC1_HC, DiagSdc1Isr);
    mDiagIntr->EnableInterruptSource (mDiagIntr, APQ8016_GSIV_SDC1_HC);
  }

  /* [A] PNP0D40 (no PWRCTL ack, psts=02 left pending) */
  DiagRunFullReplay (FALSE, L"[A] PNP0D40(no-ack)");

  /* [B] QCOM2466 (with +0x10C|=2, MCI_STATUS2 poll, PWRCTL_CTL|=5) */
  DiagRunFullReplay (TRUE, L"[B] QCOM2466(ack)");

  Print (L"[C] GIC155: TOTAL_IRQs=%u STORM=%u MCI2=%02x (Foto -> Power+Vol-)\n",
         mIrq155Count, mIrq155Storm,
         MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x6CU) & 0xFFU);
}

/* =========================================================================
 * Read-Only NTFS MFT Forensic Bootlog Inspector (userdata partition)
 * Inspects $Volume dirty flag, ntoskrnl.exe/sdbus.sys sanity, bootstat.dat,
 * *.dmp crash dumps, and tails C:\Windows\ntbtlog.txt / setupact.log /
 * setuperr.log directly on screen via UEFI EFI_BLOCK_IO_PROTOCOL.
 * ========================================================================= */

#define NTFS_MAX_RUNS          64U
#define NTFS_SCAN_CHUNK_BYTES  (64U * 1024U)
#define NTFS_MAX_MFT_SCAN      200000U
#define NTFS_TAIL_READ_BYTES   4096U
#define NTFS_MAX_TAIL_LINES    22U
#define NTFS_MAX_LINE_CHARS    88U

typedef struct {
  UINT64  Lcn;
  UINT64  ClusterCount;
  BOOLEAN IsSparse;
} NTFS_DATA_RUN;

typedef struct {
  BOOLEAN Found;
  UINT64  DataSize;
  UINT64  ModTime;
  UINT32  MftIndex;
  UINT8   Record[4096];
} NTFS_FOUND_FILE;

STATIC
UINT16
ReadLe16 (
  IN CONST UINT8 *P
  )
{
  return (UINT16)((UINT16)P[0] | ((UINT16)P[1] << 8));
}

STATIC
UINT32
ReadLe32 (
  IN CONST UINT8 *P
  )
{
  return (UINT32)P[0] |
         ((UINT32)P[1] << 8) |
         ((UINT32)P[2] << 16) |
         ((UINT32)P[3] << 24);
}

STATIC
UINT64
ReadLe64 (
  IN CONST UINT8 *P
  )
{
  UINT64 Lo = ReadLe32 (P);
  UINT64 Hi = ReadLe32 (P + 4);
  return Lo | LShiftU64 (Hi, 32);
}

STATIC
BOOLEAN
NtfsNameEq16 (
  IN CONST UINT8  *Utf16Bytes,
  IN UINTN        CharLen,
  IN CONST CHAR16 *AsciiTarget
  )
{
  UINTN i;
  for (i = 0; i < CharLen; i++) {
    CHAR16 C = (CHAR16)ReadLe16 (Utf16Bytes + i * 2);
    CHAR16 T = AsciiTarget[i];
    if (T == L'\0') {
      return FALSE;
    }
    if (C >= L'A' && C <= L'Z') {
      C = (CHAR16)(C + (L'a' - L'A'));
    }
    if (T >= L'A' && T <= L'Z') {
      T = (CHAR16)(T + (L'a' - L'A'));
    }
    if (C != T) {
      return FALSE;
    }
  }
  return (AsciiTarget[CharLen] == L'\0');
}

STATIC
BOOLEAN
NtfsNameEndsWithDmp (
  IN CONST UINT8 *Utf16Bytes,
  IN UINTN       CharLen
  )
{
  if (CharLen <= 4) {
    return FALSE;
  }
  return NtfsNameEq16 (Utf16Bytes + (CharLen - 4) * 2, 4, L".dmp");
}

STATIC
BOOLEAN
ApplyNtfsUsaFixup (
  IN OUT UINT8  *Rec,
  IN     UINT32 RecSize
  )
{
  UINT16 UsaOff;
  UINT16 UsaCnt;
  UINT16 s;

  if (RecSize < 512 || RecSize > 4096) {
    return FALSE;
  }
  if (Rec[0] != 'F' || Rec[1] != 'I' || Rec[2] != 'L' || Rec[3] != 'E') {
    return FALSE;
  }
  UsaOff = ReadLe16 (Rec + 4);
  UsaCnt = ReadLe16 (Rec + 6);
  if (UsaCnt < 2 || (UINT32)UsaOff + (UINT32)UsaCnt * 2U > RecSize) {
    return FALSE;
  }
  for (s = 1; s < UsaCnt; s++) {
    UINT32 EndOff = (UINT32)s * 512U - 2U;
    if (EndOff + 2U <= RecSize) {
      Rec[EndOff]     = Rec[UsaOff + s * 2U];
      Rec[EndOff + 1] = Rec[UsaOff + s * 2U + 1];
    }
  }
  return TRUE;
}

STATIC
UINTN
DecodeNtfsDataRuns (
  IN  CONST UINT8   *Ptr,
  IN  UINTN         MaxLen,
  OUT NTFS_DATA_RUN *Runs,
  IN  UINTN         MaxRuns
  )
{
  UINTN  Pos     = 0;
  UINTN  Count   = 0;
  INT64  CurLcn  = 0;

  while (Pos < MaxLen && Count < MaxRuns) {
    UINT8  Hdr      = Ptr[Pos++];
    UINTN  LenBytes;
    UINTN  OffBytes;
    UINT64 RunLen   = 0;
    UINT64 RawOff   = 0;
    INT64  RelLcn   = 0;
    UINTN  b;

    if (Hdr == 0) {
      break;
    }
    LenBytes = Hdr & 0x0FU;
    OffBytes = (Hdr >> 4) & 0x0FU;
    if (LenBytes == 0 || LenBytes > 8 || OffBytes > 8 || Pos + LenBytes + OffBytes > MaxLen) {
      break;
    }
    for (b = 0; b < LenBytes; b++) {
      RunLen |= LShiftU64 ((UINT64)Ptr[Pos++], b * 8);
    }
    for (b = 0; b < OffBytes; b++) {
      RawOff |= LShiftU64 ((UINT64)Ptr[Pos++], b * 8);
    }
    if (OffBytes == 0) {
      Runs[Count].Lcn          = 0;
      Runs[Count].ClusterCount = RunLen;
      Runs[Count].IsSparse     = TRUE;
      Count++;
    } else {
      if (OffBytes < 8 && (RawOff & LShiftU64 (1ULL, OffBytes * 8 - 1)) != 0) {
        RawOff |= ~(LShiftU64 (1ULL, OffBytes * 8) - 1ULL);
      }
      RelLcn = (INT64)RawOff;
      CurLcn += RelLcn;
      if (CurLcn < 0) {
        break;
      }
      Runs[Count].Lcn          = (UINT64)CurLcn;
      Runs[Count].ClusterCount = RunLen;
      Runs[Count].IsSparse     = FALSE;
      Count++;
    }
  }
  return Count;
}

STATIC
BOOLEAN
GetNtfsUnnamedDataInfo (
  IN  CONST UINT8 *Rec,
  IN  UINT32      RecSize,
  OUT UINT64      *OutSize,
  OUT UINT32      *OutAttrOff
  )
{
  UINT32 Off = ReadLe16 (Rec + 0x14);
  while (Off + 16U <= RecSize) {
    UINT32 Type = ReadLe32 (Rec + Off);
    UINT32 Len  = ReadLe32 (Rec + Off + 4);
    if (Type == 0xFFFFFFFFU || Len < 16U || Off + Len > RecSize) {
      break;
    }
    if (Type == 0x80U && Rec[Off + 9] == 0) {
      UINT8 NonRes = Rec[Off + 8];
      if (NonRes == 0) {
        if (Off + 24U <= RecSize) {
          *OutSize    = ReadLe32 (Rec + Off + 0x10);
          *OutAttrOff = Off;
          return TRUE;
        }
      } else {
        if (Off + 0x38U <= RecSize) {
          *OutSize    = ReadLe64 (Rec + Off + 0x30);
          *OutAttrOff = Off;
          return TRUE;
        }
      }
    }
    Off += Len;
  }
  return FALSE;
}

STATIC
UINT64
GetNtfsModTime (
  IN CONST UINT8 *Rec,
  IN UINT32      RecSize
  )
{
  UINT32 Off = ReadLe16 (Rec + 0x14);
  while (Off + 16U <= RecSize) {
    UINT32 Type = ReadLe32 (Rec + Off);
    UINT32 Len  = ReadLe32 (Rec + Off + 4);
    if (Type == 0xFFFFFFFFU || Len < 16U || Off + Len > RecSize) {
      break;
    }
    if (Type == 0x10U && Rec[Off + 8] == 0) {
      UINT32 ValOff = ReadLe16 (Rec + Off + 0x14);
      UINT32 ValLen = ReadLe32 (Rec + Off + 0x10);
      if (Off + ValOff + 16U <= RecSize && ValLen >= 16U) {
        return ReadLe64 (Rec + Off + ValOff + 8U);
      }
    }
    Off += Len;
  }
  return 0;
}

STATIC
BOOLEAN
ReadNtfsFileTail (
  IN  EFI_BLOCK_IO_PROTOCOL *Blk,
  IN  UINT64                PartStartLba,
  IN  UINT64                PartNumLbas,
  IN  UINT32                SecPerClust,
  IN  CONST UINT8           *Rec,
  IN  UINT32                RecSize,
  OUT UINT8                 *OutBuf,
  IN  UINT32                MaxTailBytes,
  OUT UINT64                *OutFileSize,
  OUT UINT32                *OutReadBytes
  )
{
  UINT64        FileSize = 0;
  UINT32        AttrOff  = 0;
  UINT32        AttrLen;
  UINT8         NonRes;
  UINT64        TailStart;
  UINT32        WantBytes;

  *OutFileSize  = 0;
  *OutReadBytes = 0;

  if (!GetNtfsUnnamedDataInfo (Rec, RecSize, &FileSize, &AttrOff)) {
    return FALSE;
  }
  *OutFileSize = FileSize;
  if (FileSize == 0) {
    return TRUE;
  }

  AttrLen   = ReadLe32 (Rec + AttrOff + 4);
  NonRes    = Rec[AttrOff + 8];
  WantBytes = (FileSize > (UINT64)MaxTailBytes) ? MaxTailBytes : (UINT32)FileSize;
  TailStart = FileSize - (UINT64)WantBytes;

  if (NonRes == 0) {
    UINT32 ValOff = ReadLe16 (Rec + AttrOff + 0x14);
    UINT32 ValLen = ReadLe32 (Rec + AttrOff + 0x10);
    if (AttrOff + ValOff + ValLen > RecSize || TailStart + WantBytes > ValLen) {
      return FALSE;
    }
    CopyMem (OutBuf, Rec + AttrOff + ValOff + (UINTN)TailStart, WantBytes);
    *OutReadBytes = WantBytes;
    return TRUE;
  } else {
    UINT32        RunOff      = ReadLe16 (Rec + AttrOff + 0x20);
    NTFS_DATA_RUN Runs[NTFS_MAX_RUNS];
    UINTN         RunCount;
    UINTN         r;
    UINT32        ClustBytes  = SecPerClust * 512U;
    UINT8         *ClustBuf;
    UINT64        VcnByte     = 0;
    UINT32        Copied      = 0;

    if (RunOff >= AttrLen || AttrOff + AttrLen > RecSize) {
      return FALSE;
    }
    RunCount = DecodeNtfsDataRuns (Rec + AttrOff + RunOff, AttrLen - RunOff, Runs, NTFS_MAX_RUNS);
    if (RunCount == 0) {
      return FALSE;
    }
    ClustBuf = AllocateAlignedPages (EFI_SIZE_TO_PAGES (ClustBytes), 4096);
    if (ClustBuf == NULL) {
      return FALSE;
    }

    for (r = 0; r < RunCount && Copied < WantBytes; r++) {
      UINT64 RunBytes = MultU64x32 (Runs[r].ClusterCount, ClustBytes);
      UINT64 RunEnd   = VcnByte + RunBytes;
      if (RunEnd > TailStart && VcnByte < FileSize) {
        UINT64 c;
        UINT64 FirstC = (TailStart > VcnByte) ? DivU64x32 (TailStart - VcnByte, ClustBytes) : 0;
        for (c = FirstC; c < Runs[r].ClusterCount && Copied < WantBytes; c++) {
          UINT64 ClustStartByte = VcnByte + MultU64x32 (c, ClustBytes);
          UINT32 InOff          = (TailStart > ClustStartByte) ? (UINT32)(TailStart - ClustStartByte) : 0;
          UINT32 Avail          = ClustBytes - InOff;
          UINT32 Take           = MIN (Avail, WantBytes - Copied);

          if (Runs[r].IsSparse) {
            ZeroMem (OutBuf + Copied, Take);
          } else {
            UINT64 RelLba = MultU64x32 (Runs[r].Lcn + c, SecPerClust);
            if (RelLba + SecPerClust > PartNumLbas) {
              break;
            }
            if (EFI_ERROR (Blk->ReadBlocks (Blk, Blk->Media->MediaId, PartStartLba + RelLba, ClustBytes, ClustBuf))) {
              break;
            }
            CopyMem (OutBuf + Copied, ClustBuf + InOff, Take);
          }
          Copied += Take;
        }
      }
      VcnByte = RunEnd;
    }

    FreeAlignedPages (ClustBuf, EFI_SIZE_TO_PAGES (ClustBytes));
    *OutReadBytes = Copied;
    return (Copied > 0);
  }
}

STATIC
VOID
PrintNtfsLogTailLines (
  IN CONST CHAR16 *Label,
  IN CONST UINT8  *Data,
  IN UINT32       Len,
  IN UINTN        MaxLines
  )
{
  CHAR8   Lines[NTFS_MAX_TAIL_LINES][NTFS_MAX_LINE_CHARS + 1];
  UINTN   LineCount = 0;
  UINTN   LineIdx   = 0;
  BOOLEAN IsUtf16   = FALSE;
  UINT32  Pos       = 0;
  CHAR8   Cur[NTFS_MAX_LINE_CHARS + 1];
  UINTN   CurLen    = 0;
  UINTN   i;

  if (MaxLines > NTFS_MAX_TAIL_LINES) {
    MaxLines = NTFS_MAX_TAIL_LINES;
  }

  if (Len >= 4) {
    if (Data[0] == 0xFF && Data[1] == 0xFE) {
      IsUtf16 = TRUE;
      Pos = 2;
    } else {
      UINT32 OddZeros = 0;
      UINT32 Samples  = MIN (Len / 2U, 128U);
      for (i = 0; i < Samples; i++) {
        if (Data[i * 2 + 1] == 0x00 && Data[i * 2] >= 0x09 && Data[i * 2] <= 0x7E) {
          OddZeros++;
        }
      }
      if (Samples >= 8 && OddZeros * 2U >= Samples) {
        IsUtf16 = TRUE;
        if ((Len & 1U) != 0) {
          Pos = 1; /* keep even alignment to end */
        }
      }
    }
  }

  while (Pos < Len) {
    CHAR8 Ch;
    if (IsUtf16) {
      if (Pos + 1 >= Len) {
        break;
      }
      Ch = (Data[Pos + 1] == 0) ? (CHAR8)Data[Pos] : '?';
      Pos += 2;
    } else {
      Ch = (CHAR8)Data[Pos++];
    }

    if (Ch == '\r') {
      continue;
    }
    if (Ch == '\n') {
      while (CurLen > 0 && (Cur[CurLen - 1] == ' ' || Cur[CurLen - 1] == '\t')) {
        CurLen--;
      }
      if (CurLen > 0) {
        Cur[CurLen] = '\0';
        CopyMem (Lines[LineIdx], Cur, CurLen + 1);
        LineIdx = (LineIdx + 1) % MaxLines;
        if (LineCount < MaxLines) {
          LineCount++;
        }
        CurLen = 0;
      }
      continue;
    }
    if (Ch == '\t') {
      Ch = ' ';
    } else if ((UINT8)Ch < 0x20 || (UINT8)Ch > 0x7E) {
      Ch = '.';
    }
    if (CurLen < NTFS_MAX_LINE_CHARS) {
      Cur[CurLen++] = Ch;
    }
  }
  if (CurLen > 0) {
    Cur[CurLen] = '\0';
    CopyMem (Lines[LineIdx], Cur, CurLen + 1);
    LineIdx = (LineIdx + 1) % MaxLines;
    if (LineCount < MaxLines) {
      LineCount++;
    }
  }

  Print (L"  [%s tail (%s, %u lines)]:\n", Label, IsUtf16 ? L"UTF16" : L"ASCII", (UINT32)LineCount);
  for (i = 0; i < LineCount; i++) {
    UINTN Slot = (LineCount < MaxLines) ? i : ((LineIdx + i) % MaxLines);
    Print (L"  | %a\n", Lines[Slot]);
  }
}

STATIC
VOID
InspectWindowsNtfsBootLogs (
  VOID
  )
{
  EFI_STATUS            Status;
  UINTN                 HandleCount   = 0;
  EFI_HANDLE            *Handles      = NULL;
  EFI_BLOCK_IO_PROTOCOL *DiskBlk      = NULL;
  UINT64                PartStartLba  = 0;
  UINT64                PartNumLbas   = 0;
  UINTN                 i;
  UINT8                 *SecBuf       = NULL;
  UINT8                 *ScanBuf      = NULL;
  UINT8                 *TailBuf      = NULL;
  UINT16                BytesPerSec;
  UINT8                 SecPerClust;
  UINT32                ClustBytes;
  UINT64                MftStartClust;
  INT8                  ClustPerMft;
  UINT32                MftRecSize;
  NTFS_DATA_RUN         MftRuns[NTFS_MAX_RUNS];
  UINTN                 MftRunCount   = 0;
  UINT64                MftDataSize   = 0;
  UINT32                MftAttrOff    = 0;
  UINT32                TotalMftRecs  = 0;
  UINT32                ScannedRecs   = 0;
  UINT32                InUseRecs     = 0;
  UINT32                NtoskrnlCnt   = 0;
  UINT64                NtoskrnlSize  = 0;
  UINT32                SdbusCnt      = 0;
  UINT64                SdbusSize     = 0;
  UINT32                DmpCnt        = 0;
  CHAR8                 LastDmp[32];
  NTFS_FOUND_FILE       *Ntbtlog      = NULL;
  NTFS_FOUND_FILE       *SetupAct     = NULL;
  NTFS_FOUND_FILE       *SetupErr     = NULL;
  BOOLEAN               BootstatFound = FALSE;
  UINT64                BootstatSize  = 0;
  UINT64                BootstatMod   = 0;

  if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }
  Print (L"=== SM-P350 WINDOWS NTFS BOOTLOG INSPECTOR (userdata) ===\n");
  ZeroMem (LastDmp, sizeof (LastDmp));

  /* 1. Locate physical eMMC BlockIo and GPT partition "userdata" */
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status) || HandleCount == 0) {
    Print (L"[ERR] No BlockIo found (%r)\n", Status);
    return;
  }

  for (i = 0; i < HandleCount && DiskBlk == NULL; i++) {
    EFI_BLOCK_IO_PROTOCOL *Blk = NULL;
    UINT32                BlkSize;
    UINT8                 *HdrBuf;

    Status = gBS->HandleProtocol (Handles[i], &gEfiBlockIoProtocolGuid, (VOID **)&Blk);
    if (EFI_ERROR (Status) || Blk == NULL || Blk->Media == NULL || !Blk->Media->MediaPresent || Blk->Media->LogicalPartition) {
      continue;
    }
    BlkSize = Blk->Media->BlockSize;
    if (BlkSize != 512) {
      continue;
    }
    HdrBuf = AllocateAlignedPages (1, 4096);
    if (HdrBuf == NULL) {
      continue;
    }
    if (!EFI_ERROR (Blk->ReadBlocks (Blk, Blk->Media->MediaId, 1, 512, HdrBuf))) {
      EFI_PARTITION_TABLE_HEADER *Gpt = (EFI_PARTITION_TABLE_HEADER *)HdrBuf;
      if (Gpt->Header.Signature == EFI_PTAB_HEADER_ID &&
          Gpt->NumberOfPartitionEntries > 0 &&
          Gpt->SizeOfPartitionEntry >= sizeof (EFI_PARTITION_ENTRY))
      {
        UINTN NumEnt    = MIN ((UINTN)Gpt->NumberOfPartitionEntries, 128U);
        UINTN ReadBytes = ((NumEnt * Gpt->SizeOfPartitionEntry + 511U) / 512U) * 512U;
        UINT8 *EntBuf   = AllocateAlignedPages (EFI_SIZE_TO_PAGES (ReadBytes), 4096);
        if (EntBuf != NULL) {
          if (!EFI_ERROR (Blk->ReadBlocks (Blk, Blk->Media->MediaId, Gpt->PartitionEntryLBA, ReadBytes, EntBuf))) {
            UINTN e;
            for (e = 0; e < NumEnt; e++) {
              EFI_PARTITION_ENTRY *P = (EFI_PARTITION_ENTRY *)(EntBuf + e * Gpt->SizeOfPartitionEntry);
              if (P->StartingLBA == 0 && P->EndingLBA == 0) {
                continue;
              }
              if (CaseInsensitiveEq16 (P->PartitionName, L"userdata")) {
                DiskBlk      = Blk;
                PartStartLba = P->StartingLBA;
                PartNumLbas  = (P->EndingLBA - P->StartingLBA) + 1ULL;
                break;
              }
            }
          }
          FreeAlignedPages (EntBuf, EFI_SIZE_TO_PAGES (ReadBytes));
        }
      }
    }
    FreeAlignedPages (HdrBuf, 1);
  }
  FreePool (Handles);

  if (DiskBlk == NULL) {
    Print (L"[ERR] GPT partition 'userdata' not found!\n");
    return;
  }
  Print (
    L"[1] userdata: LBA=%lu (%lu MiB)\n",
    PartStartLba, RShiftU64 (MultU64x32 (PartNumLbas, 512), 20)
  );

  /* 2. Read NTFS VBR */
  SecBuf = AllocateAlignedPages (2, 4096); /* 8 KiB scratch */
  if (SecBuf == NULL) {
    Print (L"[ERR] Out of memory\n");
    return;
  }
  Status = DiskBlk->ReadBlocks (DiskBlk, DiskBlk->Media->MediaId, PartStartLba, 512, SecBuf);
  if (EFI_ERROR (Status)) {
    Print (L"[ERR] Read VBR failed (%r)\n", Status);
    FreeAlignedPages (SecBuf, 2);
    return;
  }
  if (CompareMem (SecBuf + 3, "NTFS    ", 8) != 0) {
    Print (L"[ERR] userdata is NOT NTFS! sig=%02x%02x%02x%02x\n", SecBuf[3], SecBuf[4], SecBuf[5], SecBuf[6]);
    FreeAlignedPages (SecBuf, 2);
    return;
  }

  BytesPerSec   = ReadLe16 (SecBuf + 0x0B);
  SecPerClust   = SecBuf[0x0D];
  MftStartClust = ReadLe64 (SecBuf + 0x30);
  ClustPerMft   = (INT8)SecBuf[0x40];
  ClustBytes    = (UINT32)BytesPerSec * (UINT32)SecPerClust;
  MftRecSize    = (ClustPerMft < 0) ? (1U << (UINT32)(-ClustPerMft)) : ((UINT32)ClustPerMft * ClustBytes);

  if (BytesPerSec != 512 || SecPerClust == 0 || ClustBytes > 65536U || (MftRecSize != 1024U && MftRecSize != 4096U)) {
    Print (L"[ERR] Unsupported NTFS geom: bps=%u spc=%u mftRec=%u\n", BytesPerSec, SecPerClust, MftRecSize);
    FreeAlignedPages (SecBuf, 2);
    return;
  }

  /* 3. Read MFT Record 0 ($MFT) and Record 3 ($Volume) */
  Status = DiskBlk->ReadBlocks (
             DiskBlk, DiskBlk->Media->MediaId,
             PartStartLba + MultU64x32 (MftStartClust, SecPerClust),
             4096, SecBuf
           );
  if (EFI_ERROR (Status) || !ApplyNtfsUsaFixup (SecBuf, MftRecSize)) {
    Print (L"[ERR] Failed to read/fixup $MFT rec 0 (%r)\n", Status);
    FreeAlignedPages (SecBuf, 2);
    return;
  }

  if (!GetNtfsUnnamedDataInfo (SecBuf, MftRecSize, &MftDataSize, &MftAttrOff) || SecBuf[MftAttrOff + 8] == 0) {
    Print (L"[ERR] $MFT has no non-resident $DATA\n");
    FreeAlignedPages (SecBuf, 2);
    return;
  }
  {
    UINT32 AttrLen = ReadLe32 (SecBuf + MftAttrOff + 4);
    UINT32 RunOff  = ReadLe16 (SecBuf + MftAttrOff + 0x20);
    if (RunOff < AttrLen && MftAttrOff + AttrLen <= MftRecSize) {
      MftRunCount = DecodeNtfsDataRuns (SecBuf + MftAttrOff + RunOff, AttrLen - RunOff, MftRuns, NTFS_MAX_RUNS);
    }
  }
  TotalMftRecs = (UINT32)DivU64x32 (MftDataSize, MftRecSize);
  Print (
    L"[2] NTFS: clus=%uB mftRec=%uB mftLcn=%lu recs=%u runs=%u\n",
    ClustBytes, MftRecSize, MftStartClust, TotalMftRecs, (UINT32)MftRunCount
  );

  /* Inspect $Volume (MFT record 3, at byte offset 3 * MftRecSize inside run 0) */
  if (MftRecSize == 1024U && ApplyNtfsUsaFixup (SecBuf + 3 * 1024U, 1024U)) {
    UINT8  *VolRec   = SecBuf + 3 * 1024U;
    UINT32 Off       = ReadLe16 (VolRec + 0x14);
    UINT16 VolFlags  = 0;
    UINT8  MajVer    = 0;
    UINT8  MinVer    = 0;
    BOOLEAN HasInfo  = FALSE;
    CHAR8  Label[32];
    ZeroMem (Label, sizeof (Label));

    while (Off + 16U <= 1024U) {
      UINT32 Type = ReadLe32 (VolRec + Off);
      UINT32 Len  = ReadLe32 (VolRec + Off + 4);
      if (Type == 0xFFFFFFFFU || Len < 16U || Off + Len > 1024U) {
        break;
      }
      if (Type == 0x60U && VolRec[Off + 8] == 0) {
        UINT32 ValOff = ReadLe16 (VolRec + Off + 0x14);
        UINT32 ValLen = ReadLe32 (VolRec + Off + 0x10);
        UINTN  Chars  = MIN (ValLen / 2U, sizeof (Label) - 1);
        UINTN  k;
        for (k = 0; k < Chars && Off + ValOff + k * 2 + 1 < 1024U; k++) {
          UINT8 Ch = VolRec[Off + ValOff + k * 2];
          Label[k] = (Ch >= 0x20 && Ch <= 0x7E) ? (CHAR8)Ch : '?';
        }
      } else if (Type == 0x70U && VolRec[Off + 8] == 0) {
        UINT32 ValOff = ReadLe16 (VolRec + Off + 0x14);
        UINT32 ValLen = ReadLe32 (VolRec + Off + 0x10);
        if (ValLen >= 12U && Off + ValOff + 12U <= 1024U) {
          MajVer   = VolRec[Off + ValOff + 8];
          MinVer   = VolRec[Off + ValOff + 9];
          VolFlags = ReadLe16 (VolRec + Off + ValOff + 10);
          HasInfo  = TRUE;
        }
      }
      Off += Len;
    }
    if (HasInfo) {
      Print (
        L"[3] $Volume: \"%a\" NTFS v%u.%u DIRTY=%s (flags=0x%04x)\n",
        Label, MajVer, MinVer, (VolFlags & 1U) ? L"YES" : L"NO", VolFlags
      );
    }
  }

  /* 4. Scan $MFT for boot logs & sanity targets */
  Ntbtlog  = AllocateZeroPool (sizeof (NTFS_FOUND_FILE));
  SetupAct = AllocateZeroPool (sizeof (NTFS_FOUND_FILE));
  SetupErr = AllocateZeroPool (sizeof (NTFS_FOUND_FILE));
  ScanBuf  = AllocateAlignedPages (EFI_SIZE_TO_PAGES (NTFS_SCAN_CHUNK_BYTES), 4096);
  TailBuf  = AllocateZeroPool (NTFS_TAIL_READ_BYTES);

  if (Ntbtlog != NULL && SetupAct != NULL && SetupErr != NULL && ScanBuf != NULL && TailBuf != NULL) {
    UINT32 MaxRecs = MIN (TotalMftRecs, NTFS_MAX_MFT_SCAN);
    UINT32 ChunkClusts = NTFS_SCAN_CHUNK_BYTES / ClustBytes;
    UINTN  r;

    if (ChunkClusts == 0) {
      ChunkClusts = 1;
    }
    Print (L"[4] Scanning $MFT (%u recs)... ", MaxRecs);

    for (r = 0; r < MftRunCount && ScannedRecs < MaxRecs; r++) {
      UINT64 ClustDone = 0;
      if (MftRuns[r].IsSparse) {
        UINT64 SkipRecs = DivU64x32 (MultU64x32 (MftRuns[r].ClusterCount, ClustBytes), MftRecSize);
        ScannedRecs = (ScannedRecs + (UINT32)SkipRecs > MaxRecs) ? MaxRecs : (ScannedRecs + (UINT32)SkipRecs);
        continue;
      }
      while (ClustDone < MftRuns[r].ClusterCount && ScannedRecs < MaxRecs) {
        UINT64 RemClust  = MftRuns[r].ClusterCount - ClustDone;
        UINT32 DoClust   = (RemClust > ChunkClusts) ? ChunkClusts : (UINT32)RemClust;
        UINT32 ReadBytes = DoClust * ClustBytes;
        UINT64 RelLba    = MultU64x32 (MftRuns[r].Lcn + ClustDone, SecPerClust);
        UINT32 OffInBuf;

        if (RelLba + MultU64x32 (DoClust, SecPerClust) > PartNumLbas) {
          break;
        }
        Status = DiskBlk->ReadBlocks (DiskBlk, DiskBlk->Media->MediaId, PartStartLba + RelLba, ReadBytes, ScanBuf);
        if (EFI_ERROR (Status)) {
          Print (L"[read err %r] ", Status);
          break;
        }

        for (OffInBuf = 0; OffInBuf + MftRecSize <= ReadBytes && ScannedRecs < MaxRecs; OffInBuf += MftRecSize, ScannedRecs++) {
          UINT8  *Rec = ScanBuf + OffInBuf;
          UINT16 Flags;
          UINT32 AttrOff;

          if (Rec[0] != 'F' || Rec[1] != 'I' || Rec[2] != 'L' || Rec[3] != 'E') {
            continue;
          }
          Flags = ReadLe16 (Rec + 0x16);
          if ((Flags & 0x0001U) == 0 || (Flags & 0x0002U) != 0) {
            continue; /* unused or directory */
          }
          InUseRecs++;
          if (!ApplyNtfsUsaFixup (Rec, MftRecSize)) {
            continue;
          }

          AttrOff = ReadLe16 (Rec + 0x14);
          while (AttrOff + 16U <= MftRecSize) {
            UINT32 Type = ReadLe32 (Rec + AttrOff);
            UINT32 Len  = ReadLe32 (Rec + AttrOff + 4);
            if (Type == 0xFFFFFFFFU || Len < 16U || AttrOff + Len > MftRecSize) {
              break;
            }
            if (Type == 0x30U && Rec[AttrOff + 8] == 0) {
              UINT32 ValOff = ReadLe16 (Rec + AttrOff + 0x14);
              UINT32 ValLen = ReadLe32 (Rec + AttrOff + 0x10);
              if (ValLen >= 0x44U && AttrOff + ValOff + ValLen <= MftRecSize) {
                CONST UINT8 *Fn     = Rec + AttrOff + ValOff;
                UINTN       NameLen = Fn[0x40];
                if (0x42U + NameLen * 2U <= ValLen) {
                  CONST UINT8 *NamePtr = Fn + 0x42;
                  UINT64      FSize    = 0;
                  UINT32      DummyOff = 0;

                  if (NtfsNameEq16 (NamePtr, NameLen, L"ntbtlog.txt")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    if (!Ntbtlog->Found || FSize >= Ntbtlog->DataSize) {
                      Ntbtlog->Found    = TRUE;
                      Ntbtlog->DataSize = FSize;
                      Ntbtlog->ModTime  = GetNtfsModTime (Rec, MftRecSize);
                      Ntbtlog->MftIndex = ScannedRecs;
                      CopyMem (Ntbtlog->Record, Rec, MftRecSize);
                    }
                    break;
                  } else if (NtfsNameEq16 (NamePtr, NameLen, L"setupact.log")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    if (!SetupAct->Found || FSize >= SetupAct->DataSize) {
                      SetupAct->Found    = TRUE;
                      SetupAct->DataSize = FSize;
                      SetupAct->ModTime  = GetNtfsModTime (Rec, MftRecSize);
                      SetupAct->MftIndex = ScannedRecs;
                      CopyMem (SetupAct->Record, Rec, MftRecSize);
                    }
                    break;
                  } else if (NtfsNameEq16 (NamePtr, NameLen, L"setuperr.log")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    if (!SetupErr->Found || FSize >= SetupErr->DataSize) {
                      SetupErr->Found    = TRUE;
                      SetupErr->DataSize = FSize;
                      SetupErr->ModTime  = GetNtfsModTime (Rec, MftRecSize);
                      SetupErr->MftIndex = ScannedRecs;
                      CopyMem (SetupErr->Record, Rec, MftRecSize);
                    }
                    break;
                  } else if (NtfsNameEq16 (NamePtr, NameLen, L"bootstat.dat")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    BootstatFound = TRUE;
                    BootstatSize  = FSize;
                    BootstatMod   = GetNtfsModTime (Rec, MftRecSize);
                    break;
                  } else if (NtfsNameEq16 (NamePtr, NameLen, L"ntoskrnl.exe")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    NtoskrnlCnt++;
                    if (FSize > NtoskrnlSize) {
                      NtoskrnlSize = FSize;
                    }
                    break;
                  } else if (NtfsNameEq16 (NamePtr, NameLen, L"sdbus.sys")) {
                    GetNtfsUnnamedDataInfo (Rec, MftRecSize, &FSize, &DummyOff);
                    SdbusCnt++;
                    if (FSize > SdbusSize) {
                      SdbusSize = FSize;
                    }
                    break;
                  } else if (NtfsNameEndsWithDmp (NamePtr, NameLen)) {
                    UINTN k;
                    UINTN Cpy = MIN (NameLen, sizeof (LastDmp) - 1);
                    DmpCnt++;
                    ZeroMem (LastDmp, sizeof (LastDmp));
                    for (k = 0; k < Cpy; k++) {
                      UINT8 Ch = NamePtr[k * 2];
                      LastDmp[k] = (Ch >= 0x20 && Ch <= 0x7E) ? (CHAR8)Ch : '?';
                    }
                    break;
                  }
                }
              }
            }
            AttrOff += Len;
          }
        }
        ClustDone += DoClust;
      }
    }

    Print (L"done (%u files).\n", InUseRecs);
    Print (
      L"[5] Sanity: ntoskrnl=%u(%luK) sdbus=%u(%luK) dmp=%u(%a)\n",
      NtoskrnlCnt, RShiftU64 (NtoskrnlSize, 10),
      SdbusCnt, RShiftU64 (SdbusSize, 10),
      DmpCnt, (DmpCnt > 0) ? LastDmp : "none"
    );
    Print (
      L"    bootstat.dat=%s(sz=%lu mod=%016lx)\n",
      BootstatFound ? L"YES" : L"NO", BootstatSize, BootstatMod
    );
    Print (
      L"[6] ntbtlog.txt=%s(sz=%lu) setupact=%s(sz=%lu) setuperr=%s(sz=%lu)\n",
      Ntbtlog->Found ? L"FOUND" : L"NONE", Ntbtlog->DataSize,
      SetupAct->Found ? L"FOUND" : L"NONE", SetupAct->DataSize,
      SetupErr->Found ? L"FOUND" : L"NONE", SetupErr->DataSize
    );

    if (Ntbtlog->Found) {
      UINT64 FSize = 0;
      UINT32 RBytes = 0;
      if (ReadNtfsFileTail (DiskBlk, PartStartLba, PartNumLbas, SecPerClust,
                            Ntbtlog->Record, MftRecSize, TailBuf, NTFS_TAIL_READ_BYTES,
                            &FSize, &RBytes) && RBytes > 0)
      {
        PrintNtfsLogTailLines (L"ntbtlog.txt", TailBuf, RBytes, 20U);
      } else {
        Print (L"  [WARN] ntbtlog.txt found (%luB) but tail read returned %uB\n", FSize, RBytes);
      }
    } else {
      Print (L"  >>> VERDICT: ntbtlog.txt NOT FOUND (Windows did NOT mount C: yet!)\n");
      if (SetupErr->Found && SetupErr->DataSize > 0) {
        UINT64 FSize = 0;
        UINT32 RBytes = 0;
        if (ReadNtfsFileTail (DiskBlk, PartStartLba, PartNumLbas, SecPerClust,
                              SetupErr->Record, MftRecSize, TailBuf, NTFS_TAIL_READ_BYTES,
                              &FSize, &RBytes) && RBytes > 0)
        {
          PrintNtfsLogTailLines (L"setuperr.log", TailBuf, RBytes, 8U);
        }
      }
      if (SetupAct->Found && SetupAct->DataSize > 0) {
        UINT64 FSize = 0;
        UINT32 RBytes = 0;
        if (ReadNtfsFileTail (DiskBlk, PartStartLba, PartNumLbas, SecPerClust,
                              SetupAct->Record, MftRecSize, TailBuf, NTFS_TAIL_READ_BYTES,
                              &FSize, &RBytes) && RBytes > 0)
        {
          PrintNtfsLogTailLines (L"setupact.log", TailBuf, RBytes, 8U);
        }
      }
    }
  }

  {
    UINT32 PreC1 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U);
    UINT32 PreC2 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U);
    UINT32 RstUs = 0;
    UINT32 PostC1, PostC2;
    MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x11CU, 0x422CC8B2U);
    MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x120U, 0x00000000U);
    MemoryFence ();
    DiagDoResetMask (0x01U, &RstUs);
    PostC1 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U);
    PostC2 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U);
    Print (
      L"[7] SDC1 PRE(%08x,%08x) POST-RST(%08x,%08x) (Power+Vol-)\n",
      PreC1, PreC2, PostC1, PostC2
    );
  }

  if (TailBuf != NULL) {
    FreePool (TailBuf);
  }
  if (ScanBuf != NULL) {
    FreeAlignedPages (ScanBuf, EFI_SIZE_TO_PAGES (NTFS_SCAN_CHUNK_BYTES));
  }
  if (SetupErr != NULL) {
    FreePool (SetupErr);
  }
  if (SetupAct != NULL) {
    FreePool (SetupAct);
  }
  if (Ntbtlog != NULL) {
    FreePool (Ntbtlog);
  }
  FreeAlignedPages (SecBuf, 2);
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
  BOOLEAN                   RunNtfsLog   = FALSE;
  BOOLEAN                   RunSdcXrayHw = FALSE;

  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage)) &&
      LoadedImage != NULL &&
      LoadedImage->LoadOptions != NULL &&
      LoadedImage->LoadOptionsSize >= 6)
  {
    if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"pause") != NULL) {
      ShouldPause = TRUE;
    }
    if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"ntfs-log") != NULL) {
      RunNtfsLog = TRUE;
    } else if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"sdc-xray") != NULL) {
      RunSdcXrayHw = TRUE;
    }
  }

  if (RunSdcXrayHw) {
    RunSdc1XrayDiag ();
    while (TRUE) {
      MicroSecondDelay (100000);
    }
  }

  if (RunNtfsLog) {
    InspectWindowsNtfsBootLogs ();
    while (TRUE) {
      MicroSecondDelay (100000);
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
