#include "LinuxBoot.h"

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

  ZeroMem (*Buffer, *UnpackedSize);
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
