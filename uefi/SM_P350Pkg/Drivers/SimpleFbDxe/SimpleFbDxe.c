/* SimpleFbDxe for Samsung SM-P350 (APQ8016 / MDP5)
 * Exposes UEFI Graphics Output Protocol (GOP) with 32-bit BGRA/BGRX
 * (PixelBlueGreenRedReserved8BitPerColor) required by Windows 8.1 RT.
 */

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/GraphicsOutput.h>

#define APQ8016_MDSS_GDSCR             0x0184D078U  /* MDP_GDSCR = REG_MM(0x4D078) */
#define APQ8016_MDSS_GDSC_POWER_ON     (1U << 31)
#define APQ8016_MDP_BASE               0x01A00000U
#define APQ8016_MDP_VP_0_VIG_0_BASE    (APQ8016_MDP_BASE + 0x5000U)
#define APQ8016_MDP_VP_0_RGB_0_BASE    (APQ8016_MDP_BASE + 0x15000U)
#define APQ8016_MDP_VP_0_DMA_0_BASE    (APQ8016_MDP_BASE + 0x25000U)
#define APQ8016_PIPE_SSPP_SRC_IMG_SIZE 0x0004U
#define APQ8016_PIPE_SSPP_SRC0_ADDR    0x0014U

typedef struct {
  VENDOR_DEVICE_PATH       DisplayDevicePath;
  EFI_DEVICE_PATH_PROTOCOL EndDevicePath;
} DISPLAY_DEVICE_PATH;

STATIC DISPLAY_DEVICE_PATH mDisplayDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8),
      }
    },
    EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      sizeof (EFI_DEVICE_PATH_PROTOCOL),
      0
    }
  }
};

STATIC FRAME_BUFFER_CONFIGURE *mFrameBufferBltLibConfigure     = NULL;
STATIC UINTN                   mFrameBufferBltLibConfigureSize = 0;

STATIC
EFI_STATUS
EFIAPI
DisplayQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL         *This,
  IN  UINT32                               ModeNumber,
  OUT UINTN                                *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info
  )
{
  EFI_STATUS Status;

  if (ModeNumber != 0 || SizeOfInfo == NULL || Info == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = gBS->AllocatePool (
                  EfiBootServicesData,
                  sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
                  (VOID **)Info
                );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *SizeOfInfo = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  CopyMem (*Info, This->Mode->Info, sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplaySetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
  IN UINT32                       ModeNumber
  )
{
  if (ModeNumber != 0) {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplayBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL      *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL     *BltBuffer OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation,
  IN UINTN                             SourceX,
  IN UINTN                             SourceY,
  IN UINTN                             DestinationX,
  IN UINTN                             DestinationY,
  IN UINTN                             Width,
  IN UINTN                             Height,
  IN UINTN                             Delta OPTIONAL
  )
{
  RETURN_STATUS Status;
  EFI_TPL       Tpl;

  Tpl = gBS->RaiseTPL (TPL_NOTIFY);
  Status = FrameBufferBlt (
             mFrameBufferBltLibConfigure,
             BltBuffer,
             BltOperation,
             SourceX, SourceY,
             DestinationX, DestinationY,
             Width, Height,
             Delta
           );
  gBS->RestoreTPL (Tpl);

  WriteBackInvalidateDataCacheRange (
    (VOID *)(UINTN)This->Mode->FrameBufferBase,
    This->Mode->FrameBufferSize
  );

  return RETURN_ERROR (Status) ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL mDisplay = {
  DisplayQueryMode,
  DisplaySetMode,
  DisplayBlt,
  NULL
};

STATIC
VOID
ProbeMdp5Dimensions (
  IN OUT UINT32 *Width,
  IN OUT UINT32 *Height
  )
{
  CONST UINT32 Pipes[] = {
    APQ8016_MDP_VP_0_RGB_0_BASE,
    APQ8016_MDP_VP_0_VIG_0_BASE,
    APQ8016_MDP_VP_0_DMA_0_BASE,
  };
  UINTN Idx;

  if ((MmioRead32 (APQ8016_MDSS_GDSCR) & APQ8016_MDSS_GDSC_POWER_ON) == 0) {
    return;
  }

  for (Idx = 0; Idx < ARRAY_SIZE (Pipes); Idx++) {
    if (MmioRead32 (Pipes[Idx] + APQ8016_PIPE_SSPP_SRC0_ADDR) != 0) {
      UINT32 Img = MmioRead32 (Pipes[Idx] + APQ8016_PIPE_SSPP_SRC_IMG_SIZE);
      UINT32 W   = Img & 0xFFFFU;
      UINT32 H   = (Img >> 16) & 0xFFFFU;
      if (W >= 320 && W <= 2048 && H >= 320 && H <= 2048) {
        *Width  = W;
        *Height = H;
      }
      break;
    }
  }
}

EFI_STATUS
EFIAPI
SimpleFbDxeInitialize (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_STATUS Status;
  EFI_HANDLE DisplayHandle = NULL;

  UINT32 FbBase   = FixedPcdGet32 (PcdMipiFrameBufferAddress);
  UINT32 FbWidth  = FixedPcdGet32 (PcdMipiFrameBufferWidth);
  UINT32 FbHeight = FixedPcdGet32 (PcdMipiFrameBufferHeight);
  UINT32 FbSize;

  ProbeMdp5Dimensions (&FbWidth, &FbHeight);

  if (FbBase == 0 || FbWidth == 0 || FbHeight == 0) {
    DEBUG ((EFI_D_ERROR, "SimpleFbDxe: invalid framebuffer parameters\n"));
    return EFI_DEVICE_ERROR;
  }

  FbSize = FbWidth * FbHeight * 4U;

  mDisplay.Mode = AllocateZeroPool (sizeof (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE));
  if (mDisplay.Mode == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  mDisplay.Mode->Info = AllocateZeroPool (sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  if (mDisplay.Mode->Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  mDisplay.Mode->MaxMode                    = 1;
  mDisplay.Mode->Mode                       = 0;
  mDisplay.Mode->SizeOfInfo                 = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  mDisplay.Mode->FrameBufferBase            = FbBase;
  mDisplay.Mode->FrameBufferSize            = FbSize;
  mDisplay.Mode->Info->Version              = 0;
  mDisplay.Mode->Info->HorizontalResolution = FbWidth;
  mDisplay.Mode->Info->VerticalResolution   = FbHeight;
  mDisplay.Mode->Info->PixelsPerScanLine    = FbWidth;
  mDisplay.Mode->Info->PixelFormat          = PixelBlueGreenRedReserved8BitPerColor;

  Status = FrameBufferBltConfigure (
             (VOID *)(UINTN)mDisplay.Mode->FrameBufferBase,
             mDisplay.Mode->Info,
             mFrameBufferBltLibConfigure,
             &mFrameBufferBltLibConfigureSize
           );
  if (Status == RETURN_BUFFER_TOO_SMALL) {
    mFrameBufferBltLibConfigure = AllocatePool (mFrameBufferBltLibConfigureSize);
    if (mFrameBufferBltLibConfigure == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    Status = FrameBufferBltConfigure (
               (VOID *)(UINTN)mDisplay.Mode->FrameBufferBase,
               mDisplay.Mode->Info,
               mFrameBufferBltLibConfigure,
               &mFrameBufferBltLibConfigureSize
             );
  }
  ASSERT_EFI_ERROR (Status);

  ZeroMem ((VOID *)(UINTN)FbBase, FbSize);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FbBase, FbSize);

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &DisplayHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mDisplayDevicePath,
                  &gEfiGraphicsOutputProtocolGuid,
                  &mDisplay,
                  NULL
                );
  ASSERT_EFI_ERROR (Status);

  DEBUG ((
    EFI_D_INFO,
    "SimpleFbDxe: GOP ready %ux%u BGRX32 @ 0x%08x (%u bytes)\n",
    FbWidth, FbHeight, FbBase, FbSize
  ));

  return Status;
}