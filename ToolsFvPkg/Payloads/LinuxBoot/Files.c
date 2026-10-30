#include "LinuxBoot.h"

#define MAX_FILE_SIZE  SIZE_256MB
#define PACKED_SUFFIX  L".lzma"

STATIC EFI_GUID  mPartitionRecordGuid = PARTITION_RECORD_GUID;

STATIC
BOOLEAN
HasLabel (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *Label
  )
{
  EFI_FILE_SYSTEM_INFO  *Info;
  UINTN                 Size;
  BOOLEAN               Match;

  Size = 0;
  if ((Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, NULL) != EFI_BUFFER_TOO_SMALL) ||
      EFI_ERROR (gBS->AllocatePool (EfiLoaderData, Size, (VOID **)&Info)))
  {
    return FALSE;
  }

  Match = !EFI_ERROR (Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, Info)) &&
          (StrCmp (Info->VolumeLabel, Label) == 0);
  gBS->FreePool (Info);
  return Match;
}

EFI_STATUS
OpenFileSystem (
  IN  CONST CHAR16       *Partition,
  IN  CONST CHAR16       *Label OPTIONAL,
  OUT EFI_HANDLE         *Device OPTIONAL,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            Index;
  EFI_PARTITION_ENTRY              *Entry;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
  EFI_STATUS                       Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Root = NULL;
  for (Index = 0; (Index < Count) && (*Root == NULL); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mPartitionRecordGuid, (VOID **)&Entry)) ||
        (StrnCmp (Entry->PartitionName, Partition, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem)) ||
        EFI_ERROR (FileSystem->OpenVolume (FileSystem, Root)))
    {
      *Root = NULL;
    } else if ((Label != NULL) && !HasLabel (*Root, Label)) {
      (*Root)->Close (*Root);
      *Root = NULL;
    } else if (Device != NULL) {
      *Device = Handles[Index];
    }
  }

  gBS->FreePool (Handles);
  return (*Root != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

EFI_STATUS
ReadFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Buffer,
  OUT UINTN              *Size
  )
{
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  UINTN              Read;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, Name, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Info     = NULL;
  InfoSize = 0;
  Status   = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    Status = gBS->AllocatePool (EfiLoaderData, InfoSize, (VOID **)&Info);
    if (!EFI_ERROR (Status)) {
      Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
    }
  } else if (!EFI_ERROR (Status)) {
    Status = EFI_DEVICE_ERROR;
  }

  if (!EFI_ERROR (Status) && (Info->FileSize >= MAX_FILE_SIZE)) {
    Status = EFI_BAD_BUFFER_SIZE;
  }

  if (!EFI_ERROR (Status)) {
    *Size  = (UINTN)Info->FileSize;
    Status = gBS->AllocatePool (EfiLoaderData, *Size + 1, (VOID **)Buffer);
  }

  if (!EFI_ERROR (Status)) {
    Read   = *Size;
    Status = File->Read (File, &Read, *Buffer);
    if (!EFI_ERROR (Status) && (Read != *Size)) {
      Status = EFI_END_OF_FILE;
    }

    if (EFI_ERROR (Status)) {
      gBS->FreePool (*Buffer);
    } else {
      (*Buffer)[*Size] = 0;
    }
  }

  if (Info != NULL) {
    gBS->FreePool (Info);
  }

  File->Close (File);
  return Status;
}

BOOLEAN
HasFile (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CHAR16             *Name
  )
{
  EFI_FILE_PROTOCOL  *File;

  if (EFI_ERROR (Root->Open (Root, &File, Name, EFI_FILE_MODE_READ, 0))) {
    return FALSE;
  }

  File->Close (File);
  return TRUE;
}

STATIC
BOOLEAN
IsPacked (
  IN CHAR16  *Name
  )
{
  UINTN  Length;
  UINTN  Suffix;
  UINTN  Index;

  Length = StrLen (Name);
  Suffix = StrLen (PACKED_SUFFIX);
  if (Length <= Suffix) {
    return FALSE;
  }

  for (Index = 0; Index < Suffix; Index++) {
    if ((Name[Length - Suffix + Index] | 0x20) != PACKED_SUFFIX[Index]) {
      return FALSE;
    }
  }

  return TRUE;
}

EFI_STATUS
ReadKernelImage (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Kernel,
  OUT UINTN              *KernelSize,
  OUT UINTN              *PackedSize
  )
{
  UINT8       *Packed;
  UINT32      Size;
  EFI_STATUS  Status;

  *PackedSize = 0;
  if (!IsPacked (Name)) {
    return ReadFile (Root, Name, Kernel, KernelSize);
  }

  Status = ReadFile (Root, Name, &Packed, PackedSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status      = Unpack (Packed, *PackedSize, Kernel, &Size);
  *KernelSize = Size;
  gBS->FreePool (Packed);
  return Status;
}

EFI_STATUS
ReadDtb (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  )
{
  EFI_STATUS  Status;

  Status = ReadFile (Root, Name, Dtb, DtbSize);
  if (!EFI_ERROR (Status) &&
      ((*DtbSize < 8) || (SwapBytes32 (ReadUnaligned32 ((UINT32 *)*Dtb)) != FDT_MAGIC) ||
       (SwapBytes32 (ReadUnaligned32 ((UINT32 *)(*Dtb + 4))) > *DtbSize)))
  {
    gBS->FreePool (*Dtb);
    Status = EFI_COMPROMISED_DATA;
  }

  return Status;
}

EFI_STATUS
ReadCommandLine (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT CHAR8              **Text,
  OUT UINTN              *Length
  )
{
  UINT8       *Data;
  UINTN       Size;
  UINTN       Index;
  EFI_STATUS  Status;

  Status = ReadFile (Root, Name, &Data, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  while ((Size > 0) && (Data[Size - 1] <= ' ')) {
    Size--;
  }

  for (Index = 0; Index < Size; Index++) {
    if ((Data[Index] < ' ') || (Data[Index] > '~')) {
      gBS->FreePool (Data);
      return EFI_INVALID_PARAMETER;
    }
  }

  Data[Size] = '\0';
  *Text      = (CHAR8 *)Data;
  *Length    = Size;
  return EFI_SUCCESS;
}
