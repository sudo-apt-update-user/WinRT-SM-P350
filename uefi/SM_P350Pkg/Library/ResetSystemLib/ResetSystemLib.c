/*
 * Qualcomm APQ8016 / SM-P350 ResetSystemLib (Runtime-safe).
 * Writes Qualcomm restart reason in Shared IMEM (0x0860065C) and drops
 * MPM2_MPM_PS_HOLD (0x004AB000) to perform cold/warm reset or power off.
 */

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiRuntimeLib.h>

#define APQ8016_MPM2_PS_HOLD       0x004AB000U
#define APQ8016_RESTART_REASON     0x0860065CU
#define APQ8016_REASON_NORMAL      0x77665501U
#define APQ8016_REASON_SHUTDOWN    0x00000000U

VOID
EFIAPI
ResetCold (
  VOID
  )
{
  if (!EfiGoneVirtual ()) {
    MmioWrite32 (APQ8016_RESTART_REASON, APQ8016_REASON_NORMAL);
    MmioWrite32 (APQ8016_MPM2_PS_HOLD, 0);
  }
  MicroSecondDelay (1000000);
  CpuDeadLoop ();
}

VOID
EFIAPI
ResetWarm (
  VOID
  )
{
  ResetCold ();
}

VOID
EFIAPI
ResetShutdown (
  VOID
  )
{
  if (!EfiGoneVirtual ()) {
    MmioWrite32 (APQ8016_RESTART_REASON, APQ8016_REASON_SHUTDOWN);
    MmioWrite32 (APQ8016_MPM2_PS_HOLD, 0);
  }
  MicroSecondDelay (1000000);
  CpuDeadLoop ();
}

VOID
EFIAPI
ResetPlatformSpecific (
  IN UINTN DataSize,
  IN VOID  *ResetData
  )
{
  ResetCold ();
}

EFI_STATUS
EFIAPI
LibResetSystem (
  IN EFI_RESET_TYPE ResetType,
  IN EFI_STATUS     ResetStatus,
  IN UINTN          DataSize,
  IN CHAR16         *ResetData OPTIONAL
  )
{
  switch (ResetType) {
    case EfiResetWarm:
      ResetWarm ();
      break;
    case EfiResetCold:
      ResetCold ();
      break;
    case EfiResetShutdown:
      ResetShutdown ();
      break;
    case EfiResetPlatformSpecific:
      ResetPlatformSpecific (DataSize, ResetData);
      break;
    default:
      return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibInitializeResetSystem (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  return EFI_SUCCESS;
}