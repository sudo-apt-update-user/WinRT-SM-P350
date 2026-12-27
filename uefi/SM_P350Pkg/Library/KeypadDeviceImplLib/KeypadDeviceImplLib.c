/* Physical Button Driver for Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016)
 *
 * Verified from mainline msm8916-samsung-gt5-common.dtsi & lk2nd apq8016-samsung.dts:
 *   - Volume Up   -> TLMM GPIO 107 (active-low) -> SCAN_UP
 *   - Home Button -> TLMM GPIO 109 (active-low) -> CHAR_CARRIAGE_RETURN (Enter)
 *   - Volume Down -> PM8916 PON RESIN           -> SCAN_DOWN
 */

#include <PiDxe.h>

#include <Library/LKEnvLib.h>
#include <Library/QcomPm8x41Lib.h>
#include <Library/QcomGpioTlmmLib.h>
#include <Library/KeypadDeviceImplLib.h>
#include <Library/KeypadDeviceHelperLib.h>
#include <Protocol/KeypadDevice.h>
#include <Platform/iomap.h>

typedef enum {
  KEY_DEVICE_TYPE_UNKNOWN,
  KEY_DEVICE_TYPE_TLMM,
  KEY_DEVICE_TYPE_PM8X41,
  KEY_DEVICE_TYPE_PM8X41_PON,
} KEY_DEVICE_TYPE;

typedef struct {
  KEY_CONTEXT     EfiKeyContext;
  BOOLEAN         IsValid;
  KEY_DEVICE_TYPE DeviceType;
  UINT8           Gpio;
  BOOLEAN         ActiveLow;
  UINT32          PonType;
} KEY_CONTEXT_PRIVATE;

STATIC KEY_CONTEXT_PRIVATE KeyContextHome;
STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeUp;
STATIC KEY_CONTEXT_PRIVATE KeyContextVolumeDown;

STATIC KEY_CONTEXT_PRIVATE *KeyList[] = {
  &KeyContextHome,
  &KeyContextVolumeUp,
  &KeyContextVolumeDown,
};

STATIC
VOID
KeypadInitializeKeyContextPrivate (
  KEY_CONTEXT_PRIVATE *Context
  )
{
  Context->IsValid    = FALSE;
  Context->Gpio       = 0;
  Context->DeviceType = KEY_DEVICE_TYPE_UNKNOWN;
  Context->ActiveLow  = FALSE;
  Context->PonType    = 0;
}

RETURN_STATUS
EFIAPI
KeypadDeviceImplConstructor (
  VOID
  )
{
  UINTN Index;

  for (Index = 0; Index < ARRAY_SIZE (KeyList); Index++) {
    KeypadInitializeKeyContextPrivate (KeyList[Index]);
  }

  /* SM-P350 Volume Up: TLMM GPIO 107, Active Low */
  KeyContextVolumeUp.DeviceType = KEY_DEVICE_TYPE_TLMM;
  KeyContextVolumeUp.Gpio       = 107;
  KeyContextVolumeUp.ActiveLow  = TRUE;
  KeyContextVolumeUp.IsValid    = TRUE;

  /* SM-P350 Home Button: TLMM GPIO 109, Active Low (mapped to Enter for UEFI menus) */
  KeyContextHome.DeviceType = KEY_DEVICE_TYPE_TLMM;
  KeyContextHome.Gpio       = 109;
  KeyContextHome.ActiveLow  = TRUE;
  KeyContextHome.IsValid    = TRUE;

  /* SM-P350 Volume Down: PM8916 PON RESIN */
  KeyContextVolumeDown.DeviceType = KEY_DEVICE_TYPE_PM8X41_PON;
  KeyContextVolumeDown.PonType    = 1;
  KeyContextVolumeDown.ActiveLow  = FALSE;
  KeyContextVolumeDown.IsValid    = TRUE;

  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceImplReset (
  KEYPAD_DEVICE_PROTOCOL *This
  )
{
  LibKeyInitializeKeyContext (&KeyContextHome.EfiKeyContext);
  KeyContextHome.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  LibKeyInitializeKeyContext (&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;

  LibKeyInitializeKeyContext (&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;

  return EFI_SUCCESS;
}

EFI_STATUS
KeypadDeviceImplGetKeys (
  KEYPAD_DEVICE_PROTOCOL *This,
  KEYPAD_RETURN_API      *KeypadReturnApi,
  UINT64                 Delta
  )
{
  UINT8   GpioStatus;
  BOOLEAN IsPressed;
  INTN    RC;
  UINTN   Index;

  for (Index = 0; Index < ARRAY_SIZE (KeyList); Index++) {
    KEY_CONTEXT_PRIVATE *Context = KeyList[Index];

    if (!Context->IsValid) {
      continue;
    }

    if (Context->DeviceType == KEY_DEVICE_TYPE_TLMM) {
      if (gGpioTlmm == NULL) {
        continue;
      }
      GpioStatus = gGpioTlmm->Get (Context->Gpio);
      RC = 0;
    } else if (Context->DeviceType == KEY_DEVICE_TYPE_PM8X41_PON) {
      if (gPm8x41 == NULL) {
        continue;
      }
      if (Context->PonType == 1) {
        GpioStatus = gPm8x41->pm8x41_resin_status ();
      } else if (Context->PonType == 0) {
        GpioStatus = gPm8x41->pm8x41_get_pwrkey_is_pressed ();
      } else {
        continue;
      }
      RC = 0;
    } else {
      continue;
    }

    if (RC != 0) {
      continue;
    }

    IsPressed = (GpioStatus ? 1 : 0) ^ (Context->ActiveLow ? 1 : 0);
    LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
