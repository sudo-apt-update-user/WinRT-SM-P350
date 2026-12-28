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

STATIC volatile UINT32 mIrq155Count = 0;
STATIC volatile UINT16 mIrq155Nrml  = 0;
STATIC volatile UINT16 mIrq155Err   = 0;
STATIC EFI_HARDWARE_INTERRUPT_PROTOCOL *mDiagIntr = NULL;

STATIC
VOID
EFIAPI
DiagSdc1Isr (
  IN HARDWARE_INTERRUPT_SOURCE  Source,
  IN EFI_SYSTEM_CONTEXT         SystemContext
  )
{
  UINT16 Nrml;
  UINT16 Err;

  (VOID)SystemContext;
  Nrml = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x30U);
  Err  = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x32U);
  mIrq155Count++;
  mIrq155Nrml |= Nrml;
  mIrq155Err  |= Err;
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, Nrml);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, Err);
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
VOID
DiagSendSdhciCmd (
  IN  CONST CHAR16 *Label,
  IN  UINT16       CmdReg,
  IN  UINT32       Arg,
  OUT UINT16       *OutRawNrml,
  OUT UINT16       *OutRawErr
  )
{
  UINT32 StartCnt;
  UINT32 WaitUs;
  UINT16 RawNrml = 0;
  UINT16 RawErr  = 0;
  UINT32 Resp0   = 0;
  UINT32 PState;

  mIrq155Nrml = 0;
  mIrq155Err  = 0;
  StartCnt    = mIrq155Count;

  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x34U, 0x000BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x36U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x38U, 0x000BU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x3AU, 0xFFFFU);
  MmioWrite8  (APQ8016_SDC1_HC_BASE + 0x2EU, 0x0EU);
  MemoryFence ();

  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x08U, Arg);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0CU, 0x0000U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x0EU, CmdReg);
  MemoryFence ();

  for (WaitUs = 0; WaitUs < 100000U; WaitUs += 100U) {
    if (mIrq155Count != StartCnt) {
      break;
    }
    RawNrml = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x30U);
    RawErr  = MmioRead16 (APQ8016_SDC1_HC_BASE + 0x32U);
    if ((RawNrml & 0x8001U) != 0 || RawErr != 0) {
      break;
    }
    MicroSecondDelay (100);
  }

  Resp0  = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10U);
  PState = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U);

  Print (
    L"    %s: irq=%u(%uus) isr=%04x/%04x raw=%04x/%04x r0=%08x ps=%08x\n",
    Label,
    mIrq155Count - StartCnt,
    WaitUs,
    mIrq155Nrml,
    mIrq155Err,
    RawNrml,
    RawErr,
    Resp0,
    PState
  );

  if (OutRawNrml != NULL) {
    *OutRawNrml = RawNrml;
  }
  if (OutRawErr != NULL) {
    *OutRawErr = RawErr;
  }
}

STATIC
VOID
DiagDumpPendingSpis (
  VOID
  )
{
  UINT32 Word;
  UINT32 Bit;
  UINT32 Found = 0;

  Print (L"    GIC pending SPIs:");
  for (Word = 1; Word < 12; Word++) {
    UINT32 Pend = MmioRead32 (APQ8016_GICD_BASE + 0x200U + Word * 4U);
    if (Pend == 0) {
      continue;
    }
    for (Bit = 0; Bit < 32; Bit++) {
      if ((Pend & (1U << Bit)) != 0) {
        Print (L" %u", Word * 32U + Bit);
        Found++;
      }
    }
  }
  if (Found == 0) {
    Print (L" (none)");
  }
  Print (L"\n");
}

STATIC
VOID
RunSdc1XrayDiag (
  VOID
  )
{
  EFI_HARDWARE_INTERRUPT2_PROTOCOL *Intr2 = NULL;
  EFI_STATUS                       Status;
  UINT32                           Timeout;
  UINT32                           MciWait;
  UINT32                           RstWait;
  UINT32                           ClkWait;
  UINT32                           Caps1;
  UINT32                           Caps2;
  UINT32                           Ver;
  UINT16                           RawNrml = 0;
  UINT16                           RawErr  = 0;
  UINT32                           PwrBefore;
  UINT32                           PwrAfter;
  UINT32                           GicCfg155;
  UINT32                           GicTgt155;
  UINT32                           GicEn155;
  UINT32                           GicPend155;

  if (gST->ConOut != NULL) {
    gST->ConOut->ClearScreen (gST->ConOut);
  }

  Print (L"=== SM-P350 LIVE SDC1 (0x07824000/0x07824900) & GIC155 X-RAY ===\n");

  /* [0] Clocks */
  Print (
    L"[0] CLKS: APPS=%08x AHB=%08x RCGR=%08x\n",
    MmioRead32 (APQ8016_GCC_SDCC1_BASE + 0x18U),
    MmioRead32 (APQ8016_GCC_SDCC1_BASE + 0x1CU),
    MmioRead32 (APQ8016_GCC_SDCC1_BASE + 0x08U)
  );

  /* [1] Pre-reset snapshot */
  Ver = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x50U);
  GicCfg155 = (MmioRead32 (APQ8016_GICD_BASE + 0xC00U + (APQ8016_GSIV_SDC1_HC / 16U) * 4U)
               >> ((APQ8016_GSIV_SDC1_HC % 16U) * 2U)) & 3U;
  GicTgt155 = MmioRead8 (APQ8016_GICD_BASE + 0x800U + APQ8016_GSIV_SDC1_HC);
  Print (
    L"[1] PRE: VER=%08x HCMODE=%08x VSPEC=%08x\n",
    Ver,
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x78U),
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10CU)
  );
  Print (
    L"    PWR: STS=%02x MASK=%02x CTL=%02x | HC_PWR=%02x HC_CLK=%04x\n",
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU,
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xE0U) & 0xFFU,
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xE8U) & 0xFFU,
    MmioRead8  (APQ8016_SDC1_HC_BASE + 0x29U),
    MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU)
  );
  Print (
    L"    CAPS1=%08x CAPS2=%08x PSTATE=%08x\n",
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U),
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U),
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U)
  );
  Print (
    L"    GIC: TYPER=%08x TGT155=%02x CFG155=%u CTLR=%08x\n",
    MmioRead32 (APQ8016_GICD_BASE + 0x004U),
    GicTgt155,
    GicCfg155,
    MmioRead32 (APQ8016_GICD_BASE + 0x000U)
  );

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

  /* [2] Run exact sdhci_msm_exit_bs_prepare() sequence */
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0x0U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x38U, 0x0U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x3AU, 0x0U);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x30U, 0xFFFFU);
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x32U, 0xFFFFU);
  DiagClearPwrctl ();

  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0x00U,
               MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x00U) | (1U << 7));
  MemoryFence ();
  for (MciWait = 0; MciWait < 10000U; MciWait += 10U) {
    if ((MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x6CU) & 1U) == 0) {
      break;
    }
    MicroSecondDelay (10);
  }
  for (RstWait = 0; RstWait < 10000U; RstWait += 10U) {
    if ((MmioRead32 (APQ8016_SDC1_MCI_BASE + 0x00U) & (1U << 7)) == 0) {
      break;
    }
    MicroSecondDelay (10);
  }
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0x78U, 1U);
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0U);
  DiagClearPwrctl ();
  MmioWrite32 (APQ8016_SDC1_MCI_BASE + 0xE0U, 0U);

  Caps1 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U);
  Caps1 = (Caps1 & ~(3U << 30)) | (1U << 30) | 0x06040000U;
  MmioWrite32 (APQ8016_SDC1_HC_BASE + 0x11CU, Caps1);
  MemoryFence ();

  Caps1 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x40U);
  Caps2 = MmioRead32 (APQ8016_SDC1_HC_BASE + 0x44U);
  Print (
    L"[2] POST-SW_RST: mci=%uus rst=%uus PWRSTS=%02x MASK=%02x\n",
    MciWait, RstWait,
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU,
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xE0U) & 0xFFU
  );
  Print (
    L"    CAPS1=%08x CAPS2=%08x PSTATE=%08x VSPEC=%08x\n",
    Caps1, Caps2,
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U),
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x10CU)
  );

  /* [3] Emulate generic Windows sdbus.sys WITHOUT PWRCTL ACK */
  Print (L"[3] EMULATE sdbus.sys (NO PWRCTL_CTL ACK):\n");

  /* A) RESET_ALL */
  MmioWrite8 (APQ8016_SDC1_HC_BASE + 0x2FU, 0x01U);
  MemoryFence ();
  for (Timeout = 0; Timeout < 100000U; Timeout += 100U) {
    if ((MmioRead8 (APQ8016_SDC1_HC_BASE + 0x2FU) & 0x01U) == 0) {
      break;
    }
    MicroSecondDelay (100);
  }
  Print (
    L"    A) RESET_ALL: %s (%uus) reg=%02x pwrsts=%02x\n",
    ((MmioRead8 (APQ8016_SDC1_HC_BASE + 0x2FU) & 1U) == 0) ? L"OK" : L"TIMEOUT",
    Timeout,
    MmioRead8 (APQ8016_SDC1_HC_BASE + 0x2FU),
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU
  );

  /* B) PWR_CTRL = 3.0V + BUS_ON */
  MmioWrite8 (APQ8016_SDC1_HC_BASE + 0x29U, 0x0CU);
  MmioWrite8 (APQ8016_SDC1_HC_BASE + 0x29U, 0x0DU);
  MemoryFence ();
  MicroSecondDelay (5000);
  Print (
    L"    B) PWR=0x0D: rb=%02x pwrsts=%02x pstate=%08x\n",
    MmioRead8 (APQ8016_SDC1_HC_BASE + 0x29U),
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU,
    MmioRead32 (APQ8016_SDC1_HC_BASE + 0x24U)
  );

  /* C) CLK 400 kHz */
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU, (UINT16)((250U << 8) | 0x01U));
  MemoryFence ();
  for (ClkWait = 0; ClkWait < 50000U; ClkWait += 100U) {
    if ((MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) & 0x02U) != 0) {
      break;
    }
    MicroSecondDelay (100);
  }
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU,
               MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) | 0x04U);
  MemoryFence ();
  MicroSecondDelay (2000);
  Print (
    L"    C) CLK400k: %s (%uus) clk=%04x pwrsts=%02x\n",
    ((MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) & 0x02U) != 0) ? L"STABLE" : L"TIMEOUT",
    ClkWait,
    MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU),
    MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU
  );

  /* D & E) CMD0 + CMD1 without PWRCTL ACK */
  DiagSendSdhciCmd (L"D) CMD0", 0x0000U, 0x00000000U, &RawNrml, &RawErr);
  if (mIrq155Count == 0 && (RawNrml != 0 || RawErr != 0)) {
    DiagDumpPendingSpis ();
  }
  DiagSendSdhciCmd (L"E) CMD1", 0x0102U, 0x40FF8080U, &RawNrml, &RawErr);

  /* [4] Now ACK PWRCTL and re-test! */
  PwrBefore = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
  DiagClearPwrctl ();
  MicroSecondDelay (2000);
  PwrAfter  = MmioRead32 (APQ8016_SDC1_MCI_BASE + 0xDCU) & 0xFFU;
  Print (L"[4] AFTER PWRCTL_ACK (sts %02x->%02x) + RE-CLK:\n", PwrBefore, PwrAfter);

  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU, (UINT16)((250U << 8) | 0x01U));
  for (ClkWait = 0; ClkWait < 50000U; ClkWait += 100U) {
    if ((MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) & 0x02U) != 0) {
      break;
    }
    MicroSecondDelay (100);
  }
  MmioWrite16 (APQ8016_SDC1_HC_BASE + 0x2CU,
               MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) | 0x04U);
  MicroSecondDelay (2000);
  Print (
    L"    CLK=%04x (%s) HC_PWR=%02x\n",
    MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU),
    ((MmioRead16 (APQ8016_SDC1_HC_BASE + 0x2CU) & 0x02U) != 0) ? L"STABLE" : L"TIMEOUT",
    MmioRead8 (APQ8016_SDC1_HC_BASE + 0x29U)
  );
  DiagSendSdhciCmd (L"F) CMD0", 0x0000U, 0x00000000U, &RawNrml, &RawErr);
  if (mIrq155Count == 0 && (RawNrml != 0 || RawErr != 0)) {
    DiagDumpPendingSpis ();
  }
  DiagSendSdhciCmd (L"G) CMD1", 0x0102U, 0x40FF8080U, &RawNrml, &RawErr);

  /* [5] Final GIC155 register state */
  GicEn155   = (MmioRead32 (APQ8016_GICD_BASE + 0x100U + (APQ8016_GSIV_SDC1_HC / 32U) * 4U)
                >> (APQ8016_GSIV_SDC1_HC % 32U)) & 1U;
  GicPend155 = (MmioRead32 (APQ8016_GICD_BASE + 0x200U + (APQ8016_GSIV_SDC1_HC / 32U) * 4U)
                >> (APQ8016_GSIV_SDC1_HC % 32U)) & 1U;
  GicCfg155  = (MmioRead32 (APQ8016_GICD_BASE + 0xC00U + (APQ8016_GSIV_SDC1_HC / 16U) * 4U)
                >> ((APQ8016_GSIV_SDC1_HC % 16U) * 2U)) & 3U;
  Print (
    L"[5] GIC155: EN=%u PEND=%u CFG=%u TOTAL_IRQ155=%u\n",
    GicEn155, GicPend155, GicCfg155, mIrq155Count
  );
  Print (L"\n[Toma foto de esta pantalla y enviala. Power+Vol- para reiniciar]\n");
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
  BOOLEAN                   RunSdcXray   = FALSE;

  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage)) &&
      LoadedImage != NULL &&
      LoadedImage->LoadOptions != NULL &&
      LoadedImage->LoadOptionsSize >= 6)
  {
    if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"pause") != NULL) {
      ShouldPause = TRUE;
    }
    if (StrStr ((CHAR16 *)LoadedImage->LoadOptions, L"sdc-xray") != NULL) {
      RunSdcXray = TRUE;
    }
  }

  if (RunSdcXray) {
    RunSdc1XrayDiag ();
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
