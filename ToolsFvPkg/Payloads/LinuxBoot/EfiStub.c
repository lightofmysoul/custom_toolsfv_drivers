#include "LinuxBoot.h"

#define KERNEL_PARTITION    L"pad"
#define KERNEL_LABEL        L"LINUXBOOT"
#define KERNEL_FILE         L"Image"
#define PACKED_KERNEL_FILE  L"Image.lzma"
#define DTB_FILE            L"dtb"
#define INITRD_FILE         L"initrd"
#define CMDLINE_FILE        L"cmdline"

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
ReadKernelFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT UINT8              **Kernel,
  OUT UINTN              *KernelSize,
  OUT UINTN              *PackedSize
  )
{
  UINT8       *Packed;
  UINT32      Size;
  EFI_STATUS  Status;

  Status = ReadFile (Root, PACKED_KERNEL_FILE, &Packed, PackedSize);
  if (Status == EFI_NOT_FOUND) {
    *PackedSize = 0;
    return ReadFile (Root, KERNEL_FILE, Kernel, KernelSize);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status      = Unpack (Packed, *PackedSize, Kernel, &Size);
  *KernelSize = Size;
  gBS->FreePool (Packed);
  return Status;
}

STATIC
EFI_STATUS
ReadDtb (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  )
{
  EFI_STATUS  Status;

  Status = ReadFile (Root, DTB_FILE, Dtb, DtbSize);
  if (!EFI_ERROR (Status) &&
      ((*DtbSize < 8) || (SwapBytes32 (ReadUnaligned32 ((UINT32 *)*Dtb)) != FDT_MAGIC) ||
       (SwapBytes32 (ReadUnaligned32 ((UINT32 *)(*Dtb + 4))) > *DtbSize)))
  {
    gBS->FreePool (*Dtb);
    Status = EFI_COMPROMISED_DATA;
  }

  return Status;
}

STATIC
EFI_STATUS
ReadCommandLine (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT CHAR16             **Options,
  OUT UINT32             *OptionsSize
  )
{
  UINT8       *Text;
  UINTN       Size;
  UINTN       Index;
  EFI_STATUS  Status;

  *Options     = NULL;
  *OptionsSize = 0;
  Status       = ReadFile (Root, CMDLINE_FILE, &Text, &Size);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_NOT_FOUND) ? EFI_SUCCESS : Status;
  }

  while ((Size > 0) && (Text[Size - 1] <= ' ')) {
    Size--;
  }

  for (Index = 0; Index < Size; Index++) {
    if ((Text[Index] < ' ') || (Text[Index] > '~')) {
      Status = EFI_INVALID_PARAMETER;
    }
  }

  if (!EFI_ERROR (Status) && (Size > 0)) {
    Status = gBS->AllocatePool (EfiLoaderData, (Size + 1) * sizeof (CHAR16), (VOID **)Options);
  }

  if (!EFI_ERROR (Status) && (Size > 0)) {
    for (Index = 0; Index < Size; Index++) {
      (*Options)[Index] = Text[Index];
    }

    (*Options)[Size] = L'\0';
    *OptionsSize     = (UINT32)((Size + 1) * sizeof (CHAR16));
  }

  gBS->FreePool (Text);
  return Status;
}

STATIC
EFI_STATUS
StartKernel (
  IN EFI_HANDLE  ImageHandle,
  IN UINT8       *Kernel,
  IN UINTN       KernelSize,
  IN CHAR16      *Options,
  IN UINT32      OptionsSize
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

  Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Kernel, KernelSize, &KernelHandle);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (KernelHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded);
    if (EFI_ERROR (Status)) {
      gBS->UnloadImage (KernelHandle);
    }
  }

  if (!EFI_ERROR (Status)) {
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
  CHAR16             *Options;
  UINT32             OptionsSize;
  EFI_HANDLE         InitrdHandle;
  EFI_STATUS         Status;

  Status = OpenFileSystem (KERNEL_PARTITION, KERNEL_LABEL, &Root);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: LINUXBOOT partition: %r\n", Status);
    return Status;
  }

  Status = ReadKernelFile (Root, &Kernel, &KernelSize, &PackedSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: kernel from LINUXBOOT: %r\n", Status);
    Root->Close (Root);
    return Status;
  }

  Status = ReadDtb (Root, &Dtb, &DtbSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: dtb from LINUXBOOT: %r\n", Status);
    Root->Close (Root);
    goto FreeKernel;
  }

  mInitrd     = NULL;
  mInitrdSize = 0;
  Status      = ReadFile (Root, INITRD_FILE, &mInitrd, &mInitrdSize);
  if (Status == EFI_NOT_FOUND) {
    mInitrd = NULL;
    Status  = EFI_SUCCESS;
  }

  Options     = NULL;
  OptionsSize = 0;
  if (!EFI_ERROR (Status)) {
    Status = ReadCommandLine (Root, &Options, &OptionsSize);
    if (EFI_ERROR (Status) && (mInitrd != NULL)) {
      gBS->FreePool (mInitrd);
    }
  }

  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: initrd or cmdline from LINUXBOOT: %r\n", Status);
    goto FreeDtb;
  }

  Log (
    "linuxboot: LINUXBOOT: packed kernel 0x%lx bytes, dtb 0x%lx, initrd 0x%lx, command line %u bytes\n",
    PackedSize,
    DtbSize,
    mInitrdSize,
    OptionsSize
    );

  Log ("linuxboot: root of trust: %r\n", SetRootOfTrust (Bundle));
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
    Status = StartKernel (ImageHandle, Kernel, KernelSize, Options, OptionsSize);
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
  if (Options != NULL) {
    gBS->FreePool (Options);
  }

  if (mInitrd != NULL) {
    gBS->FreePool (mInitrd);
  }

FreeDtb:
  gBS->FreePool (Dtb);
FreeKernel:
  gBS->FreePool (Kernel);
  return Status;
}
