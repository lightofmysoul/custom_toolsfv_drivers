#include "LinuxBoot.h"

#define BOOT_LABEL         L"boot"
#define BOOT_MAGIC         "ANDROID!"
#define BOOT_PAGE_SIZE     SIZE_4KB
#define VENDOR_BOOT_LABEL  L"vendor_boot"
#define VENDOR_BOOT_MAGIC  "VNDRBOOT"
#define ARM64_IMAGE_MAGIC  SIGNATURE_32 ('A', 'R', 'M', 0x64)
#define ARM64_IMAGE_BE     BIT0
#define EXIT_ATTEMPTS      8

typedef struct {
  UINT8     Magic[8];
  UINT32    KernelSize;
  UINT32    RamdiskSize;
  UINT32    OsVersion;
  UINT32    HeaderSize;
  UINT32    Reserved[4];
  UINT32    HeaderVersion;
} BOOT_IMAGE_HEADER;

typedef struct {
  UINT8     Magic[8];
  UINT32    HeaderVersion;
  UINT32    PageSize;
  UINT32    KernelAddress;
  UINT32    RamdiskAddress;
  UINT32    VendorRamdiskSize;
  UINT8     CommandLine[2048];
  UINT32    TagsAddress;
  UINT8     Name[16];
  UINT32    HeaderSize;
} VENDOR_BOOT_HEADER;

typedef struct {
  UINT32    Code0;
  UINT32    Code1;
  UINT64    TextOffset;
  UINT64    ImageSize;
  UINT64    Flags;
  UINT64    Reserved[3];
  UINT32    Magic;
  UINT32    PeOffset;
} ARM64_IMAGE_HEADER;

typedef struct {
  UINT64    KernelAddress;
  UINT64    KernelSize;
  UINT64    DtbAddress;
  UINT64    InitrdAddress;
  UINT64    InitrdSize;
} LINUX_BOOT_LAYOUT;

STATIC EFI_GUID  mPartitionRecordGuid = PARTITION_RECORD_GUID;
STATIC EFI_GUID  mQcomTokenSpaceGuid  = QCOM_TOKEN_SPACE_GUID;
STATIC EFI_GUID  mQcomScmGuid         = QCOM_SCM_PROTOCOL_GUID;
STATIC EFI_GUID  mQseecomGuid         = QSEECOM_PROTOCOL_GUID;
STATIC EFI_GUID  mVerifiedBootGuid    = VERIFIED_BOOT_PROTOCOL_GUID;

STATIC
VOID
__attribute__ ((naked, noreturn))
JumpToKernel (
  IN UINT64  Entry,
  IN UINT64  Dtb
  )
{
  __asm__ volatile (
    "msr   daifset, #0xf\n"
    "mov   x19, x0\n"
    "mov   x20, x1\n"
    "dsb   sy\n"
    "mrs   x2, sctlr_el1\n"
    "bic   x2, x2, #0x1\n"
    "bic   x2, x2, #0x4\n"
    "bic   x2, x2, #0x1000\n"
    "msr   sctlr_el1, x2\n"
    "isb\n"
    "tlbi  vmalle1\n"
    "ic    iallu\n"
    "dsb   sy\n"
    "isb\n"
    "mov   x0, x20\n"
    "mov   x1, xzr\n"
    "mov   x2, xzr\n"
    "mov   x3, xzr\n"
    "br    x19\n"
    );
}

STATIC
EFI_STATUS
GetVariable64 (
  IN  CHAR16  *Name,
  OUT UINT64  *Value
  )
{
  UINTN       Size;
  EFI_STATUS  Status;

  Size   = sizeof (*Value);
  Status = gRT->GetVariable (Name, &mQcomTokenSpaceGuid, NULL, &Size, Value);
  if (!EFI_ERROR (Status) && (Size != sizeof (*Value))) {
    Status = EFI_BAD_BUFFER_SIZE;
  }

  return Status;
}

EFI_STATUS
OpenPartition (
  IN  CONST CHAR16           *Label,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_PARTITION_ENTRY    *Entry;
  EFI_BLOCK_IO_PROTOCOL  *Candidate;
  EFI_STATUS             Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *BlockIo = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mPartitionRecordGuid, (VOID **)&Entry)) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&Candidate)) ||
        Candidate->Media->RemovableMedia || !Candidate->Media->LogicalPartition ||
        (StrnCmp (Entry->PartitionName, Label, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    if (*BlockIo != NULL) {
      *BlockIo = NULL;
      break;
    }

    *BlockIo = Candidate;
  }

  gBS->FreePool (Handles);
  return *BlockIo != NULL ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN  UINT64                 Size,
  OUT UINT8                  **Buffer,
  OUT UINTN                  *Pages
  )
{
  UINT32                Block;
  EFI_PHYSICAL_ADDRESS  Address;
  EFI_STATUS            Status;

  Block = BlockIo->Media->BlockSize;
  if ((Block == 0) || (BlockIo->Media->IoAlign > EFI_PAGE_SIZE)) {
    return EFI_UNSUPPORTED;
  }

  Size = ALIGN_VALUE (Size, Block);
  if (Size > MultU64x32 (BlockIo->Media->LastBlock + 1, Block)) {
    return EFI_END_OF_MEDIA;
  }

  *Pages = EFI_SIZE_TO_PAGES ((UINTN)Size);
  Status = gBS->AllocatePages (AllocateAnyPages, EfiLoaderData, *Pages, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Buffer = (UINT8 *)(UINTN)Address;
  Status  = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, (UINTN)Size, *Buffer);
  if (EFI_ERROR (Status)) {
    gBS->FreePages (Address, *Pages);
  }

  return Status;
}

STATIC
EFI_STATUS
ReadHeader (
  IN  CONST CHAR16           *Label,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo,
  OUT VOID                   *Header,
  IN  UINTN                  Size
  )
{
  UINT8       *Page;
  UINTN       Pages;
  EFI_STATUS  Status;

  Status = OpenPartition (Label, BlockIo);
  if (!EFI_ERROR (Status)) {
    Status = ReadBlocks (*BlockIo, BOOT_PAGE_SIZE, &Page, &Pages);
  }

  if (!EFI_ERROR (Status)) {
    CopyMem (Header, Page, Size);
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)Page, Pages);
  }

  return Status;
}

STATIC
EFI_STATUS
ReadKernel (
  OUT UINT8   **Buffer,
  OUT UINTN   *Pages,
  OUT UINT32  *KernelSize,
  OUT UINT32  *OsVersion
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  BOOT_IMAGE_HEADER      Header;
  EFI_STATUS             Status;

  Status = ReadHeader (BOOT_LABEL, &BlockIo, &Header, sizeof (Header));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *KernelSize = Header.KernelSize;
  *OsVersion  = Header.OsVersion;
  if ((CompareMem (Header.Magic, BOOT_MAGIC, sizeof (Header.Magic)) != 0) || (Header.HeaderVersion < 3) ||
      (*KernelSize < sizeof (ARM64_IMAGE_HEADER)))
  {
    return EFI_UNSUPPORTED;
  }

  return ReadBlocks (BlockIo, (UINT64)BOOT_PAGE_SIZE + *KernelSize, Buffer, Pages);
}

EFI_STATUS
ReadBootOsVersion (
  OUT UINT32  *OsVersion
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  BOOT_IMAGE_HEADER      Header;
  EFI_STATUS             Status;

  Status = ReadHeader (BOOT_LABEL, &BlockIo, &Header, sizeof (Header));
  if (!EFI_ERROR (Status) && (CompareMem (Header.Magic, BOOT_MAGIC, sizeof (Header.Magic)) != 0)) {
    Status = EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    *OsVersion = Header.OsVersion;
  }

  return Status;
}

STATIC
EFI_STATUS
ReadVendorRamdisk (
  IN  LINUX_BOOT_BUNDLE  *Bundle,
  OUT UINT8              **Buffer,
  OUT UINTN              *Pages,
  OUT UINT8              **Ramdisk
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  VENDOR_BOOT_HEADER     Header;
  UINT64                 Offset;
  UINT32                 Crc;
  EFI_STATUS             Status;

  Status = ReadHeader (VENDOR_BOOT_LABEL, &BlockIo, &Header, sizeof (Header));
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((CompareMem (Header.Magic, VENDOR_BOOT_MAGIC, sizeof (Header.Magic)) != 0) || (Header.HeaderVersion < 3) ||
      (Header.PageSize == 0) || ((Header.PageSize & (Header.PageSize - 1)) != 0) ||
      (Header.VendorRamdiskSize != Bundle->VendorRamdiskSize))
  {
    return EFI_UNSUPPORTED;
  }

  Offset = ALIGN_VALUE ((UINT64)Header.HeaderSize, Header.PageSize);
  Status = ReadBlocks (BlockIo, Offset + Header.VendorRamdiskSize, Buffer, Pages);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Ramdisk = *Buffer + Offset;
  Status   = gBS->CalculateCrc32 (*Ramdisk, Header.VendorRamdiskSize, &Crc);
  if (!EFI_ERROR (Status) && (Crc != Bundle->VendorRamdiskCrc32)) {
    Status = EFI_CRC_ERROR;
  }

  if (EFI_ERROR (Status)) {
    gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)*Buffer, *Pages);
  }

  return Status;
}

STATIC
EFI_STATUS
PlanLayout (
  IN  ARM64_IMAGE_HEADER  *Kernel,
  IN  UINT32              KernelSize,
  IN  LINUX_BOOT_BUNDLE   *Bundle,
  OUT LINUX_BOOT_LAYOUT   *Layout
  )
{
  UINT64      Base;
  UINT64      RegionSize;
  UINT64      Footprint;
  EFI_STATUS  Status;

  if ((Kernel->Magic != ARM64_IMAGE_MAGIC) || (Kernel->ImageSize == 0) || ((Kernel->Flags & ARM64_IMAGE_BE) != 0)) {
    return EFI_UNSUPPORTED;
  }

  Status = GetVariable64 (L"KernelBaseAddr", &Base);
  if (!EFI_ERROR (Status)) {
    Status = GetVariable64 (L"KernelSize", &RegionSize);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Layout->InitrdSize = (UINT64)Bundle->InitrdSize + Bundle->VendorRamdiskSize;
  Footprint          = ALIGN_VALUE (Layout->InitrdSize, BOOT_PAGE_SIZE) + BOOT_PAGE_SIZE + BOOT_PAGE_SIZE + SIZE_2MB +
              Kernel->TextOffset + MAX (Kernel->ImageSize, KernelSize);
  if (((Base & (SIZE_2MB - 1)) != 0) || (Kernel->TextOffset > SIZE_2MB) || (Kernel->ImageSize > SIZE_1GB) ||
      (RegionSize < Footprint) || (Base + RegionSize < Base))
  {
    return EFI_BUFFER_TOO_SMALL;
  }

  Layout->KernelAddress = Base + Kernel->TextOffset;
  Layout->KernelSize    = KernelSize;
  Layout->InitrdAddress = Base + RegionSize - (ALIGN_VALUE (Layout->InitrdSize, BOOT_PAGE_SIZE) + BOOT_PAGE_SIZE);
  Layout->DtbAddress    = Layout->InitrdAddress - (BOOT_PAGE_SIZE + SIZE_2MB);
  return EFI_SUCCESS;
}

STATIC
VOID
PlaceImages (
  IN UINT8              *Kernel,
  IN UINT8              *VendorRamdisk,
  IN LINUX_BOOT_BUNDLE  *Bundle,
  IN LINUX_BOOT_LAYOUT  *Layout
  )
{
  UINT8  *Dtb;
  UINT8  *Initrd;

  Dtb    = (UINT8 *)(UINTN)Layout->DtbAddress;
  Initrd = (UINT8 *)(UINTN)Layout->InitrdAddress;
  CopyMem ((VOID *)(UINTN)Layout->KernelAddress, Kernel, (UINTN)Layout->KernelSize);
  CopyMem (Dtb, (UINT8 *)Bundle + Bundle->DtbOffset, Bundle->DtbSize);
  CopyMem (Initrd, (UINT8 *)Bundle + Bundle->InitrdOffset, Bundle->InitrdSize);
  CopyMem (Initrd + Bundle->InitrdSize, VendorRamdisk, Bundle->VendorRamdiskSize);
  WriteUnaligned64 ((UINT64 *)(Dtb + Bundle->InitrdStartValue), SwapBytes64 (Layout->InitrdAddress));
  WriteUnaligned64 ((UINT64 *)(Dtb + Bundle->InitrdEndValue), SwapBytes64 (Layout->InitrdAddress + Layout->InitrdSize));
}

STATIC
EFI_STATUS
LeaveBootServices (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map;
  UINTN                  MapSize;
  UINTN                  Size;
  UINTN                  MapKey;
  UINTN                  DescriptorSize;
  UINT32                 DescriptorVersion;
  UINTN                  Attempt;
  EFI_STATUS             Status;

  MapSize = 0;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  MapSize += SIZE_16KB;
  Status   = gBS->AllocatePool (EfiLoaderData, MapSize, (VOID **)&Map);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Attempt = 0; Attempt < EXIT_ATTEMPTS; Attempt++) {
    Size   = MapSize;
    Status = gBS->GetMemoryMap (&Size, Map, &MapKey, &DescriptorSize, &DescriptorVersion);
    if (EFI_ERROR (Status)) {
      break;
    }

    Status = gBS->ExitBootServices (ImageHandle, MapKey);
    if (Status != EFI_INVALID_PARAMETER) {
      break;
    }
  }

  return Status;
}

EFI_STATUS
BootAndroid (
  IN EFI_HANDLE         ImageHandle,
  IN LINUX_BOOT_BUNDLE  *Bundle
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  LINUX_BOOT_LAYOUT          Layout;
  UINT8                      *Kernel;
  UINTN                      KernelPages;
  UINT32                     KernelSize;
  UINT8                      *Vendor;
  UINTN                      VendorPages;
  UINT8                      *VendorRamdisk;
  RAM_PARTITION_ENTRY        *Partitions;
  UINT32                     PartitionCount;
  QCOM_SCM_PROTOCOL          *Scm;
  QSEECOM_PROTOCOL           *Qseecom;
  VERIFIED_BOOT_PROTOCOL     *VerifiedBoot;
  UINT32                     OsVersion;
  UINT64                     Results[SCM_RESULTS];
  BOOLEAN                    VmEnabled;
  EFI_STATUS                 HypStatus;
  UINT64                     GuestBase;
  UINT64                     GuestSize;
  UINT8                      *Dtb;
  KM_ROOT                    KmRoot;
  EFI_STATUS                 Status;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadKernel (&Kernel, &KernelPages, &KernelSize, &OsVersion);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: kernel from %s: %r\n", BOOT_LABEL, Status);
    return Status;
  }

  Status = ReadVendorRamdisk (Bundle, &Vendor, &VendorPages, &VendorRamdisk);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: ramdisk from %s: %r\n", VENDOR_BOOT_LABEL, Status);
    goto FreeKernel;
  }

  Status = PlanLayout ((ARM64_IMAGE_HEADER *)(Kernel + BOOT_PAGE_SIZE), KernelSize, Bundle, &Layout);
  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mQcomScmGuid, NULL, (VOID **)&Scm);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mQseecomGuid, NULL, (VOID **)&Qseecom);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mVerifiedBootGuid, NULL, (VOID **)&VerifiedBoot);
  }

  if (!EFI_ERROR (Status)) {
    Status = GetRamPartitions (&Partitions, &PartitionCount);
  }

  if (EFI_ERROR (Status)) {
    Log ("linuxboot: layout, protocols or RAM partitions: %r\n", Status);
    goto FreeVendor;
  }

  VmEnabled = !EFI_ERROR (CallHyp (Scm, HYP_GET_BOOT_INFO, 0, 0, Results)) && (Results[1] != 0);
  PlaceImages (Kernel + BOOT_PAGE_SIZE, VendorRamdisk, Bundle, &Layout);
  BundleKmRoot (Bundle, &KmRoot);
  SetKeymasterRoot (Qseecom, VerifiedBoot, &KmRoot, OsVersion);
  WriteKaslrInfo ();
  HypStatus = CallHyp (Scm, HYP_RTIC_NOTIFY, HYP_RTIC_ARGS, Layout.KernelAddress, Results);
  Log ("linuxboot: VM %u, kernel base to hypervisor: %r\n", VmEnabled, HypStatus);
  StartUh (Partitions, PartitionCount, &GuestBase, &GuestSize);
  gBS->FreePool (Partitions);
  Dtb = (UINT8 *)(UINTN)Layout.DtbAddress + Bundle->UhGuestRegValue;
  WriteUnaligned64 ((UINT64 *)Dtb, SwapBytes64 (GuestBase));
  WriteUnaligned64 ((UINT64 *)(Dtb + sizeof (UINT64)), SwapBytes64 (GuestSize));
  Log ("linuxboot: normal booting event: %r\n", SignalNormalBooting ());
  Log (
    "linuxboot: kernel 0x%lx bytes at 0x%lx, dtb 0x%x at 0x%lx, initrd 0x%lx at 0x%lx, exiting boot services\n",
    Layout.KernelSize,
    Layout.KernelAddress,
    Bundle->DtbSize,
    Layout.DtbAddress,
    Layout.InitrdSize,
    Layout.InitrdAddress
    );

  Status = LeaveBootServices (ImageHandle);
  if (EFI_ERROR (Status)) {
    gRT->ResetSystem (EfiResetCold, Status, 0, NULL);
    CpuDeadLoop ();
  }

  if (VmEnabled) {
    CallSmc (HYP_DISABLE_UART, 0, 0, 0);
  }

  ArmDisableInterrupts ();
  ArmDisableAsynchronousAbort ();
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Layout.KernelAddress, (UINTN)Layout.KernelSize);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Layout.DtbAddress, Bundle->DtbSize);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Layout.InitrdAddress, (UINTN)Layout.InitrdSize);
  WriteBackInvalidateDataCacheRange (Image->ImageBase, (UINTN)Image->ImageSize);
  JumpToKernel (Layout.KernelAddress, Layout.DtbAddress);

FreeVendor:
  gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)Vendor, VendorPages);
FreeKernel:
  gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)Kernel, KernelPages);
  return Status;
}
