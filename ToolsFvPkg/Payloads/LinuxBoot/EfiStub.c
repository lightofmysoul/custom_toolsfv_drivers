#include "LinuxBoot.h"

#define KERNEL_PARTITION    L"pad"
#define KERNEL_LABEL        L"LINUXBOOT"
#define KERNEL_FILE         L"Image"
#define PACKED_KERNEL_FILE  L"Image.lzma"
#define DTB_FILE            L"dtb"
#define INITRD_FILE         L"initrd"
#define CMDLINE_FILE        L"cmdline"
#define MAX_COMMAND_LINE    2048

typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} INITRD_DEVICE_PATH;

STATIC EFI_GUID  mFdtTableGuid = FDT_TABLE_GUID;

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
StartKernel (
  IN EFI_HANDLE  ImageHandle,
  IN UINT8       *Kernel,
  IN UINTN       KernelSize,
  IN CHAR16      *Options,
  IN UINT32      OptionsSize,
  IN KM_ROOT     *KmRoot OPTIONAL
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
  Status       = gBS->LoadImage (FALSE, ImageHandle, NULL, Kernel, KernelSize, &KernelHandle);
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
      Log ("linuxboot: root of trust: %r\n", SetRootOfTrust (KmRoot));
    }

    Loaded->LoadOptions     = Options;
    Loaded->LoadOptionsSize = OptionsSize;
    StartRamMemoryMap (Partitions, PartitionCount);
    LogMemoryMap ();
    Log ("linuxboot: EFI stub kernel 0x%lx bytes, %u RAM partitions, starting\n", KernelSize, PartitionCount);
    Status = gBS->StartImage (KernelHandle, NULL, NULL);
    StopRamMemoryMap ();
  }

  gBS->FreePool (Partitions);
  return Status;
}

EFI_STATUS
BootLinux (
  IN EFI_HANDLE  ImageHandle,
  IN UINT8       *Kernel,
  IN UINTN       KernelSize,
  IN UINT8       *Dtb,
  IN UINT8       *Initrd OPTIONAL,
  IN UINTN       InitrdSize,
  IN CHAR8       *CommandLine OPTIONAL,
  IN KM_ROOT     *KmRoot OPTIONAL
  )
{
  CHAR16      *Options;
  UINT32      OptionsSize;
  UINTN       Length;
  EFI_HANDLE  InitrdHandle;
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
  Status       = gBS->InstallConfigurationTable (&mFdtTableGuid, Dtb);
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
    Status = StartKernel (ImageHandle, Kernel, KernelSize, Options, OptionsSize, KmRoot);
  }

  Log ("linuxboot: EFI stub kernel: %r\n", Status);
  if (InitrdHandle != NULL) {
    gBS->UninstallMultipleProtocolInterfaces (
           InitrdHandle,
           &gEfiDevicePathProtocolGuid,
           &mInitrdDevicePath,
           &gEfiLoadFile2ProtocolGuid,
           &mInitrdLoadFile,
           NULL
           );
  }

  gBS->InstallConfigurationTable (&mFdtTableGuid, NULL);
  mInitrd     = NULL;
  mInitrdSize = 0;
  if (Options != NULL) {
    gBS->FreePool (Options);
  }

  return Status;
}

EFI_STATUS
BootEfiStub (
  IN EFI_HANDLE         ImageHandle,
  IN LINUX_BOOT_BUNDLE  *Bundle
  )
{
  EFI_FILE_PROTOCOL  *Root;
  UINT8              *Kernel;
  UINTN              KernelSize;
  UINTN              PackedSize;
  UINT8              *Dtb;
  UINTN              DtbSize;
  UINT8              *Initrd;
  UINTN              InitrdSize;
  CHAR8              *CommandLine;
  UINTN              Length;
  KM_ROOT            KmRoot;
  EFI_STATUS         Status;

  Status = OpenFileSystem (KERNEL_PARTITION, KERNEL_LABEL, NULL, &Root);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: LINUXBOOT partition: %r\n", Status);
    return Status;
  }

  Status = ReadKernelImage (Root, PACKED_KERNEL_FILE, &Kernel, &KernelSize, &PackedSize);
  if (Status == EFI_NOT_FOUND) {
    Status = ReadKernelImage (Root, KERNEL_FILE, &Kernel, &KernelSize, &PackedSize);
  }

  if (EFI_ERROR (Status)) {
    Log ("linuxboot: kernel from LINUXBOOT: %r\n", Status);
    Root->Close (Root);
    return Status;
  }

  Status = ReadDtb (Root, DTB_FILE, &Dtb, &DtbSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: dtb from LINUXBOOT: %r\n", Status);
    Root->Close (Root);
    goto FreeKernel;
  }

  Initrd     = NULL;
  InitrdSize = 0;
  Status     = ReadFile (Root, INITRD_FILE, &Initrd, &InitrdSize);
  if (Status == EFI_NOT_FOUND) {
    Initrd = NULL;
    Status = EFI_SUCCESS;
  }

  CommandLine = NULL;
  Length      = 0;
  if (!EFI_ERROR (Status)) {
    Status = ReadCommandLine (Root, CMDLINE_FILE, &CommandLine, &Length);
    if (Status == EFI_NOT_FOUND) {
      CommandLine = NULL;
      Status      = EFI_SUCCESS;
    } else if (EFI_ERROR (Status) && (Initrd != NULL)) {
      gBS->FreePool (Initrd);
    }
  }

  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: initrd or cmdline from LINUXBOOT: %r\n", Status);
    goto FreeDtb;
  }

  Log (
    "linuxboot: LINUXBOOT: packed kernel 0x%lx bytes, dtb 0x%lx, initrd 0x%lx, command line %lu characters\n",
    PackedSize,
    DtbSize,
    InitrdSize,
    Length
    );

  BundleKmRoot (Bundle, &KmRoot);
  Status = BootLinux (ImageHandle, Kernel, KernelSize, Dtb, Initrd, InitrdSize, CommandLine, &KmRoot);
  if (CommandLine != NULL) {
    gBS->FreePool (CommandLine);
  }

  if (Initrd != NULL) {
    gBS->FreePool (Initrd);
  }

FreeDtb:
  gBS->FreePool (Dtb);
FreeKernel:
  gBS->FreePool (Kernel);
  return Status;
}
