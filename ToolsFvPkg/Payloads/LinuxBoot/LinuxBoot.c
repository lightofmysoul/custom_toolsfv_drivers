#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <IndustryStandard/PeImage.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define QCOM_TOKEN_SPACE_GUID \
  { 0x882F8C2B, 0x9646, 0x435F, { 0x8D, 0xE5, 0xF2, 0x08, 0xFF, 0x80, 0xC1, 0xBD } }

#define RAM_PARTITION_PROTOCOL_GUID \
  { 0x5172FFB5, 0x4253, 0x7D51, { 0xC6, 0x41, 0xA7, 0x01, 0xF9, 0x73, 0x10, 0x3C } }

#define QCOM_SCM_PROTOCOL_GUID \
  { 0x77ED108D, 0x8524, 0x4B8B, { 0x9D, 0x2E, 0x34, 0x98, 0x7A, 0xEC, 0xB9, 0xC1 } }

#define NORMAL_BOOTING_EVENT_GUID \
  { 0x7AB77467, 0x16CC, 0x4B13, { 0xA9, 0x83, 0x38, 0xD1, 0xE3, 0x07, 0x2D, 0xA1 } }

#define BOOT_LABEL          L"boot"
#define BOOT_MAGIC          "ANDROID!"
#define BOOT_PAGE_SIZE      SIZE_4KB
#define VENDOR_BOOT_LABEL   L"vendor_boot"
#define VENDOR_BOOT_MAGIC   "VNDRBOOT"
#define BUNDLE_SECTION      ".bundle"
#define BUNDLE_MAGIC        SIGNATURE_32 ('T', 'F', 'L', 'B')
#define BUNDLE_VERSION      3
#define ARM64_IMAGE_MAGIC   SIGNATURE_32 ('A', 'R', 'M', 0x64)
#define ARM64_IMAGE_BE      BIT0
#define FDT_MAGIC           0xD00DFEED
#define MAX_DTB_SIZE        SIZE_2MB
#define LZMA_HEADER_SIZE    13
#define EXIT_ATTEMPTS       8
#define UH_APP              0xC300C000
#define UH_INIT             0
#define UH_ADD_RAM          2
#define UH_GUEST_REGION     4
#define UH_GUEST_BASE       0xB1000000
#define SEC_KASLR_INFO      0xB01FF000
#define SEC_KASLR_MAGIC     0xCDEFCDEF
#define SCM_PARAMETERS      10
#define SCM_RESULTS         4
#define HYP_GET_BOOT_INFO   0x02000609
#define HYP_RTIC_NOTIFY     0x02001901
#define HYP_RTIC_ARGS       0x43
#define HYP_DISABLE_UART    0x86000000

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
  UINT32    Magic;
  UINT32    Version;
  UINT32    DtbOffset;
  UINT32    DtbSize;
  UINT32    InitrdOffset;
  UINT32    InitrdSize;
  UINT32    InitrdStartValue;
  UINT32    InitrdEndValue;
  UINT32    UhGuestRegValue;
  UINT32    VendorRamdiskSize;
  UINT32    VendorRamdiskCrc32;
} LINUX_BOOT_BUNDLE;

typedef struct {
  UINT64    Base;
  UINT64    AvailableLength;
} RAM_PARTITION_ENTRY;

typedef struct _RAM_PARTITION_PROTOCOL RAM_PARTITION_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *RAM_PARTITION_GET)(
  IN     RAM_PARTITION_PROTOCOL  *This,
  OUT    RAM_PARTITION_ENTRY     *Partitions,
  IN OUT UINT32                  *Count
  );

struct _RAM_PARTITION_PROTOCOL {
  UINT64               Revision;
  VOID                 *GetRamPartitionVersion;
  VOID                 *GetHighestBankBit;
  RAM_PARTITION_GET    GetRamPartitions;
};

typedef struct _QCOM_SCM_PROTOCOL QCOM_SCM_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *QCOM_SCM_SIP_SYS_CALL)(
  IN  QCOM_SCM_PROTOCOL  *This,
  IN  UINT32             SmcId,
  IN  UINT32             ParamId,
  IN  UINT64             *Parameters,
  OUT UINT64             *Results
  );

struct _QCOM_SCM_PROTOCOL {
  UINT64                   Revision;
  VOID                     *ScmSysCall;
  VOID                     *ScmFastCall2;
  VOID                     *ScmGetVersion;
  VOID                     *ScmRegisterCallback;
  VOID                     *ScmSendCommand;
  VOID                     *ScmExitBootServicesHandler;
  QCOM_SCM_SIP_SYS_CALL    ScmSipSysCall;
};

typedef struct {
  UINT64    KernelAddress;
  UINT64    KernelSize;
  UINT64    DtbAddress;
  UINT64    InitrdAddress;
  UINT64    InitrdSize;
} LINUX_BOOT_LAYOUT;

RETURN_STATUS
EFIAPI
LzmaUefiDecompressGetInfo (
  IN  CONST VOID  *Source,
  IN  UINT32      SourceSize,
  OUT UINT32      *DestinationSize,
  OUT UINT32      *ScratchSize
  );

RETURN_STATUS
EFIAPI
LzmaUefiDecompress (
  IN CONST VOID  *Source,
  IN UINTN       SourceSize,
  IN OUT VOID    *Destination,
  IN OUT VOID    *Scratch
  );

STATIC EFI_GUID  mPartitionRecordGuid = PARTITION_RECORD_GUID;
STATIC EFI_GUID  mQcomTokenSpaceGuid  = QCOM_TOKEN_SPACE_GUID;
STATIC EFI_GUID  mRamPartitionGuid    = RAM_PARTITION_PROTOCOL_GUID;
STATIC EFI_GUID  mQcomScmGuid         = QCOM_SCM_PROTOCOL_GUID;
STATIC EFI_GUID  mNormalBootingGuid   = NORMAL_BOOTING_EVENT_GUID;

STATIC
VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Line[160];

  if (gST->ConOut == NULL) {
    return;
  }

  VA_START (Marker, Format);
  UnicodeVSPrintAsciiFormat (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  gST->ConOut->OutputString (gST->ConOut, Line);
}

STATIC
UINT64
CurrentEl (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (Value));
  return (Value >> 2) & 3;
}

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
UINT64
CallSmc (
  IN UINT64  Function,
  IN UINT64  Arg1,
  IN UINT64  Arg2,
  IN UINT64  Arg3
  )
{
  register UINT64  X0 __asm__ ("x0") = Function;
  register UINT64  X1 __asm__ ("x1") = Arg1;
  register UINT64  X2 __asm__ ("x2") = Arg2;
  register UINT64  X3 __asm__ ("x3") = Arg3;
  register UINT64  X4 __asm__ ("x4") = 0;
  register UINT64  X5 __asm__ ("x5") = 0;

  __asm__ volatile (
    "dsb sy\n"
    "smc #0\n"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3), "+r" (X4), "+r" (X5)
    :
    : "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );
  return X0;
}

STATIC
EFI_STATUS
GetRamPartitions (
  OUT RAM_PARTITION_ENTRY  **Partitions,
  OUT UINT32               *Count
  )
{
  RAM_PARTITION_PROTOCOL  *RamPartition;
  EFI_STATUS              Status;

  Status = gBS->LocateProtocol (&mRamPartitionGuid, NULL, (VOID **)&RamPartition);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Count = 0;
  Status = RamPartition->GetRamPartitions (RamPartition, NULL, Count);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (*Count == 0)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  Status = gBS->AllocatePool (EfiLoaderData, *Count * sizeof (**Partitions), (VOID **)Partitions);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = RamPartition->GetRamPartitions (RamPartition, *Partitions, Count);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Partitions);
  }

  return Status;
}

STATIC
VOID
StartUh (
  IN  RAM_PARTITION_ENTRY  *Partitions,
  IN  UINT32               Count,
  OUT UINT64               *GuestBase,
  OUT UINT64               *GuestSize
  )
{
  UINT32  Index;
  UINT64  Init;
  UINT64  AddRam;
  UINT64  Guest;

  Init   = CallSmc (UH_APP, UH_INIT, 0, 0);
  AddRam = 0;
  for (Index = 0; Index < Count; Index++) {
    AddRam |= CallSmc (UH_APP, UH_ADD_RAM, Partitions[Index].Base, Partitions[Index].AvailableLength);
  }

  *GuestBase = UH_GUEST_BASE;
  *GuestSize = 0;
  Guest      = CallSmc (UH_APP, UH_GUEST_REGION, (UINT64)(UINTN)GuestBase, (UINT64)(UINTN)GuestSize);
  Log (
    "linuxboot: uH init 0x%lx, %u RAM partitions 0x%lx, guest region 0x%lx: 0x%lx+0x%lx\n",
    Init,
    Count,
    AddRam,
    Guest,
    *GuestBase,
    *GuestSize
    );
}

STATIC
EFI_STATUS
CallHyp (
  IN  QCOM_SCM_PROTOCOL  *Scm,
  IN  UINT32             SmcId,
  IN  UINT32             ParamId,
  IN  UINT64             Arg0,
  OUT UINT64             *Results
  )
{
  UINT64  Parameters[SCM_PARAMETERS];

  ZeroMem (Parameters, sizeof (Parameters));
  ZeroMem (Results, SCM_RESULTS * sizeof (*Results));
  Parameters[0] = Arg0;
  return Scm->ScmSipSysCall (Scm, SmcId, ParamId, Parameters, Results);
}

STATIC
VOID
WriteKaslrInfo (
  VOID
  )
{
  UINT32  *Info;

  Info = (UINT32 *)(UINTN)SEC_KASLR_INFO;
  ZeroMem (Info, SIZE_4KB);
  Info[0] = SEC_KASLR_MAGIC;
  WriteBackInvalidateDataCacheRange (Info, SIZE_4KB);
}

STATIC
VOID
EFIAPI
IgnoreEvent (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
}

STATIC
EFI_STATUS
SignalNormalBooting (
  VOID
  )
{
  EFI_EVENT   Event;
  EFI_STATUS  Status;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, IgnoreEvent, NULL, &mNormalBootingGuid, &Event);
  if (!EFI_ERROR (Status)) {
    gBS->SignalEvent (Event);
    gBS->CloseEvent (Event);
  }

  return Status;
}

STATIC
EFI_STATUS
FindBundle (
  IN  EFI_LOADED_IMAGE_PROTOCOL  *Image,
  OUT UINT8                      **Data,
  OUT UINT32                     *Size
  )
{
  EFI_IMAGE_DOS_HEADER      *Dos;
  EFI_IMAGE_NT_HEADERS64    *Nt;
  EFI_IMAGE_SECTION_HEADER  *Section;
  UINTN                     Index;

  Dos     = Image->ImageBase;
  Nt      = (EFI_IMAGE_NT_HEADERS64 *)((UINT8 *)Image->ImageBase + Dos->e_lfanew);
  Section = (EFI_IMAGE_SECTION_HEADER *)((UINT8 *)&Nt->OptionalHeader + Nt->FileHeader.SizeOfOptionalHeader);
  for (Index = 0; Index < Nt->FileHeader.NumberOfSections; Index++, Section++) {
    if ((CompareMem (Section->Name, BUNDLE_SECTION, sizeof (BUNDLE_SECTION)) == 0) &&
        (Section->Misc.VirtualSize >= LZMA_HEADER_SIZE) &&
        ((UINT64)Section->VirtualAddress + Section->Misc.VirtualSize <= Image->ImageSize))
    {
      *Data = (UINT8 *)Image->ImageBase + Section->VirtualAddress;
      *Size = Section->Misc.VirtualSize;
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
UnpackBundle (
  IN  UINT8              *Data,
  IN  UINT32             Size,
  OUT LINUX_BOOT_BUNDLE  **Bundle,
  OUT UINT32             *BundleSize
  )
{
  UINT32      ScratchSize;
  VOID        *Scratch;
  EFI_STATUS  Status;

  Status = LzmaUefiDecompressGetInfo (Data, Size, BundleSize, &ScratchSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (*BundleSize < sizeof (LINUX_BOOT_BUNDLE)) {
    return EFI_COMPROMISED_DATA;
  }

  Status = gBS->AllocatePool (EfiLoaderData, *BundleSize, (VOID **)Bundle);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->AllocatePool (EfiLoaderData, ScratchSize, &Scratch);
  if (!EFI_ERROR (Status)) {
    Status = LzmaUefiDecompress (Data, Size, *Bundle, Scratch);
    gBS->FreePool (Scratch);
  }

  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Bundle);
  }

  return Status;
}

STATIC
EFI_STATUS
CheckBundle (
  IN LINUX_BOOT_BUNDLE  *Bundle,
  IN UINT32             BundleSize
  )
{
  UINT8  *Dtb;

  if ((Bundle->Magic != BUNDLE_MAGIC) || (Bundle->Version != BUNDLE_VERSION) ||
      ((UINT64)Bundle->DtbOffset + Bundle->DtbSize > BundleSize) ||
      ((UINT64)Bundle->InitrdOffset + Bundle->InitrdSize > BundleSize) ||
      (Bundle->DtbSize > MAX_DTB_SIZE) || (Bundle->InitrdSize == 0) ||
      ((UINT64)Bundle->InitrdStartValue + sizeof (UINT64) > Bundle->DtbSize) ||
      ((UINT64)Bundle->InitrdEndValue + sizeof (UINT64) > Bundle->DtbSize) ||
      ((UINT64)Bundle->UhGuestRegValue + 2 * sizeof (UINT64) > Bundle->DtbSize) ||
      ((Bundle->InitrdSize & 3) != 0) || (Bundle->VendorRamdiskSize == 0))
  {
    return EFI_COMPROMISED_DATA;
  }

  Dtb = (UINT8 *)Bundle + Bundle->DtbOffset;
  if ((Bundle->DtbSize < 8) || (SwapBytes32 (ReadUnaligned32 ((UINT32 *)Dtb)) != FDT_MAGIC) ||
      (SwapBytes32 (ReadUnaligned32 ((UINT32 *)(Dtb + 4))) != Bundle->DtbSize))
  {
    return EFI_COMPROMISED_DATA;
  }

  return EFI_SUCCESS;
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

STATIC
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
  OUT UINT32  *KernelSize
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
  if ((CompareMem (Header.Magic, BOOT_MAGIC, sizeof (Header.Magic)) != 0) || (Header.HeaderVersion < 3) ||
      (*KernelSize < sizeof (ARM64_IMAGE_HEADER)))
  {
    return EFI_UNSUPPORTED;
  }

  return ReadBlocks (BlockIo, (UINT64)BOOT_PAGE_SIZE + *KernelSize, Buffer, Pages);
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
EFIAPI
LinuxBootEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  LINUX_BOOT_BUNDLE          *Bundle;
  LINUX_BOOT_LAYOUT          Layout;
  UINT8                      *Packed;
  UINT32                     PackedSize;
  UINT32                     BundleSize;
  UINT8                      *Kernel;
  UINTN                      KernelPages;
  UINT32                     KernelSize;
  UINT8                      *Vendor;
  UINTN                      VendorPages;
  UINT8                      *VendorRamdisk;
  RAM_PARTITION_ENTRY        *Partitions;
  UINT32                     PartitionCount;
  QCOM_SCM_PROTOCOL          *Scm;
  UINT64                     Results[SCM_RESULTS];
  BOOLEAN                    VmEnabled;
  EFI_STATUS                 HypStatus;
  UINT64                     GuestBase;
  UINT64                     GuestSize;
  UINT8                      *Dtb;
  EFI_STATUS                 Status;

  if (CurrentEl () != 1) {
    Log ("linuxboot: not at EL1, not booting\n");
    return EFI_UNSUPPORTED;
  }

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
  if (!EFI_ERROR (Status)) {
    Status = FindBundle (Image, &Packed, &PackedSize);
  }

  if (!EFI_ERROR (Status)) {
    Status = UnpackBundle (Packed, PackedSize, &Bundle, &BundleSize);
  }

  if (EFI_ERROR (Status)) {
    Log ("linuxboot: bundle: %r\n", Status);
    return Status;
  }

  Status = CheckBundle (Bundle, BundleSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: bundle: %r\n", Status);
    goto FreeBundle;
  }

  Status = ReadKernel (&Kernel, &KernelPages, &KernelSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: kernel from %s: %r\n", BOOT_LABEL, Status);
    goto FreeBundle;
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
    Status = GetRamPartitions (&Partitions, &PartitionCount);
  }

  if (EFI_ERROR (Status)) {
    Log ("linuxboot: layout, SCM or RAM partitions: %r\n", Status);
    goto FreeVendor;
  }

  VmEnabled = !EFI_ERROR (CallHyp (Scm, HYP_GET_BOOT_INFO, 0, 0, Results)) && (Results[1] != 0);
  PlaceImages (Kernel + BOOT_PAGE_SIZE, VendorRamdisk, Bundle, &Layout);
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
FreeBundle:
  gBS->FreePool (Bundle);
  return Status;
}
