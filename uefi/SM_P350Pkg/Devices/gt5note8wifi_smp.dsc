# Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / gt5note8wifi)
# 4-core SMP ACPI MADT profile with Microsoft ARM Multi-Processor Parking Protocol mailboxes.

[Defines]
  PLATFORM_NAME                  = SM_P350Pkg
  PLATFORM_GUID                  = 9f3c7e2a-4d1b-4b88-a52e-8916a3500002
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)-SMP
  SUPPORTED_ARCHITECTURES        = ARM
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = SM_P350Pkg/SM_P350Pkg.fdf
  DEFINE SMP_PARKING             = 1

!include SM_P350Pkg/SM_P350Pkg.dsc

[PcdsFixedAtBuild.common]
  # System Memory: 2 GB LPDDR3 (0x80000000 - 0xFFFFFFFF)
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x80000000

  # UEFI Pool at 0x90000000 (64 MB), clear of cont_splash & Samsung TIMA/TZ
  gSM_P350PkgTokenSpaceGuid.PcdPreAllocatedMemorySize|0x10000000
  gSM_P350PkgTokenSpaceGuid.PcdUefiMemPoolSize|0x04000000
  gEmbeddedTokenSpaceGuid.PcdPrePiStackBase|0x93FC0000
  gEmbeddedTokenSpaceGuid.PcdPrePiStackSize|0x00040000

  # Display Framebuffer: 768x1024 BGRX32 in Samsung cont_splash_mem (0x83000000)
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferAddress|0x83000000
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferWidth|768
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferHeight|1024
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferVisibleWidth|768
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferVisibleHeight|1024
  gSM_P350PkgTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32

  gArmPlatformTokenSpaceGuid.PcdCoreCount|4
  gEfiMdeModulePkgTokenSpaceGuid.PcdFirmwareVersionString|L"SM-P350-WinRT-SMP"
