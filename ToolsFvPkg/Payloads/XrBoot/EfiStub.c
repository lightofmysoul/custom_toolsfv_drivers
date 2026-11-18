#include "XrBoot.h"

#define MAX_COMMAND_LINE        2048
#define DT_FIXUP_PROTOCOL_GUID  { 0xe617d64c, 0xfe08, 0x46da, { 0xf4, 0xdc, 0xbb, 0xd5, 0x87, 0x0c, 0x73, 0x00 } }
#define DT_FIXUP_REVISION       0x00010000
#define DT_APPLY_FIXUPS         0x00000001

typedef struct _DT_FIXUP_PROTOCOL DT_FIXUP_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *DT_FIXUP)(
  IN     DT_FIXUP_PROTOCOL  *This,
  IN OUT VOID               *Fdt,
  IN OUT UINTN              *BufferSize,
  IN     UINT32             Flags
  );

struct _DT_FIXUP_PROTOCOL {
  UINT64      Revision;
  DT_FIXUP    Fixup;
};

typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} INITRD_DEVICE_PATH;

STATIC EFI_GUID  mFdtTableGuid = FDT_TABLE_GUID;
STATIC EFI_GUID  mDtFixupGuid  = DT_FIXUP_PROTOCOL_GUID;

STATIC INITRD_DEVICE_PATH  mInitrdDevicePath = {
  {
    { MEDIA_DEVICE_PATH, MEDIA_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 }
    },
    LINUX_INITRD_MEDIA_GUID
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  }
};

STATIC UINT8  *mInitrd;
STATIC UINTN  mInitrdSize;

STATIC
EFI_STATUS
EFIAPI
LoadInitrd (
  IN     EFI_LOAD_FILE2_PROTOCOL   *This,
  IN     EFI_DEVICE_PATH_PROTOCOL  *FilePath,
  IN     BOOLEAN                   BootPolicy,
  IN OUT UINTN                     *BufferSize,
  IN     VOID                      *Buffer OPTIONAL
  )
{
  if (BootPolicy) {
    return EFI_UNSUPPORTED;
  }

  if ((Buffer == NULL) || (*BufferSize < mInitrdSize)) {
    *BufferSize = mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (Buffer, mInitrd, mInitrdSize);
  *BufferSize = mInitrdSize;
  return EFI_SUCCESS;
}

STATIC EFI_LOAD_FILE2_PROTOCOL  mInitrdLoadFile = { LoadInitrd };

STATIC
EFI_STATUS
EFIAPI
FixDeviceTree (
  IN     DT_FIXUP_PROTOCOL  *This,
  IN OUT VOID               *Fdt,
  IN OUT UINTN              *BufferSize,
  IN     UINT32             Flags
  )
{
  if ((Fdt == NULL) || (BufferSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  return ((Flags & DT_APPLY_FIXUPS) != 0) ? FixupDeviceTree (Fdt, BufferSize) : EFI_SUCCESS;
}

STATIC DT_FIXUP_PROTOCOL  mDtFixup = { DT_FIXUP_REVISION, FixDeviceTree };

STATIC
EFI_STATUS
StartKernel (
  IN EFI_HANDLE                ImageHandle,
  IN UINT8                     *Kernel,
  IN UINTN                     KernelSize,
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath OPTIONAL,
  IN CHAR16                    *Options,
  IN UINT32                    OptionsSize,
  IN KM_ROOT                   *KmRoot OPTIONAL
  )
{
  EFI_HANDLE                 KernelHandle;
  EFI_LOADED_IMAGE_PROTOCOL  *Loaded;
  RAM_PARTITION_ENTRY        *Partitions;
  UINT32                     PartitionCount;
  EFI_STATUS                 Status;

  Status = GetRamPartitions (&Partitions, &PartitionCount);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  KernelHandle = NULL;
  Status       = gBS->LoadImage (FALSE, ImageHandle, FilePath, Kernel, KernelSize, &KernelHandle);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (KernelHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded);
    if (EFI_ERROR (Status)) {
      gBS->UnloadImage (KernelHandle);
    }
  } else if ((Status == EFI_SECURITY_VIOLATION) && (KernelHandle != NULL)) {
    gBS->UnloadImage (KernelHandle);
  }

  if (!EFI_ERROR (Status)) {
    if (KmRoot != NULL) {
      Log ("xrboot: root of trust: %r\n", SetRootOfTrust (KmRoot));
    }

    Loaded->LoadOptions     = Options;
    Loaded->LoadOptionsSize = OptionsSize;
    StartRamMemoryMap (Partitions, PartitionCount);
    UninstallGop ();
    LogMemoryMap ();
    Log ("xrboot: EFI stub kernel 0x%lx bytes, %u RAM partitions, starting\n", KernelSize, PartitionCount);
    Status = gBS->StartImage (KernelHandle, NULL, NULL);
    ReinstallGop ();
    StopRamMemoryMap ();
  }

  gBS->FreePool (Partitions);
  return Status;
}

EFI_STATUS
BootLinux (
  IN EFI_HANDLE                ImageHandle,
  IN UINT8                     *Kernel,
  IN UINTN                     KernelSize,
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath OPTIONAL,
  IN UINT8                     *Dtb,
  IN UINT8                     *Initrd OPTIONAL,
  IN UINTN                     InitrdSize,
  IN CHAR8                     *CommandLine OPTIONAL,
  IN KM_ROOT                   *KmRoot OPTIONAL
  )
{
  CHAR16      *Options;
  UINT32      OptionsSize;
  UINTN       Length;
  EFI_HANDLE  InitrdHandle;
  EFI_HANDLE  FixupHandle;
  EFI_STATUS  Status;

  Options     = NULL;
  OptionsSize = 0;
  Length      = (CommandLine != NULL) ? AsciiStrLen (CommandLine) : 0;
  if (Length >= MAX_COMMAND_LINE) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (Length > 0) {
    Status = gBS->AllocatePool (EfiLoaderData, (Length + 1) * sizeof (CHAR16), (VOID **)&Options);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    AsciiStrToUnicodeStrS (CommandLine, Options, Length + 1);
    OptionsSize = (UINT32)((Length + 1) * sizeof (CHAR16));
  }

  mInitrd      = Initrd;
  mInitrdSize  = (Initrd != NULL) ? InitrdSize : 0;
  InitrdHandle = NULL;
  FixupHandle  = NULL;
  Status       = gBS->InstallConfigurationTable (&mFdtTableGuid, Dtb);
  if (!EFI_ERROR (Status)) {
    Status = gBS->InstallProtocolInterface (&FixupHandle, &mDtFixupGuid, EFI_NATIVE_INTERFACE, &mDtFixup);
  }

  if (!EFI_ERROR (Status) && (mInitrd != NULL)) {
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &InitrdHandle,
                    &gEfiDevicePathProtocolGuid,
                    &mInitrdDevicePath,
                    &gEfiLoadFile2ProtocolGuid,
                    &mInitrdLoadFile,
                    NULL
                    );
  }

  if (!EFI_ERROR (Status)) {
    Status = StartKernel (ImageHandle, Kernel, KernelSize, FilePath, Options, OptionsSize, KmRoot);
  }

  Log ("xrboot: EFI stub kernel: %r\n", Status);
  if (InitrdHandle != NULL) {
    // systemd-stub takes the device path away for its own initrd
    gBS->UninstallProtocolInterface (InitrdHandle, &gEfiDevicePathProtocolGuid, &mInitrdDevicePath);
    gBS->UninstallProtocolInterface (InitrdHandle, &gEfiLoadFile2ProtocolGuid, &mInitrdLoadFile);
  }

  if (FixupHandle != NULL) {
    gBS->UninstallProtocolInterface (FixupHandle, &mDtFixupGuid, &mDtFixup);
  }

  gBS->InstallConfigurationTable (&mFdtTableGuid, NULL);
  mInitrd     = NULL;
  mInitrdSize = 0;
  if (Options != NULL) {
    gBS->FreePool (Options);
  }

  return Status;
}
