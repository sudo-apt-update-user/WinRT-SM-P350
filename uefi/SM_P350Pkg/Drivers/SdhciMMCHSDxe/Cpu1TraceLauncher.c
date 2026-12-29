/*
 * CPU1 Live SDCC1/GIC Framebuffer Tracer Launcher (runs on CPU0 at ExitBootServices)
 * Target: Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016)
 *
 * Only compiled/invoked when SM_P350_CPU1_SDCC_TRACE is defined.
 * Copies the freestanding ARM32 tracer payload to 0x80100000 (inside
 * EfiReservedMemoryType) and wakes CPU1 via PSCI CPU_ON, ARMv8 SIP SCM
 * QCOM_SCM_BOOT_SET_ADDR_MC + Cortex-A53 ACC (0x0B098000), or legacy atomic SCM.
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/ArmSmcLib.h>

#ifdef SM_P350_CPU1_SDCC_TRACE

#define font5x12 mCpu0FailFont5x12
#include <Resources/font5x12.h>
#undef font5x12
#include "Cpu1TracePayload.h"

#define CPU1_PAYLOAD_PHYS      0x80100000U
#define CPU1_SHM_PHYS          0x80110000U
#define CPU1_INDIR_PHYS        0x80110100U
#define CPU1_CTX_PHYS          0x80110180U
#define CPU1_REGION_SIZE       0x00028000U /* 0x80100000..0x80127FFF */
#define CPU1_ALIVE_MAGIC       0x43505531U /* "CPU1" */

/* APQ8016 / MSM8916 CPU1 ACC (verified from mainline Linux msm8916.dtsi) */
#define APQ8016_CPU1_ACC_BASE  0x0B098000U
#define CPU_PWR_CTL            0x04U
#define APC_PWR_GATE_CTL       0x14U

#define CPU_PWR_CTL_CLAMP          (1U << 0)
#define CPU_PWR_CTL_CORE_MEM_CLAMP (1U << 1)
#define CPU_PWR_CTL_CORE_MEM_HS    (1U << 3)
#define CPU_PWR_CTL_CORE_RST       (1U << 4)
#define CPU_PWR_CTL_COREPOR_RST    (1U << 5)
#define CPU_PWR_CTL_CORE_PWRD_UP   (1U << 7)
#define APC_PWR_GATE_CTL_GHDS_EN   (1U << 0)
#define APC_PWR_GATE_CTL_GHDS_CNT  (16U << 24)

/* PSCI & Qualcomm SCM IDs (verified from lk2nd cpu-boot.c / scm.c) */
#define PSCI_VERSION_SMC32          0x84000000U
#define PSCI_CPU_ON_SMC32           0x84000003U
#define QCOM_SCM_SET_ADDR_MC        0x02000111U
#define QCOM_SCM_SET_ADDR_MC_ATOMIC 0x82000111U
#define QCOM_SCM_SET_ADDR_LEGACY    0x00401222U /* SCM_ATOMIC(1, 1, 2) */
#define QCOM_SCM_BOOT_FLAG_COLD_ALL 0x00000029U
#define QCOM_SCM_BOOT_MC_COLDBOOT   0x00000002U /* AArch32 cold boot */

#define FB_BASE_PHYS                0x83000000U
#define FB_WIDTH_PX                 768U

STATIC VOID
Cpu1BootCortexA53 (
  IN UINT32  AccBase
  )
{
  UINT32 PwrCtl;

  PwrCtl = CPU_PWR_CTL_CLAMP | CPU_PWR_CTL_CORE_MEM_CLAMP |
           CPU_PWR_CTL_CORE_RST | CPU_PWR_CTL_COREPOR_RST;
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();

  MmioWrite32 (AccBase + APC_PWR_GATE_CTL,
               APC_PWR_GATE_CTL_GHDS_EN | APC_PWR_GATE_CTL_GHDS_CNT);
  MemoryFence ();
  MicroSecondDelay (2);

  PwrCtl &= ~CPU_PWR_CTL_CORE_MEM_CLAMP;
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();

  PwrCtl |= CPU_PWR_CTL_CORE_MEM_HS;
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();
  MicroSecondDelay (2);

  PwrCtl &= ~CPU_PWR_CTL_CLAMP;
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();
  MicroSecondDelay (2);

  PwrCtl &= ~(CPU_PWR_CTL_CORE_RST | CPU_PWR_CTL_COREPOR_RST);
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();

  PwrCtl |= CPU_PWR_CTL_CORE_PWRD_UP;
  MmioWrite32 (AccBase + CPU_PWR_CTL, PwrCtl);
  MemoryFence ();
}

STATIC BOOLEAN
Cpu1WaitAlive (
  IN UINT32  TimeoutUs
  )
{
  volatile UINT32 *Magic = (volatile UINT32 *)(UINTN)CPU1_SHM_PHYS;
  UINT32 Elapsed;

  for (Elapsed = 0; Elapsed < TimeoutUs; Elapsed += 100) {
    InvalidateDataCacheRange ((VOID *)(UINTN)CPU1_SHM_PHYS, 64);
    if (*Magic == CPU1_ALIVE_MAGIC) {
      return TRUE;
    }
    MicroSecondDelay (100);
  }
  return FALSE;
}

STATIC UINT32
CallSmcRetry (
  IN OUT ARM_SMC_ARGS  *Args
  )
{
  UINT32 Retry;
  ARM_SMC_ARGS Orig = *Args;

  for (Retry = 0; Retry < 200; Retry++) {
    *Args = Orig;
    ArmCallSmc (Args);
    if (Args->Arg0 != 1U) {
      break;
    }
  }
  return (UINT32)Args->Arg0;
}

STATIC VOID
Cpu0DrawFailBanner (
  IN UINT32  PsciVer,
  IN UINT32  PsciRc,
  IN UINT32  McRc,
  IN UINT32  OldRc
  )
{
  STATIC CONST CHAR8 Hx[16] = "0123456789ABCDEF";
  CHAR8 Msg[68];
  CHAR8 *p = Msg;
  CONST CHAR8 *Prefix = "CPU1 FAIL PV=";
  UINT32 Vals[4] = { PsciVer, PsciRc, McRc, OldRc };
  CONST CHAR8 *Labels[4] = { "", " PR=", " MC=", " OL=" };
  UINT32 v, col, fy, fx;
  INT32 n;
  volatile UINT32 *Fb = (volatile UINT32 *)(UINTN)FB_BASE_PHYS;

  while (*Prefix) *p++ = *Prefix++;
  for (v = 0; v < 4; v++) {
    CONST CHAR8 *l = Labels[v];
    while (*l) *p++ = *l++;
    for (n = 7; n >= 0; n--) {
      *p++ = Hx[(Vals[v] >> (n * 4)) & 0xFU];
    }
  }
  *p = '\0';

  for (col = 0; col < 64 && Msg[col] != '\0'; col++) {
    CHAR8 c = Msg[col];
    if (c < 32 || c > 126) c = ' ';
    CONST unsigned *g = &mCpu0FailFont5x12[(UINT32)(c - 32) * 2U];
    UINT32 x0 = col * 12U;
    for (fy = 0; fy < 11U; fy++) {
      UINT32 bits = (fy < 6U) ? (g[0] >> (fy * 5U)) : (g[1] >> ((fy - 6U) * 5U));
      volatile UINT32 *r0 = Fb + (fy * 2U) * FB_WIDTH_PX + x0;
      volatile UINT32 *r1 = r0 + FB_WIDTH_PX;
      for (fx = 0; fx < 5U; fx++) {
        UINT32 pix = (bits & (1U << fx)) ? 0x00FFFFFFU : 0x00880000U;
        r0[fx * 2U] = pix; r0[fx * 2U + 1U] = pix;
        r1[fx * 2U] = pix; r1[fx * 2U + 1U] = pix;
      }
      r0[10] = 0x00880000U; r0[11] = 0x00880000U;
      r1[10] = 0x00880000U; r1[11] = 0x00880000U;
    }
  }
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FB_BASE_PHYS, FB_WIDTH_PX * 24U * 4U);
  MicroSecondDelay (1500000);
}

#include <Protocol/BlockIo.h>
#include <Library/MemoryAllocationLib.h>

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

STATIC TRACER_GPT_INFO mGptCache;
STATIC TRACER_GPT_INFO mGptUser;

STATIC BOOLEAN
GptNameEqAscii (
  IN CONST UINT16  *Name16,
  IN CONST CHAR8   *Target
  )
{
  UINTN i = 0;
  while (Target[i] != '\0' && i < 36) {
    UINT16 c = Name16[i];
    if (c >= 'A' && c <= 'Z') c = (UINT16)(c + 32);
    if (c != (UINT16)(UINT8)Target[i]) return FALSE;
    i++;
  }
  return (Name16[i] == 0);
}

VOID
SmP350RecordGptForTracer (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo
  )
{
  UINT8  *Buf;
  UINT32  BlkSz;
  UINT32  NumEntries;
  UINT32  EntSz;
  UINT64  EntLba;
  UINT32  NeedBytes;
  UINT32  i;
  EFI_STATUS Status;

  if (BlockIo == NULL || BlockIo->Media == NULL || BlockIo->Media->BlockSize < 512) {
    return;
  }
  BlkSz = BlockIo->Media->BlockSize;
  Buf = AllocateZeroPool (BlkSz);
  if (Buf == NULL) {
    return;
  }
  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 1, BlkSz, Buf);
  if (EFI_ERROR (Status) || AsciiStrnCmp ((CONST CHAR8 *)Buf, "EFI PART", 8) != 0) {
    FreePool (Buf);
    return;
  }
  EntLba     = *(CONST UINT64 *)(Buf + 72);
  NumEntries = *(CONST UINT32 *)(Buf + 80);
  EntSz      = *(CONST UINT32 *)(Buf + 84);
  FreePool (Buf);

  if (EntSz < 128 || EntSz > 512 || NumEntries == 0) {
    return;
  }
  if (NumEntries > 128) {
    NumEntries = 128;
  }
  NeedBytes = ((NumEntries * EntSz + BlkSz - 1) / BlkSz) * BlkSz;
  Buf = AllocateZeroPool (NeedBytes);
  if (Buf == NULL) {
    return;
  }
  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, EntLba, NeedBytes, Buf);
  if (!EFI_ERROR (Status)) {
    for (i = 0; i < NumEntries; i++) {
      CONST UINT8 *e = Buf + i * EntSz;
      CONST UINT16 *nm = (CONST UINT16 *)(e + 56);
      TRACER_GPT_INFO *dst = NULL;
      if (GptNameEqAscii (nm, "cache")) {
        dst = &mGptCache;
      } else if (GptNameEqAscii (nm, "userdata")) {
        dst = &mGptUser;
      }
      if (dst != NULL) {
        dst->Valid    = 1U;
        dst->PartNum  = i + 1U;
        dst->FirstLba = (UINT32)(*(CONST UINT64 *)(e + 32));
        dst->LastLba  = (UINT32)(*(CONST UINT64 *)(e + 40));
        dst->TypeD0   = *(CONST UINT32 *)(e + 0);
        dst->TypeD1   = *(CONST UINT32 *)(e + 4);
        dst->TypeD2   = *(CONST UINT32 *)(e + 8);
        dst->TypeD3   = *(CONST UINT32 *)(e + 12);
      }
    }
  }
  FreePool (Buf);
}

VOID
SmP350LaunchCpu1SdccTracer (
  VOID
  )
{
  ARM_SMC_ARGS Args;
  volatile UINT32 *Shm = (volatile UINT32 *)(UINTN)CPU1_SHM_PHYS;
  volatile UINT32 *Indir = (volatile UINT32 *)(UINTN)CPU1_INDIR_PHYS;
  UINT32 PsciVer = 0xFFFFFFFFU;
  UINT32 PsciRc  = 0xFFFFFFFFU;
  UINT32 McRc    = 0xFFFFFFFFU;
  UINT32 OldRc   = 0xFFFFFFFFU;
  UINT32 i;

  /* Pick up updated GPT Type GUIDs & GFIX diagnostics if GptTypeFix ran after MMCHS init */
  UINT32 GfixDiag[8];
  ZeroMem (GfixDiag, sizeof (GfixDiag));
  InvalidateDataCacheRange ((VOID *)(UINTN)0x80110200U, 192);
  if (*(volatile UINT32 *)(UINTN)0x80110200U == 0x47505446U) {
    CopyMem (&mGptCache, (CONST VOID *)(UINTN)0x80110204U, sizeof (mGptCache));
    CopyMem (&mGptUser,  (CONST VOID *)(UINTN)(0x80110204U + sizeof (mGptCache)), sizeof (mGptUser));
  }
  if (*(volatile UINT32 *)(UINTN)0x80110260U == 0x47464958U) {
    CopyMem (GfixDiag, (CONST VOID *)(UINTN)0x80110260U, sizeof (GfixDiag));
  }

  /* 1. Stage standalone CPU1 payload at 0x80100000 & clear handshake/stack */
  ZeroMem ((VOID *)(UINTN)CPU1_PAYLOAD_PHYS, CPU1_REGION_SIZE);
  CopyMem ((VOID *)(UINTN)CPU1_PAYLOAD_PHYS, mCpu1TracePayload, sizeof (mCpu1TracePayload));
  CopyMem ((VOID *)(UINTN)(CPU1_SHM_PHYS + 0x40U), &mGptCache, sizeof (mGptCache));
  CopyMem ((VOID *)(UINTN)(CPU1_SHM_PHYS + 0x60U), &mGptUser, sizeof (mGptUser));
  CopyMem ((VOID *)(UINTN)(CPU1_SHM_PHYS + 0x80U), GfixDiag, sizeof (GfixDiag));
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)CPU1_PAYLOAD_PHYS, CPU1_REGION_SIZE);
  MemoryFence ();

  /* 2. Method 1: PSCI CPU_ON (SMC32) */
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = PSCI_VERSION_SMC32;
  ArmCallSmc (&Args);
  PsciVer = (UINT32)Args.Arg0;

  if (PsciVer != 0xFFFFFFFFU && (INT32)PsciVer > 0) {
    Shm[1] = 1U;
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)CPU1_SHM_PHYS, 64);
    ZeroMem (&Args, sizeof (Args));
    Args.Arg0 = PSCI_CPU_ON_SMC32;
    Args.Arg1 = 1U; /* MPIDR 0x1 = CPU1 */
    Args.Arg2 = CPU1_PAYLOAD_PHYS;
    Args.Arg3 = CPU1_SHM_PHYS;
    ArmCallSmc (&Args);
    PsciRc = (UINT32)Args.Arg0;
    if (PsciRc == 0U && Cpu1WaitAlive (30000)) {
      return;
    }
  }

  /* 3. Method 2: ARMv8 SIP SCM QCOM_SCM_BOOT_SET_ADDR_MC + Cortex-A53 ACC */
  for (i = 0; i < 10; i++) {
    Indir[i] = 0;
  }
  Indir[0] = 0xFFFFFFFFU;
  Indir[1] = 0xFFFFFFFFU;
  Indir[2] = QCOM_SCM_BOOT_MC_COLDBOOT; /* AArch32 cold boot */
  Shm[1] = 2U;
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)CPU1_SHM_PHYS, 512);
  MemoryFence ();

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = QCOM_SCM_SET_ADDR_MC;
  Args.Arg1 = 6U; /* 6 value args */
  Args.Arg2 = CPU1_PAYLOAD_PHYS;
  Args.Arg3 = 0xFFFFFFFFU;
  Args.Arg4 = 0xFFFFFFFFU;
  Args.Arg5 = CPU1_INDIR_PHYS;
  Args.Arg6 = 0U;
  McRc = CallSmcRetry (&Args);
  if (McRc != 0U) {
    ZeroMem (&Args, sizeof (Args));
    Args.Arg0 = QCOM_SCM_SET_ADDR_MC_ATOMIC;
    Args.Arg1 = 6U;
    Args.Arg2 = CPU1_PAYLOAD_PHYS;
    Args.Arg3 = 0xFFFFFFFFU;
    Args.Arg4 = 0xFFFFFFFFU;
    Args.Arg5 = CPU1_INDIR_PHYS;
    Args.Arg6 = 0U;
    McRc = CallSmcRetry (&Args);
  }
  if (McRc == 0U) {
    Cpu1BootCortexA53 (APQ8016_CPU1_ACC_BASE);
    if (Cpu1WaitAlive (30000)) {
      return;
    }
  }

  /* 4. Method 3: Legacy 32-bit atomic SCM QCOM_SCM_BOOT_SET_ADDR + Cortex-A53 ACC */
  Shm[1] = 3U;
  *(volatile UINT32 *)(UINTN)CPU1_CTX_PHYS = 0;
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)CPU1_SHM_PHYS, 512);
  MemoryFence ();

  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = QCOM_SCM_SET_ADDR_LEGACY;
  Args.Arg1 = CPU1_CTX_PHYS;
  Args.Arg2 = QCOM_SCM_BOOT_FLAG_COLD_ALL;
  Args.Arg3 = CPU1_PAYLOAD_PHYS;
  ArmCallSmc (&Args);
  OldRc = (UINT32)Args.Arg0;
  if (OldRc == 0U) {
    Cpu1BootCortexA53 (APQ8016_CPU1_ACC_BASE);
    if (Cpu1WaitAlive (30000)) {
      return;
    }
  }

  Cpu0DrawFailBanner (PsciVer, PsciRc, McRc, OldRc);
}

#endif /* SM_P350_CPU1_SDCC_TRACE */
