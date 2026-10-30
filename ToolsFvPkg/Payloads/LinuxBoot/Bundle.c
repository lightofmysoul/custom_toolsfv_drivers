#include "LinuxBoot.h"

#define BUNDLE_SECTION    ".bundle"
#define BUNDLE_MAGIC      SIGNATURE_32 ('T', 'F', 'L', 'B')
#define BUNDLE_VERSION    5
#define MAX_DTB_SIZE      SIZE_2MB
#define LZMA_HEADER_SIZE  13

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

EFI_STATUS
Unpack (
  IN  CONST UINT8  *Data,
  IN  UINTN        Size,
  OUT UINT8        **Buffer,
  OUT UINT32       *UnpackedSize
  )
{
  UINT32      ScratchSize;
  VOID        *Scratch;
  EFI_STATUS  Status;

  if ((Size < LZMA_HEADER_SIZE) || (Size > MAX_UINT32)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Status = LzmaUefiDecompressGetInfo (Data, (UINT32)Size, UnpackedSize, &ScratchSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->AllocatePool (EfiLoaderData, *UnpackedSize, (VOID **)Buffer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->AllocatePool (EfiLoaderData, ScratchSize, &Scratch);
  if (!EFI_ERROR (Status)) {
    Status = LzmaUefiDecompress (Data, Size, *Buffer, Scratch);
    gBS->FreePool (Scratch);
  }

  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Buffer);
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
CheckBundle (
  IN LINUX_BOOT_BUNDLE  *Bundle,
  IN UINT32             BundleSize
  )
{
  UINT8  *Dtb;

  if ((BundleSize < sizeof (LINUX_BOOT_BUNDLE)) ||
      (Bundle->Magic != BUNDLE_MAGIC) || (Bundle->Version != BUNDLE_VERSION) ||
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

VOID
BundleKmRoot (
  IN  LINUX_BOOT_BUNDLE  *Bundle,
  OUT KM_ROOT            *Root
  )
{
  Root->SecurityPatch = Bundle->KmSecurityPatch;
  CopyMem (Root->RotDigest, Bundle->KmRotDigest, KM_DIGEST_SIZE);
  CopyMem (Root->KeyDigest, Bundle->KmKeyDigest, KM_DIGEST_SIZE);
  CopyMem (Root->Vbh, Bundle->KmVbh, KM_DIGEST_SIZE);
}

EFI_STATUS
LoadBundle (
  IN  EFI_HANDLE         ImageHandle,
  OUT LINUX_BOOT_BUNDLE  **Bundle,
  OUT UINT32             *BundleSize
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  UINT8                      *Packed;
  UINT32                     PackedSize;
  EFI_STATUS                 Status;

  Status = gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
  if (!EFI_ERROR (Status)) {
    Status = FindBundle (Image, &Packed, &PackedSize);
  }

  if (!EFI_ERROR (Status)) {
    Status = Unpack (Packed, PackedSize, (UINT8 **)Bundle, BundleSize);
  }

  if (!EFI_ERROR (Status)) {
    Status = CheckBundle (*Bundle, *BundleSize);
    if (EFI_ERROR (Status)) {
      gBS->FreePool (*Bundle);
    }
  }

  return Status;
}
