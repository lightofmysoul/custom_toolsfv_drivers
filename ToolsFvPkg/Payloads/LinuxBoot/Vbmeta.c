#include "LinuxBoot.h"

#define AVB_MAGIC         SIGNATURE_32 ('A', 'V', 'B', '0')
#define AVB_FOOTER_MAGIC  SIGNATURE_32 ('A', 'V', 'B', 'f')
#define AVB_HEADER_SIZE   256
#define AVB_FOOTER_SIZE   64
#define AVB_MAX_SIZE      SIZE_64KB
#define AVB_PROPERTY      0
#define AVB_CHAIN         4
#define AVB_CHAIN_NAME    76
#define MAX_CHAINS        8
#define MAX_LABEL         36
#define VBMETA_LABEL      L"vbmeta"
#define BOOT_PATCH        "com.android.build.boot.security_patch"
#define SYSTEM_VERSION    "com.android.build.system.os_version"
#define SYSTEM_PATCH      "com.android.build.system.security_patch"
#define VENDOR_PATCH      "com.android.build.vendor.security_patch"
#define PATCH_DATE_SIZE   10
#define BOOT_LABEL        L"boot"
#define BOOT_MAGIC        "ANDROID!"

typedef struct {
  UINT8     Magic[8];
  UINT32    KernelSize;
  UINT32    RamdiskSize;
  UINT32    OsVersion;
} BOOT_IMAGE_HEADER;

STATIC
UINT64
Be64 (
  IN CONST UINT8  *Data
  )
{
  return SwapBytes64 (ReadUnaligned64 ((CONST UINT64 *)Data));
}

STATIC
UINT32
Be32 (
  IN CONST UINT8  *Data
  )
{
  return SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)Data));
}

STATIC
EFI_STATUS
ReadRange (
  IN  EFI_BLOCK_IO_PROTOCOL  *BlockIo,
  IN  UINT64                 Offset,
  IN  UINTN                  Size,
  OUT UINT8                  **Buffer
  )
{
  UINT32                BlockSize;
  UINT64                First;
  UINT64                End;
  UINTN                 Pages;
  EFI_PHYSICAL_ADDRESS  Address;
  EFI_STATUS            Status;

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize == 0) || ((BlockSize & (BlockSize - 1)) != 0) || (BlockIo->Media->IoAlign > EFI_PAGE_SIZE) ||
      (Size == 0) || (Size > AVB_MAX_SIZE))
  {
    return EFI_UNSUPPORTED;
  }

  First = Offset & ~((UINT64)BlockSize - 1);
  End   = ALIGN_VALUE (Offset + Size, (UINT64)BlockSize);
  if ((Offset > MAX_UINT64 - Size) || (End > MultU64x32 (BlockIo->Media->LastBlock + 1, BlockSize))) {
    return EFI_END_OF_MEDIA;
  }

  Pages  = EFI_SIZE_TO_PAGES ((UINTN)(End - First));
  Status = gBS->AllocatePages (AllocateAnyPages, EfiLoaderData, Pages, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = BlockIo->ReadBlocks (
                      BlockIo,
                      BlockIo->Media->MediaId,
                      DivU64x32 (First, BlockSize),
                      (UINTN)(End - First),
                      (VOID *)(UINTN)Address
                      );
  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePool (EfiLoaderData, Size, (VOID **)Buffer);
  }

  if (!EFI_ERROR (Status)) {
    CopyMem (*Buffer, (UINT8 *)(UINTN)Address + (Offset - First), Size);
  }

  gBS->FreePages (Address, Pages);
  return Status;
}

STATIC
EFI_STATUS
VbmetaSize (
  IN  CONST UINT8  *Header,
  OUT UINTN        *Size
  )
{
  UINT64  Authentication;
  UINT64  Auxiliary;

  Authentication = Be64 (Header + 12);
  Auxiliary      = Be64 (Header + 20);
  if ((ReadUnaligned32 ((CONST UINT32 *)Header) != AVB_MAGIC) ||
      (Authentication > AVB_MAX_SIZE) || (Auxiliary > AVB_MAX_SIZE) ||
      (AVB_HEADER_SIZE + Authentication + Auxiliary > AVB_MAX_SIZE))
  {
    return EFI_COMPROMISED_DATA;
  }

  *Size = (UINTN)(AVB_HEADER_SIZE + Authentication + Auxiliary);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadVbmeta (
  IN  CONST CHAR16  *Label,
  OUT UINT8         **Vbmeta,
  OUT UINTN         *Size
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT8                  *Header;
  UINT8                  *Footer;
  UINT64                 PartitionSize;
  UINT64                 Offset;
  EFI_STATUS             Status;

  Status = OpenPartition (Label, &BlockIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Offset = 0;
  Status = ReadRange (BlockIo, 0, AVB_HEADER_SIZE, &Header);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (ReadUnaligned32 ((UINT32 *)Header) != AVB_MAGIC) {
    gBS->FreePool (Header);
    PartitionSize = MultU64x32 (BlockIo->Media->LastBlock + 1, BlockIo->Media->BlockSize);
    Status        = ReadRange (BlockIo, PartitionSize - AVB_FOOTER_SIZE, AVB_FOOTER_SIZE, &Footer);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Offset = Be64 (Footer + 20);
    if ((ReadUnaligned32 ((UINT32 *)Footer) != AVB_FOOTER_MAGIC) || (Offset > PartitionSize - AVB_HEADER_SIZE)) {
      Status = EFI_NOT_FOUND;
    }

    gBS->FreePool (Footer);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = ReadRange (BlockIo, Offset, AVB_HEADER_SIZE, &Header);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Status = VbmetaSize (Header, Size);
  gBS->FreePool (Header);
  if (!EFI_ERROR (Status)) {
    Status = ReadRange (BlockIo, Offset, *Size, Vbmeta);
  }

  return Status;
}

STATIC
BOOLEAN
ParseDate (
  IN  CONST UINT8  *Date,
  IN  UINT64       Size,
  OUT UINT32       *Year,
  OUT UINT32       *Month,
  OUT UINT32       *Day
  )
{
  UINTN  Index;

  if (Size != PATCH_DATE_SIZE) {
    return FALSE;
  }

  for (Index = 0; Index < PATCH_DATE_SIZE; Index++) {
    if ((Index == 4) || (Index == 7)) {
      if (Date[Index] != '-') {
        return FALSE;
      }
    } else if ((Date[Index] < '0') || (Date[Index] > '9')) {
      return FALSE;
    }
  }

  *Year  = (Date[0] - '0') * 1000 + (Date[1] - '0') * 100 + (Date[2] - '0') * 10 + (Date[3] - '0');
  *Month = (Date[5] - '0') * 10 + (Date[6] - '0');
  *Day   = (Date[8] - '0') * 10 + (Date[9] - '0');
  return (*Year >= 2000) && (*Month >= 1) && (*Month <= 12) && (*Day >= 1) && (*Day <= 31);
}

STATIC
UINT32
ParseVersion (
  IN CONST UINT8  *Text,
  IN UINT64       Size
  )
{
  UINT32  Parts[3];
  UINTN   Part;
  UINTN   Digits;
  UINT64  Index;

  ZeroMem (Parts, sizeof (Parts));
  Part   = 0;
  Digits = 0;
  for (Index = 0; Index < Size; Index++) {
    if ((Text[Index] == '.') && (Digits > 0) && (Part < 2)) {
      Part++;
      Digits = 0;
    } else if ((Text[Index] >= '0') && (Text[Index] <= '9') && (Digits < 2)) {
      Parts[Part] = Parts[Part] * 10 + (Text[Index] - '0');
      Digits++;
    } else {
      return 0;
    }
  }

  return (Digits > 0) ? (Parts[0] * 100 + Parts[1]) * 100 + Parts[2] : 0;
}

STATIC
BOOLEAN
IsProperty (
  IN CONST UINT8  *Name,
  IN UINT64       NameSize,
  IN CONST CHAR8  *Wanted
  )
{
  return (NameSize == AsciiStrLen (Wanted)) && (CompareMem (Name, Wanted, (UINTN)NameSize) == 0);
}

STATIC
VOID
ReadProperty (
  IN OUT KM_ROOT      *Root,
  IN     CONST UINT8  *Name,
  IN     UINT64       NameSize,
  IN     CONST UINT8  *Value,
  IN     UINT64       ValueSize
  )
{
  UINT32   Year;
  UINT32   Month;
  UINT32   Day;
  BOOLEAN  IsDate;

  IsDate = ParseDate (Value, ValueSize, &Year, &Month, &Day);
  if (IsProperty (Name, NameSize, BOOT_PATCH)) {
    Root->SecurityPatch = IsDate ? (16 * Year - 32000) | (Day << 11) | Month : 0;
  } else if (IsProperty (Name, NameSize, SYSTEM_VERSION)) {
    Root->OsVersion = ParseVersion (Value, ValueSize);
  } else if (IsProperty (Name, NameSize, SYSTEM_PATCH)) {
    Root->OsPatchLevel = IsDate ? Year * 100 + Month : 0;
  } else if (IsProperty (Name, NameSize, VENDOR_PATCH)) {
    Root->VendorPatchLevel = IsDate ? (Year * 100 + Month) * 100 + Day : 0;
  }
}

EFI_STATUS
ReadVerifiedBootRoot (
  OUT KM_ROOT  *Root
  )
{
  UINT8           *Top;
  UINTN           TopSize;
  UINT8           *Chained;
  UINTN           ChainedSize;
  CONST UINT8     *Auxiliary;
  CONST UINT8     *Descriptor;
  CONST UINT8     *Body;
  UINT64          AuxiliarySize;
  UINT64          KeyOffset;
  UINT64          KeySize;
  UINT64          Offset;
  UINT64          End;
  UINT64          Following;
  UINT64          NameSize;
  UINT64          ValueSize;
  UINT32          LabelSize;
  CHAR16          Labels[MAX_CHAINS][MAX_LABEL + 1];
  UINTN           LabelCount;
  UINTN           Index;
  SHA256_CONTEXT  Context;
  UINT8           Zero;
  EFI_STATUS      Status;

  ZeroMem (Root, sizeof (*Root));
  Status = ReadVbmeta (VBMETA_LABEL, &Top, &TopSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AuxiliarySize = Be64 (Top + 20);
  Auxiliary     = Top + TopSize - AuxiliarySize;
  KeyOffset     = Be64 (Top + 64);
  KeySize       = Be64 (Top + 72);
  Offset        = Be64 (Top + 96);
  End           = Offset + Be64 (Top + 104);
  if ((KeySize == 0) || (KeyOffset > AuxiliarySize) || (KeySize > AuxiliarySize - KeyOffset) ||
      (Offset > AuxiliarySize) || (End < Offset) || (End > AuxiliarySize))
  {
    gBS->FreePool (Top);
    return EFI_COMPROMISED_DATA;
  }

  Sha256Init (&Context);
  Sha256Update (&Context, Auxiliary + KeyOffset, (UINTN)KeySize);
  Sha256Final (&Context, Root->KeyDigest);
  Zero = 0;
  Sha256Init (&Context);
  Sha256Update (&Context, Auxiliary + KeyOffset, (UINTN)KeySize);
  Sha256Update (&Context, &Zero, sizeof (Zero));
  Sha256Final (&Context, Root->RotDigest);

  LabelCount = 0;
  while (End - Offset >= 16) {
    Descriptor = Auxiliary + Offset;
    Following  = Be64 (Descriptor + 8);
    if (Following > End - Offset - 16) {
      Status = EFI_COMPROMISED_DATA;
      break;
    }

    Body = Descriptor + 16;
    if ((Be64 (Descriptor) == AVB_PROPERTY) && (Following >= 18)) {
      NameSize  = Be64 (Body);
      ValueSize = Be64 (Body + 8);
      if ((NameSize < Following) && (ValueSize < Following) && (16 + NameSize + 1 + ValueSize + 1 <= Following)) {
        ReadProperty (Root, Body + 16, NameSize, Body + 16 + NameSize + 1, ValueSize);
      }
    } else if ((Be64 (Descriptor) == AVB_CHAIN) && (Following >= AVB_CHAIN_NAME)) {
      LabelSize = Be32 (Body + 4);
      if ((LabelSize == 0) || (LabelSize > MAX_LABEL) || (AVB_CHAIN_NAME + LabelSize > Following) ||
          (LabelCount == MAX_CHAINS))
      {
        Status = EFI_COMPROMISED_DATA;
        break;
      }

      for (Index = 0; Index < LabelSize; Index++) {
        Labels[LabelCount][Index] = Body[AVB_CHAIN_NAME + Index];
      }

      Labels[LabelCount++][LabelSize] = L'\0';
    }

    Offset += 16 + Following;
  }

  Sha256Init (&Context);
  Sha256Update (&Context, Top, TopSize);
  gBS->FreePool (Top);
  for (Index = 0; (Index < LabelCount) && !EFI_ERROR (Status); Index++) {
    Status = ReadVbmeta (Labels[Index], &Chained, &ChainedSize);
    if (!EFI_ERROR (Status)) {
      Sha256Update (&Context, Chained, ChainedSize);
      gBS->FreePool (Chained);
    }
  }

  Sha256Final (&Context, Root->Vbh);
  if (!EFI_ERROR (Status) && (Root->SecurityPatch == 0)) {
    Status = EFI_NOT_FOUND;
  }

  Log (
    "linuxboot: vbmeta: key %lu bytes, %u chained, patch 0x%x, levels %u,%u,%u, vbh %02x%02x%02x%02x...: %r\n",
    KeySize,
    (UINT32)LabelCount,
    Root->SecurityPatch,
    Root->OsVersion,
    Root->OsPatchLevel,
    Root->VendorPatchLevel,
    Root->Vbh[0],
    Root->Vbh[1],
    Root->Vbh[2],
    Root->Vbh[3],
    Status
    );
  return Status;
}

EFI_STATUS
ReadBootOsVersion (
  OUT UINT32  *OsVersion
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  BOOT_IMAGE_HEADER      *Header;
  EFI_STATUS             Status;

  Status = OpenPartition (BOOT_LABEL, &BlockIo);
  if (!EFI_ERROR (Status)) {
    Status = ReadRange (BlockIo, 0, sizeof (*Header), (UINT8 **)&Header);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (CompareMem (Header->Magic, BOOT_MAGIC, sizeof (Header->Magic)) == 0) {
    *OsVersion = Header->OsVersion;
  } else {
    Status = EFI_UNSUPPORTED;
  }

  gBS->FreePool (Header);
  return Status;
}
