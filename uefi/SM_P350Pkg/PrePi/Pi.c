// Pi.c: Entry point for SEC (PrePi) on Samsung SM-P350 (APQ8016 / Snapdragon 410).

#include "Pi.h"

#include <Pi/PiBootMode.h>
#include <Pi/PiHob.h>
#include <PiDxe.h>
#include <PiPei.h>

#include <Guid/LzmaDecompress.h>
#include <Ppi/GuidedSectionExtraction.h>

#include <Library/ArmLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugAgentLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PeCoffGetEntryPointLib.h>
#include <Library/PerformanceLib.h>
#include <Library/PrePiHobListPointerLib.h>
#include <Library/PrePiLib.h>
#include <Library/SerialPortLib.h>

VOID EFIAPI ProcessLibraryConstructorList (VOID);

/* APQ8016 / MSM8916 MDSS MDP5 Registers (verified against lk2nd msm8916/clock.h & iomap.h) */
#define APQ8016_MDSS_GDSCR                 0x0184D078U  /* MDP_GDSCR = REG_MM(0x4D078) */
#define APQ8016_MDSS_GDSC_POWER_ON         (1U << 31)

#define APQ8016_MDP_BASE                   0x01A00000U
#define APQ8016_MDP_CTL_0_BASE             (APQ8016_MDP_BASE + 0x2000U)
#define APQ8016_MDP_CTL_TOP                0x0014U
#define APQ8016_MDP_CTL_FLUSH              0x0018U
#define APQ8016_MDP_CTL_START              0x001CU

#define APQ8016_MDP_VP_0_VIG_0_BASE        (APQ8016_MDP_BASE + 0x5000U)
#define APQ8016_MDP_VP_0_RGB_0_BASE        (APQ8016_MDP_BASE + 0x15000U)
#define APQ8016_MDP_VP_0_RGB_1_BASE        (APQ8016_MDP_BASE + 0x17000U)
#define APQ8016_MDP_VP_0_DMA_0_BASE        (APQ8016_MDP_BASE + 0x25000U)
#define APQ8016_MDP_VP_0_DMA_1_BASE        (APQ8016_MDP_BASE + 0x27000U)

#define APQ8016_PIPE_SSPP_SRC_IMG_SIZE     0x0004U
#define APQ8016_PIPE_SSPP_SRC0_ADDR        0x0014U
#define APQ8016_PIPE_SSPP_SRC_YSTRIDE      0x0024U
#define APQ8016_PIPE_SSPP_SRC_FORMAT       0x0030U
#define APQ8016_PIPE_SSPP_SRC_UNPACK_PAT   0x0034U

/* 32-bit BGRA/BGRX (little-endian B,G,R,X) required by Windows bootarm.efi & BasicDisplay.sys */
#define MDP5_FORMAT_BGRX8888               0x000236FFU
#define MDP5_UNPACK_BGRX8888               0x03020001U

STATIC CONST CHAR8 *mMdpPipeName  = "NONE";
STATIC UINT32       mMdpOldFbAddr = 0;
STATIC UINT32       mMdpLiveW     = 0;
STATIC UINT32       mMdpLiveH     = 0;

STATIC
VOID
Mdp5SwitchToBgra32 (
  VOID
  )
{
  CONST struct {
    CONST CHAR8 *Name;
    UINT32       PipeBase;
    UINT32       FlushBit;
  } Pipes[] = {
    { "RGB_0", APQ8016_MDP_VP_0_RGB_0_BASE, (1U << 3)  },
    { "VIG_0", APQ8016_MDP_VP_0_VIG_0_BASE, (1U << 0)  },
    { "DMA_0", APQ8016_MDP_VP_0_DMA_0_BASE, (1U << 11) },
    { "RGB_1", APQ8016_MDP_VP_0_RGB_1_BASE, (1U << 4)  },
    { "DMA_1", APQ8016_MDP_VP_0_DMA_1_BASE, (1U << 12) },
  };

  UINT32 FbBase   = FixedPcdGet32 (PcdMipiFrameBufferAddress);
  UINT32 Width    = FixedPcdGet32 (PcdMipiFrameBufferWidth);
  UINT32 Height   = FixedPcdGet32 (PcdMipiFrameBufferHeight);
  UINT32 FbSize;
  UINTN  Idx;
  UINT32 Px;
  UINT32 *Fb32;

  /* Guard MMIO access: only touch MDP5 if MDSS GDSC power domain is ON (0x0184D078 bit 31) */
  if ((MmioRead32 (APQ8016_MDSS_GDSCR) & APQ8016_MDSS_GDSC_POWER_ON) == 0) {
    return;
  }

  for (Idx = 0; Idx < ARRAY_SIZE (Pipes); Idx++) {
    UINT32 CurAddr = MmioRead32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC0_ADDR);
    if (CurAddr == 0) {
      continue;
    }

    UINT32 ImgSize = MmioRead32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC_IMG_SIZE);
    UINT32 LiveW   = ImgSize & 0xFFFFU;
    UINT32 LiveH   = (ImgSize >> 16) & 0xFFFFU;
    if (LiveW >= 320 && LiveW <= 2048 && LiveH >= 320 && LiveH <= 2048) {
      Width  = LiveW;
      Height = LiveH;
    }

    mMdpPipeName  = Pipes[Idx].Name;
    mMdpOldFbAddr = CurAddr;
    mMdpLiveW     = Width;
    mMdpLiveH     = Height;

    FbSize = Width * Height * 4U;
    ZeroMem ((VOID *)(UINTN)FbBase, FbSize);

    /* Paint a crisp 8-pixel WinRT cyan bar at top for instant visual bring-up telemetry */
    Fb32 = (UINT32 *)(UINTN)FbBase;
    for (Px = 0; Px < Width * 8U; Px++) {
      Fb32[Px] = 0xFF00B7F1U;
    }
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FbBase, FbSize);

    /* Reprogram active Samsung/lk2nd splash pipe to 32-bit BGRX at cont_splash_mem (0x83000000) */
    MmioWrite32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC0_ADDR, FbBase);
    MmioWrite32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC_YSTRIDE, Width * 4U);
    MmioWrite32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC_FORMAT, MDP5_FORMAT_BGRX8888);
    MmioWrite32 (Pipes[Idx].PipeBase + APQ8016_PIPE_SSPP_SRC_UNPACK_PAT, MDP5_UNPACK_BGRX8888);

    /* Latch updated SSPP pipe on next VSYNC */
    MmioWrite32 (APQ8016_MDP_CTL_0_BASE + APQ8016_MDP_CTL_FLUSH, Pipes[Idx].FlushBit);

    /* If panel is Command Mode (CTL_TOP bit 17), also trigger a refresh */
    if ((MmioRead32 (APQ8016_MDP_CTL_0_BASE + APQ8016_MDP_CTL_TOP) & (1U << 17)) != 0) {
      MmioWrite32 (APQ8016_MDP_CTL_0_BASE + APQ8016_MDP_CTL_START, 1U);
    }

    break;
  }
}

STATIC
VOID
EarlyPlatformInit (
  VOID
  )
{
  Mdp5SwitchToBgra32 ();
  SerialPortInitialize ();

  DEBUG ((EFI_D_INFO, "\n\nEDK2 UEFI (ARM32) for Samsung Galaxy Tab A 8.0 S-Pen (SM-P350 / APQ8016)\n"));
  DEBUG ((
    EFI_D_INFO,
    "Firmware %s built %a %a (WinRT 8.1 Bring-up)\n",
    (CHAR16 *)PcdGetPtr (PcdFirmwareVersionString),
    __DATE__,
    __TIME__
  ));
  DEBUG ((
    EFI_D_INFO,
    "MDP5 pipe=%a oldFB=0x%08x -> newFB=0x%08x (%ux%u BGRX32)\n\n",
    mMdpPipeName,
    mMdpOldFbAddr,
    FixedPcdGet32 (PcdMipiFrameBufferAddress),
    mMdpLiveW,
    mMdpLiveH
  ));
}

VOID
Main (
  IN VOID  *StackBase,
  IN UINTN StackSize
  )
{
  EFI_HOB_HANDOFF_INFO_TABLE *HobList;
  EFI_STATUS                  Status;

  UINTN MemoryBase     = 0;
  UINTN MemorySize     = 0;
  UINTN UefiMemoryBase = 0;
  UINTN UefiMemorySize = 0;

  /* Enable VFP/NEON & branch prediction */
  ArmEnableVFP ();
  ArmEnableBranchPrediction ();

  /* Switch MDP5 continuous splash to BGRA32 & initialize framebuffer serial console */
  EarlyPlatformInit ();

  /* Declare UEFI pool region cleanly at 0x90000000 (clear of Samsung TZ/TIMA & splash) */
  MemoryBase     = FixedPcdGet32 (PcdSystemMemoryBase);
  MemorySize     = FixedPcdGet32 (PcdSystemMemorySize);
  UefiMemoryBase = MemoryBase + (UINTN)FixedPcdGet64 (PcdPreAllocatedMemorySize);
  UefiMemorySize = FixedPcdGet32 (PcdUefiMemPoolSize);
  StackBase      = (VOID *)(UefiMemoryBase + UefiMemorySize - StackSize);

  DEBUG ((
    EFI_D_INFO | EFI_D_LOAD,
    "RAM Base=0x%08x Size=0x%08x | UEFI Pool=0x%08x Size=0x%08x Stack=0x%08x\n",
    MemoryBase, MemorySize, UefiMemoryBase, UefiMemorySize, (UINTN)StackBase
  ));

  HobList = HobConstructor (
              (VOID *)UefiMemoryBase,
              UefiMemorySize,
              (VOID *)UefiMemoryBase,
              StackBase
            );
  PrePeiSetHobList (HobList);

  InvalidateDataCacheRange (
    (VOID *)(UINTN)PcdGet64 (PcdFdBaseAddress),
    PcdGet32 (PcdFdSize)
  );

  Status = MemoryPeim (UefiMemoryBase, UefiMemorySize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to configure ARMv7 MMU: %r\n", Status));
    CpuDeadLoop ();
  }

  DEBUG ((EFI_D_LOAD | EFI_D_INFO, "MMU configured (Samsung TIMA/TZ 0x85500000-0x867FFFFF excluded)\n"));

  Status = QGicPeim ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to configure GICv2: %r\n", Status));
    CpuDeadLoop ();
  }

  BuildStackHob ((UINTN)StackBase, StackSize);
  BuildCpuHob (ArmGetPhysicalAddressBits (), PcdGet8 (PcdPrePiCpuIoSize));
  SetBootMode (BOOT_WITH_FULL_CONFIGURATION);

  Status = PlatformPeim ();
  ASSERT_EFI_ERROR (Status);

  ProcessLibraryConstructorList ();

  Status = DecompressFirstFv ();
  ASSERT_EFI_ERROR (Status);

  Status = LoadDxeCoreFromFv (NULL, 0);
  ASSERT_EFI_ERROR (Status);

  CpuDeadLoop ();
}

VOID
CEntryPoint (
  IN VOID  *StackBase,
  IN UINTN StackSize
  )
{
  Main (StackBase, StackSize);
}