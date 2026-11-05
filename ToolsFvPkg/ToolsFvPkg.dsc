[Defines]
  PLATFORM_NAME           = ToolsFvPkg
  PLATFORM_GUID           = 4C9135D8-F51F-416F-BF36-641BA0D83937
  PLATFORM_VERSION        = 0.1
  DSC_SPECIFICATION       = 0x00010005
  OUTPUT_DIRECTORY        = build/edk2
  SUPPORTED_ARCHITECTURES = AARCH64
  BUILD_TARGETS           = RELEASE
  SKUID_IDENTIFIER        = DEFAULT
  FLASH_DEFINITION        = ToolsFvPkg/ToolsFvPkg.fdf
  DEFINE XRBOOT_USB       = TRUE

!include MdePkg/MdeLibs.dsc.inc

[LibraryClasses]
  UefiDriverEntryPoint|MdePkg/Library/UefiDriverEntryPoint/UefiDriverEntryPoint.inf
  UefiApplicationEntryPoint|MdePkg/Library/UefiApplicationEntryPoint/UefiApplicationEntryPoint.inf
  UefiBootServicesTableLib|MdePkg/Library/UefiBootServicesTableLib/UefiBootServicesTableLib.inf
  DebugLib|MdePkg/Library/BaseDebugLibNull/BaseDebugLibNull.inf
  BaseLib|MdePkg/Library/BaseLib/BaseLib.inf
  BaseMemoryLib|MdePkg/Library/BaseMemoryLib/BaseMemoryLib.inf
  PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
  PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
  DevicePathLib|MdePkg/Library/UefiDevicePathLib/UefiDevicePathLib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf
  ExtractGuidedSectionLib|MdePkg/Library/DxeExtractGuidedSectionLib/DxeExtractGuidedSectionLib.inf
  MemoryAllocationLib|MdePkg/Library/UefiMemoryAllocationLib/UefiMemoryAllocationLib.inf
  UefiRuntimeServicesTableLib|MdePkg/Library/UefiRuntimeServicesTableLib/UefiRuntimeServicesTableLib.inf

[Components]
  ToolsFvPkg/LauncherDxe/LauncherDxe.inf
  ToolsFvPkg/Payloads/Hello/Hello.inf
  ToolsFvPkg/Payloads/Crash/Crash.inf
  ToolsFvPkg/Payloads/Hang/Hang.inf
  ToolsFvPkg/Payloads/GopProbe/GopProbe.inf
  ToolsFvPkg/Payloads/UsbProbe/UsbProbe.inf
  ToolsFvPkg/Payloads/XrBoot/XrBoot.inf {
    <LibraryClasses>
      NULL|MdeModulePkg/Library/LzmaCustomDecompressLib/LzmaCustomDecompressLib.inf
!if $(XRBOOT_USB) == TRUE
    <BuildOptions>
      *_*_*_CC_FLAGS = -DXRBOOT_USB
!endif
  }
