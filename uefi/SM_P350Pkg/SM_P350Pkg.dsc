#
#  Copyright (c) 2018, Linaro Limited. All rights reserved.
#
#  This program and the accompanying materials
#  are licensed and made available under the terms and conditions of the BSD License
#  which accompanies this distribution.  The full text of the license may be found at
#  http://opensource.org/licenses/bsd-license.php
#
#  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
#  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.
#

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = SM_P350Pkg
  PLATFORM_GUID                  = 28f1a3bf-193a-47e3-a7b9-5a435eaab2ee
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
!ifndef SMP_PARKING
  DEFINE SMP_PARKING             = 0
!endif
!ifndef DIAG_SDC
  DEFINE DIAG_SDC                = 0
!endif
!ifndef DIAG_NTFSLOG
  DEFINE DIAG_NTFSLOG            = 0
!endif
!ifndef SDC_PIO_SAFE
  DEFINE SDC_PIO_SAFE            = 0
!endif
!ifndef SDC_NO_8BIT
  DEFINE SDC_NO_8BIT             = 0
!endif
!ifndef DIAG_NOSDC
  DEFINE DIAG_NOSDC              = 0
!endif
!ifndef SDC_HID_QCOM
  DEFINE SDC_HID_QCOM            = 0
!endif
!ifndef SDC_CAPS_18V
  DEFINE SDC_CAPS_18V            = 0
!endif
!ifndef SDC_NO_EMMC
  DEFINE SDC_NO_EMMC             = 0
!endif
!ifndef SDC_IRQ_156
  DEFINE SDC_IRQ_156             = 0
!endif
!ifndef FADT_NO_S0_IDLE
  DEFINE FADT_NO_S0_IDLE         = 0
!endif
!ifndef GTDT_REV1
  DEFINE GTDT_REV1               = 0
!endif
!ifndef MADT_J250F
  DEFINE MADT_J250F              = 0
!endif
!ifndef SDC_J250F_HANDOFF
  DEFINE SDC_J250F_HANDOFF       = 0
!endif
!ifndef CPU1_SDCC_TRACE
  DEFINE CPU1_SDCC_TRACE         = 0
!endif
!ifndef FIX_GPT_GUID
  DEFINE FIX_GPT_GUID            = 0
!endif
!if $(SMP_PARKING) == 1
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)-SMP
!else
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)-UP
!endif
  SUPPORTED_ARCHITECTURES        = ARM
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = SM_P350Pkg/SM_P350Pkg.fdf
  DEFINE USE_SCREEN_FOR_SERIAL_OUTPUT = 1

!include SM_P350Pkg/CommonDsc.dsc.inc

!if $(DIAG_SDC) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_DIAG_SDC=1
!endif
!if $(DIAG_NTFSLOG) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_DIAG_NTFSLOG=1
!endif
!if $(SDC_PIO_SAFE) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_SDC_PIO_SAFE=1
!endif
!if $(SDC_NO_8BIT) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_SDC_NO_8BIT=1
!endif
!if $(SDC_CAPS_18V) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_SDC_CAPS_18V=1
!endif
!if $(SDC_J250F_HANDOFF) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_SDC_J250F_HANDOFF=1
!endif
!if $(CPU1_SDCC_TRACE) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_CPU1_SDCC_TRACE=1
!endif
!if $(FIX_GPT_GUID) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_FIX_GPT_GUID=1
!endif
!if $(FADT_NO_S0_IDLE) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_FADT_NO_S0_IDLE=1
  GCC:*_*_*_ASLCC_FLAGS = -DSM_P350_FADT_NO_S0_IDLE=1
!endif
!if $(MADT_J250F) == 1
[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DSM_P350_MADT_J250F=1
  GCC:*_*_*_ASLCC_FLAGS = -DSM_P350_MADT_J250F=1
!endif
!if $(DIAG_NOSDC) == 1
[BuildOptions]
  GCC:*_*_*_ASLPP_FLAGS = -DSM_P350_DIAG_NOSDC=1
!endif
!if $(SDC_HID_QCOM) == 1
[BuildOptions]
  GCC:*_*_*_ASLPP_FLAGS = -DSM_P350_SDC_HID_QCOM=1
!endif
!if $(SDC_NO_EMMC) == 1
[BuildOptions]
  GCC:*_*_*_ASLPP_FLAGS = -DSM_P350_SDC_NO_EMMC=1
!endif
!if $(SDC_IRQ_156) == 1
[BuildOptions]
  GCC:*_*_*_ASLPP_FLAGS = -DSM_P350_SDC_IRQ_156=1
!endif


[LibraryClasses]
  RegisterFilterLib|MdePkg/Library/RegisterFilterLibNull/RegisterFilterLibNull.inf
  VariablePolicyHelperLib|MdeModulePkg/Library/VariablePolicyHelperLib/VariablePolicyHelperLib.inf
  VariableFlashInfoLib|MdeModulePkg/Library/BaseVariableFlashInfoLib/BaseVariableFlashInfoLib.inf

[LibraryClasses.common.DXE_RUNTIME_DRIVER]
  VariablePolicyLib|MdeModulePkg/Library/VariablePolicyLib/VariablePolicyLibRuntimeDxe.inf
  QcomDxeTimerLib|SM_P350Pkg/Library/QTimerLib/QcomQTimerDxeTimerLib.inf
  GpioTlmmLib|SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmLib.inf
  SpmiLib|SM_P350Pkg/Drivers/SpmiDxe/SpmiLib.inf
  Pm8x41Lib|SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41Lib.inf
  ClockLib|SM_P350Pkg/Drivers/ClockDxe/ClockImplLib.inf

[LibraryClasses.common]
  OrderedCollectionLib|MdePkg/Library/BaseOrderedCollectionRedBlackTreeLib/BaseOrderedCollectionRedBlackTreeLib.inf
  ArmLib|ArmPkg/Library/ArmLib/ArmBaseLib.inf
  ArmPlatformLib|SM_P350Pkg/Library/SM_P350PkgLib/SM_P350PkgLib.inf
  CompilerIntrinsicsLib|ArmPkg/Library/CompilerIntrinsicsLib/CompilerIntrinsicsLib.inf

  CapsuleLib|MdeModulePkg/Library/DxeCapsuleLibNull/DxeCapsuleLibNull.inf
  UefiBootManagerLib|MdeModulePkg/Library/UefiBootManagerLib/UefiBootManagerLib.inf
  PlatformBootManagerLib|ArmPkg/Library/PlatformBootManagerLib/PlatformBootManagerLib.inf
  CustomizedDisplayLib|MdeModulePkg/Library/CustomizedDisplayLib/CustomizedDisplayLib.inf

  # SoC Drivers
  QTimerLib|SM_P350Pkg/Library/QTimerLib/QTimerLib.inf
  InterruptsLib|SM_P350Pkg/Library/InterruptsLib/InterruptsLib.inf
  MallocLib|SM_P350Pkg/Library/MallocLib/MallocLib.inf
  KeypadDeviceHelperLib|SM_P350Pkg/Library/KeypadDeviceHelperLib/KeypadDeviceHelperLib.inf
  KeypadDeviceImplLib|SM_P350Pkg/Library/KeypadDeviceImplLib/KeypadDeviceImplLib.inf
  DloadUtilLib|SM_P350Pkg/Library/DloadUtilLib/DloadUtilLib.inf
  QcomPlatformClockInitLib|SM_P350Pkg/Library/QcomPlatformClockInitLib/QcomPlatformClockInitLib.inf
  QcomPlatformMmcLib|SM_P350Pkg/Library/PlatformMmcLib/QcomPlatformMmcLib.inf
  QcomPlatformMmcClockOverrideLib|SM_P350Pkg/Library/QcomPlatformMmcClockOverrideLib/QcomPlatformMmcClockOverrideLib.inf
  QcomTargetMmcSdhciLib|SM_P350Pkg/Library/TargetMmcSdhciLib/QcomTargetMmcSdhciLib.inf
  LcmLib|SM_P350Pkg/Library/LcmLib/LcmLib.inf
  MicroLibC|SM_P350Pkg/Library/MicroLibC/MicroLibC.inf
  StrLib|SM_P350Pkg/Library/StrLib/StrLib.inf

  # UiApp dependencies
  ReportStatusCodeLib|MdeModulePkg/Library/DxeReportStatusCodeLib/DxeReportStatusCodeLib.inf
  FileExplorerLib|MdeModulePkg/Library/FileExplorerLib/FileExplorerLib.inf
  DxeServicesLib|MdePkg/Library/DxeServicesLib/DxeServicesLib.inf
  BootLogoLib|MdeModulePkg/Library/BootLogoLib/BootLogoLib.inf

  SerialPortLib|SM_P350Pkg/Library/InMemorySerialPortLib/InMemorySerialPortLib.inf
  RealTimeClockLib|EmbeddedPkg/Library/VirtualRealTimeClockLib/VirtualRealTimeClockLib.inf
  TimeBaseLib|EmbeddedPkg/Library/TimeBaseLib/TimeBaseLib.inf

  # USB Requirements
  UefiUsbLib|MdePkg/Library/UefiUsbLib/UefiUsbLib.inf

  # Network Libraries
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf
  NetLib|NetworkPkg/Library/DxeNetLib/DxeNetLib.inf
  DpcLib|NetworkPkg/Library/DxeDpcLib/DxeDpcLib.inf
  IpIoLib|NetworkPkg/Library/DxeIpIoLib/DxeIpIoLib.inf
  UdpIoLib|NetworkPkg/Library/DxeUdpIoLib/DxeUdpIoLib.inf

  # VariableRuntimeDxe Requirements
  SynchronizationLib|MdePkg/Library/BaseSynchronizationLib/BaseSynchronizationLib.inf
  AuthVariableLib|MdeModulePkg/Library/AuthVariableLibNull/AuthVariableLibNull.inf
  TpmMeasurementLib|MdeModulePkg/Library/TpmMeasurementLibNull/TpmMeasurementLibNull.inf
  VarCheckLib|MdeModulePkg/Library/VarCheckLib/VarCheckLib.inf

  # SimpleFbDxe
  FrameBufferBltLib|SM_P350Pkg/Library/FrameBufferBltLib/FrameBufferBltLib.inf

    # Platform Drivers
!if $(USE_SCREEN_FOR_SERIAL_OUTPUT) == 1
  SerialPortLib|SM_P350Pkg/Library/FrameBufferSerialPortLib/FrameBufferSerialPortLib.inf
!else
  SerialPortLib|MdePkg/Library/BaseSerialPortLibNull/BaseSerialPortLibNull.inf
!endif

  PlatformBootManagerLib|SM_P350Pkg/Library/PlatformBootManagerLib/PlatformBootManagerLib.inf
  MemoryInitPeiLib|SM_P350Pkg/Library/MemoryInitPeiLib/PeiMemoryAllocationLib.inf
  PlatformPeiLib|SM_P350Pkg/Library/PlatformPeiLib/PlatformPeiLib.inf

  # SoC Drivers
  QcomPlatformClockInitLib|SM_P350Pkg/Library/QcomPlatformClockInitLib/QcomPlatformClockInitLib.inf

[LibraryClasses.common.SEC]
  PrePiLib|EmbeddedPkg/Library/PrePiLib/PrePiLib.inf
  ExtractGuidedSectionLib|EmbeddedPkg/Library/PrePiExtractGuidedSectionLib/PrePiExtractGuidedSectionLib.inf
  HobLib|EmbeddedPkg/Library/PrePiHobLib/PrePiHobLib.inf
  MemoryAllocationLib|EmbeddedPkg/Library/PrePiMemoryAllocationLib/PrePiMemoryAllocationLib.inf
  PrePiHobListPointerLib|ArmPlatformPkg/Library/PrePiHobListPointerLib/PrePiHobListPointerLib.inf

  # SoC Drivers
  GpioTlmmLib|SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmImplLib.inf
  SpmiLib|SM_P350Pkg/Drivers/SpmiDxe/SpmiImplLib.inf
  Pm8x41Lib|SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41ImplLib.inf
  ClockLib|SM_P350Pkg/Drivers/ClockDxe/ClockImplLib.inf


[LibraryClasses.common.DXE_DRIVER]
  # SoC Drivers
  QcomDxeTimerLib|SM_P350Pkg/Library/QTimerLib/QcomQTimerDxeTimerLib.inf
  GpioTlmmLib|SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmLib.inf
  SpmiLib|SM_P350Pkg/Drivers/SpmiDxe/SpmiLib.inf
  Pm8x41Lib|SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41Lib.inf
  ClockLib|SM_P350Pkg/Drivers/ClockDxe/ClockImplLib.inf

[LibraryClasses.common.UEFI_APPLICATION]
  # SoC Drivers
  GpioTlmmLib|SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmLib.inf
  SpmiLib|SM_P350Pkg/Drivers/SpmiDxe/SpmiLib.inf
  Pm8x41Lib|SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41Lib.inf
  ClockLib|SM_P350Pkg/Drivers/ClockDxe/ClockImplLib.inf

[LibraryClasses.common.UEFI_DRIVER]
  # SoC Drivers
  GpioTlmmLib|SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmLib.inf
  SpmiLib|SM_P350Pkg/Drivers/SpmiDxe/SpmiLib.inf
  Pm8x41Lib|SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41Lib.inf
  ClockLib|SM_P350Pkg/Drivers/ClockDxe/ClockImplLib.inf


################################################################################
#
# Pcd Section - list of all EDK II PCD Entries defined by this Platform
#
################################################################################

[PcdsFeatureFlag.common]
  ## If TRUE, Graphics Output Protocol will be installed on virtual handle created by ConsplitterDxe.
  #  It could be set FALSE to save size.
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutGopSupport|TRUE

[PcdsFixedAtBuild.common]
  gEfiMdePkgTokenSpaceGuid.PcdDefaultTerminalType|4

  gEfiMdeModulePkgTokenSpaceGuid.PcdFirmwareVersionString|L"Alpha"

  # Boot all cores or nothing :)
  gArmPlatformTokenSpaceGuid.PcdCoreCount|4
  gArmPlatformTokenSpaceGuid.PcdClusterCount|1


  #
  # ARM General Interrupt Controller
  #
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0b000000
  gArmTokenSpaceGuid.PcdGicInterruptInterfaceBase|0x0b002000

  # SoC Drivers GPIO TLMM (APQ8016 / MSM8916: 0x1000 stride per GPIO)
  gQcomTokenSpaceGuid.PcdGpioTlmmBaseAddress|0x01000000
  gQcomTokenSpaceGuid.PcdGpioTlmmSummaryIrq|240
  gQcomTokenSpaceGuid.PcdGpioTlmmCtlOffset|0x0000
  gQcomTokenSpaceGuid.PcdGpioTlmmCtlElementSize|0x1000
  gQcomTokenSpaceGuid.PcdGpioTlmmIoOffset|0x0004
  gQcomTokenSpaceGuid.PcdGpioTlmmIoElementSize|0x1000
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrCfgOffset|0x0008
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrCfgElementSize|0x1000
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrStatusOffset|0x000C
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrStatusElementSize|0x1000
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrTargetOffset|0x0008
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrTargetElementSize|0x1000
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrEnableBit|0
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrStatusBit|0
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrAckHigh|FALSE
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrTargetBit|5
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrTargetKpssValue|4
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrRawStatusBit|4
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrPolarityBit|1
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrDetectionBit|2
  gQcomTokenSpaceGuid.PcdGpioTlmmIntrDetectionWidth|2
  gQcomTokenSpaceGuid.PcdGpioTlmmInBit|0
  gQcomTokenSpaceGuid.PcdGpioTlmmOutBit|1
  gQcomTokenSpaceGuid.PcdGpioTlmmOeBit|9
  gQcomTokenSpaceGuid.PcdGpioTlmmMuxBit|2
  gQcomTokenSpaceGuid.PcdGpioTlmmDrvBit|6
  gQcomTokenSpaceGuid.PcdGpioTlmmPullBit|0
  gQcomTokenSpaceGuid.PcdGpioTlmmNumFunctions|12

  # SoC Drivers SPMI / PMIC Arbiter v2 (APQ8016 / PM8916)
  gQcomTokenSpaceGuid.PcdSpmiBaseAddress|0x02000000
  gQcomTokenSpaceGuid.PcdPmicArbCoreAddress|0x0200F000
  gQcomTokenSpaceGuid.PcdSpmiVersion|2
  gQcomTokenSpaceGuid.PcdSpmiMaxPeripherals|256
  gQcomTokenSpaceGuid.PcdPmicArbChannelNum|0
  gQcomTokenSpaceGuid.PcdPmicArbOwnerId|0

  # SoC Drivers QTimer (APQ8016 Frame 0)
  gQcomTokenSpaceGuid.PcdQTimerBase|0x0B021000

  # SoC Drivers MMC / SDHCI (APQ8016 / MSM8916)
  gQcomTokenSpaceGuid.PcdSdccMciHcMode|0x00000078
  gQcomTokenSpaceGuid.PcdSdccHcPwrctlStatusReg|0x000000DC
  gQcomTokenSpaceGuid.PcdSdccHcPwrctlMaskReg|0x000000E0
  gQcomTokenSpaceGuid.PcdSdccHcPwrctlClearReg|0x000000E4
  gQcomTokenSpaceGuid.PcdSdccHcPwrctlCtlReg|0x000000E8
  gQcomTokenSpaceGuid.PcdMmcSdhciDdrCfgVal|0x80040870
  gQcomTokenSpaceGuid.PcdMmcSdc1HdrvPullCtlOffset|0x0010A000
  gQcomTokenSpaceGuid.PcdMmcSdc2HdrvPullCtlOffset|0x00109000

  # SoC Drivers Misc & ARM Arch Timer (APQ8016 Non-Secure Phys PPI 3=19, Virt PPI 4=20)
  gQcomTokenSpaceGuid.PcdGicSpiStart|32
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|0x13
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|0x14

  # GUID of the UI app
  gEfiMdeModulePkgTokenSpaceGuid.PcdBootManagerMenuFile|{ 0x21, 0xaa, 0x2c, 0x46, 0x14, 0x76, 0x03, 0x45, 0x83, 0x6e, 0x8a, 0xb6, 0xf4, 0x66, 0x23, 0x31 }

  gEfiMdePkgTokenSpaceGuid.PcdPlatformBootTimeOut|1

  gEfiMdeModulePkgTokenSpaceGuid.PcdResetOnMemoryTypeInformationChange|FALSE

  gEmbeddedTokenSpaceGuid.PcdMetronomeTickPeriod|1000

  #
  #
  # Fastboot
  #
  gEmbeddedTokenSpaceGuid.PcdAndroidFastbootUsbVendorId|0x18d1
  gEmbeddedTokenSpaceGuid.PcdAndroidFastbootUsbProductId|0xd00d

  #
  # Make VariableRuntimeDxe work at emulated non-volatile variable mode.
  #
  gEfiMdeModulePkgTokenSpaceGuid.PcdEmuVariableNvModeEnable|TRUE

  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiExposedTableVersions|0x20


# Make it so ConOut will choose what's best at startup 
  [PcdsDynamicDefault.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|0 # /8 = column
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|0 #/19 = row
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|0

################################################################################
#
# Components Section - list of all EDK II Modules needed by this Platform
#
################################################################################
[Components.common]
  #
  # PEI Phase modules
  #
  SM_P350Pkg/PrePi/PrePi.inf

  #
  # DXE
  #
  MdeModulePkg/Core/Dxe/DxeMain.inf {
    <LibraryClasses>
      PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
      NULL|MdeModulePkg/Library/DxeCrc32GuidedSectionExtractLib/DxeCrc32GuidedSectionExtractLib.inf
  }

  #
  # Architectural Protocols
  #
  ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf


  MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf
  MdeModulePkg/Universal/Console/TerminalDxe/TerminalDxe.inf
  MdeModulePkg/Universal/SerialDxe/SerialDxe.inf

  MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf

  ArmPkg/Drivers/ArmGic/ArmGicDxe.inf
  ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf

  MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  #
  # SoC Drivers
  #

  # SoC Drivers (Cross-referenced from EFIDroid and Ben)
  SM_P350Pkg/Drivers/BamDxe/BamDxe.inf
  SM_P350Pkg/Drivers/GpioTlmmDxe/GpioTlmmDxe.inf
  SM_P350Pkg/Drivers/GpioTlmmInterruptDxe/GpioTlmmInterruptDxe.inf
  SM_P350Pkg/Drivers/SpmiDxe/SpmiDxe.inf
  SM_P350Pkg/Drivers/Pm8x41Dxe/Pm8x41Dxe.inf
  SM_P350Pkg/Drivers/GenericKeypadDeviceDxe/GenericKeypadDeviceDxe.inf
  SM_P350Pkg/Drivers/KeypadDxe/KeypadDxe.inf
  SM_P350Pkg/Drivers/ClockDxe/ClockDxe.inf
  SM_P350Pkg/Drivers/SdhciMMCHSDxe/SdhciMMCHS.inf

  #
  # Virtual Keyboard
  #
  EmbeddedPkg/Drivers/VirtualKeyboardDxe/VirtualKeyboardDxe.inf

  #
  # Platform Dxes
  #
  SM_P350Pkg/Drivers/SM_P350PkgDxe/SM_P350PkgDxe.inf
  SM_P350Pkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
  SM_P350Pkg/Drivers/LogoDxe/LogoDxe.inf
  #
  # USB Host Support
  #
  MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf

  #
  # USB Mass Storage Support
  #
  MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  #
  # USB Peripheral Support
  #
  EmbeddedPkg/Drivers/AndroidFastbootTransportUsbDxe/FastbootTransportUsbDxe.inf

  #
  # Fastboot
  #
  EmbeddedPkg/Application/AndroidFastboot/AndroidFastbootApp.inf


  #
  # FAT filesystem + GPT/MBR partitioning
  #
  MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf
  FatPkg/EnhancedFatDxe/Fat.inf

  #
  # ACPI Support
  #
  MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableDxe.inf
  MdeModulePkg/Universal/Acpi/AcpiPlatformDxe/AcpiPlatformDxe.inf
  MdeModulePkg/Universal/Acpi/BootGraphicsResourceTableDxe/BootGraphicsResourceTableDxe.inf
!if $(SMP_PARKING) == 1
  SM_P350Pkg/AcpiTables/AcpiTablesSmp.inf
!elseif $(GTDT_REV1) == 1
  SM_P350Pkg/AcpiTables/AcpiTablesUpJ250f.inf
!else
  SM_P350Pkg/AcpiTables/AcpiTablesUp.inf
!endif
  
  #
  # SMBIOS Support
  #
  SM_P350Pkg/Drivers/SmbiosPlatformDxe/SmbiosPlatformDxe.inf
  MdeModulePkg/Universal/SmbiosDxe/SmbiosDxe.inf

  #
  # Bds
  #
  MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf {
    <LibraryClasses>
      PcdLib|MdePkg/Library/DxePcdLib/DxePcdLib.inf
  }
  MdeModulePkg/Universal/DisplayEngineDxe/DisplayEngineDxe.inf
  MdeModulePkg/Universal/SetupBrowserDxe/SetupBrowserDxe.inf
  MdeModulePkg/Universal/DriverHealthManagerDxe/DriverHealthManagerDxe.inf
  MdeModulePkg/Universal/BdsDxe/BdsDxe.inf
  MdeModulePkg/Application/UiApp/UiApp.inf {
    <LibraryClasses>
      NULL|MdeModulePkg/Library/DeviceManagerUiLib/DeviceManagerUiLib.inf
      NULL|MdeModulePkg/Library/BootManagerUiLib/BootManagerUiLib.inf
      NULL|MdeModulePkg/Library/BootMaintenanceManagerUiLib/BootMaintenanceManagerUiLib.inf
      PcdLib|MdePkg/Library/DxePcdLib/DxePcdLib.inf
  }
  SM_P350Pkg/Application/SM_P350Diag/SM_P350Diag.inf
  ShellPkg/Application/Shell/Shell.inf {
    <LibraryClasses>
      ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDebug1CommandsLib/UefiShellDebug1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellInstall1CommandsLib/UefiShellInstall1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellNetwork1CommandsLib/UefiShellNetwork1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellAcpiViewCommandLib/UefiShellAcpiViewCommandLib.inf
      HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
      PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
      BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf
    <PcdsFixedAtBuild>
      gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0xFF
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
      gEfiMdePkgTokenSpaceGuid.PcdUefiLibMaxPrintBufferSize|8000
  }
!ifdef $(INCLUDE_TFTP_COMMAND)
  ShellPkg/DynamicCommand/TftpDynamicCommand/TftpDynamicCommand.inf
!endif #$(INCLUDE_TFTP_COMMAND)
