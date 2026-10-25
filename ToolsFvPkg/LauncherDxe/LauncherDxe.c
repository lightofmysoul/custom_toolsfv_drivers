#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Guid/FileInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define RESET_REASON_PROTOCOL_GUID \
  { 0xA022155A, 0x4828, 0x4535, { 0xA4, 0x99, 0x11, 0xF1, 0x52, 0x40, 0xB9, 0x1B } }

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define RESET_REASON_REVISION  0x10002

#define LOGFS_LABEL       L"logfs"
#define LOG_NAME          L"toolsfv.log"
#define PAYLOAD_NAME      L"payload.efi"
#define CONSUMED_NAME     L"payload.ran"
#define MAX_PAYLOAD_SIZE  SIZE_4MB
#define MAX_EXIT_TEXT     SIZE_16KB

typedef struct _RESET_REASON_PROTOCOL RESET_REASON_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *RESET_REASON_GET)(
  IN     RESET_REASON_PROTOCOL  *This,
  OUT    UINT32                 *ResetReason,
  OUT    CHAR16                 *ResetReasonString OPTIONAL,
  IN OUT UINT32                 *ResetReasonStringSize OPTIONAL
  );

typedef
EFI_STATUS
(EFIAPI *RESET_REASON_CLEAR)(
  IN RESET_REASON_PROTOCOL  *This
  );

struct _RESET_REASON_PROTOCOL {
  UINT64                Revision;
  RESET_REASON_GET      GetResetReason;
  RESET_REASON_CLEAR    ClearResetReason;
};

STATIC EFI_GUID  mResetReasonProtocolGuid = RESET_REASON_PROTOCOL_GUID;
STATIC EFI_GUID  mPartitionRecordGuid     = PARTITION_RECORD_GUID;

STATIC
BOOLEAN
IsQuestReason (
  IN UINT32  Reason
  )
{
  return Reason == 0x41 || Reason == 0x42 || Reason == 0x43 || Reason == 0x45 || Reason == 0x47;
}

STATIC
EFI_STATUS
ClearQuestReason (
  OUT UINT32  *Before,
  OUT UINT32  *After
  )
{
  RESET_REASON_PROTOCOL  *ResetReason;
  EFI_STATUS             Status;

  Status = gBS->LocateProtocol (&mResetReasonProtocolGuid, NULL, (VOID **)&ResetReason);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((ResetReason->Revision < RESET_REASON_REVISION) || (ResetReason->GetResetReason == NULL) ||
      (ResetReason->ClearResetReason == NULL))
  {
    return EFI_UNSUPPORTED;
  }

  Status = ResetReason->GetResetReason (ResetReason, Before, NULL, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (!IsQuestReason (*Before)) {
    *After = *Before;
    return EFI_NOT_STARTED;
  }

  Status = ResetReason->ClearResetReason (ResetReason);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ResetReason->GetResetReason (ResetReason, After, NULL, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return *After == 0 ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
OpenLogfsRoot (
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            Index;
  EFI_HANDLE                       Logfs;
  EFI_PARTITION_ENTRY              *Entry;
  EFI_BLOCK_IO_PROTOCOL            *BlockIo;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_STATUS                       Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Logfs = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mPartitionRecordGuid, (VOID **)&Entry)) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
        BlockIo->Media->RemovableMedia ||
        (StrnCmp (Entry->PartitionName, LOGFS_LABEL, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    if (Logfs != NULL) {
      Logfs = NULL;
      break;
    }

    Logfs = Handles[Index];
  }

  gBS->FreePool (Handles);
  if (Logfs == NULL) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->HandleProtocol (Logfs, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return Fs->OpenVolume (Fs, Root);
}

STATIC
EFI_STATUS
AppendText (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR8        *Text,
  IN UINTN              Size
  )
{
  EFI_FILE_PROTOCOL  *File;
  UINTN              Written;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, LOG_NAME, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Written = Size;
  Status  = File->SetPosition (File, MAX_UINT64);
  if (!EFI_ERROR (Status)) {
    Status = File->Write (File, &Written, (VOID *)Text);
  }

  if (!EFI_ERROR (Status) && (Written != Size)) {
    Status = EFI_VOLUME_FULL;
  }

  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
  }

  File->Close (File);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
AppendLog (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR8        *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Line[256];
  UINTN    Length;

  VA_START (Marker, Format);
  Length = AsciiVSPrint (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  return AppendText (Root, Line, Length);
}

STATIC
EFI_STATUS
AppendExitText (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR16       *ExitData,
  IN UINTN              ExitDataSize
  )
{
  CHAR8       *Text;
  UINTN       Length;
  UINTN       Index;
  EFI_STATUS  Status;

  Length = 0;
  while ((Length < MIN (ExitDataSize / sizeof (CHAR16), MAX_EXIT_TEXT)) && (ExitData[Length] != 0)) {
    Length++;
  }

  Status = gBS->AllocatePool (EfiBootServicesData, Length + 2, (VOID **)&Text);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < Length; Index++) {
    if ((ExitData[Index] == L'\n') || (ExitData[Index] == L'\r') ||
        ((ExitData[Index] >= 0x20) && (ExitData[Index] < 0x7F)))
    {
      Text[Index] = (CHAR8)ExitData[Index];
    } else {
      Text[Index] = '?';
    }
  }

  Text[Length]     = '\r';
  Text[Length + 1] = '\n';
  Status           = AppendText (Root, Text, Length + 2);
  gBS->FreePool (Text);
  return Status;
}

STATIC
EFI_LOADED_IMAGE_PROTOCOL *
LoadedImageOf (
  IN EFI_HANDLE  Handle
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage))) {
    return NULL;
  }

  return LoadedImage;
}

STATIC
EFI_STATUS
GetFileInfo (
  IN  EFI_FILE_PROTOCOL  *File,
  OUT EFI_FILE_INFO      **Info
  )
{
  UINTN       Size;
  EFI_STATUS  Status;

  Size   = 0;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, NULL);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Status = gBS->AllocatePool (EfiBootServicesData, Size, (VOID **)Info);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, *Info);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Info);
  }

  return Status;
}

STATIC
EFI_STATUS
ReadPayload (
  IN  EFI_FILE_PROTOCOL  *File,
  IN  EFI_FILE_INFO      *Info,
  OUT VOID               **Payload,
  OUT UINTN              *PayloadSize
  )
{
  UINTN       Size;
  EFI_STATUS  Status;

  if (((Info->Attribute & EFI_FILE_DIRECTORY) != 0) || (Info->FileSize == 0) || (Info->FileSize > MAX_PAYLOAD_SIZE)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Size   = (UINTN)Info->FileSize;
  Status = gBS->AllocatePool (EfiBootServicesData, Size, Payload);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = File->Read (File, &Size, *Payload);
  if (!EFI_ERROR (Status) && (Size != Info->FileSize)) {
    Status = EFI_END_OF_FILE;
  }

  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Payload);
    return Status;
  }

  *PayloadSize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
RenameFile (
  IN EFI_FILE_PROTOCOL  *File,
  IN EFI_FILE_INFO      *Info,
  IN CONST CHAR16       *NewName
  )
{
  EFI_FILE_INFO  *NewInfo;
  UINTN          Size;
  EFI_STATUS     Status;

  Size   = SIZE_OF_EFI_FILE_INFO + StrSize (NewName);
  Status = gBS->AllocatePool (EfiBootServicesData, Size, (VOID **)&NewInfo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (NewInfo, Size);
  NewInfo->Size      = Size;
  NewInfo->FileSize  = Info->FileSize;
  NewInfo->Attribute = Info->Attribute;
  CopyMem (NewInfo->FileName, NewName, StrSize (NewName));
  Status = File->SetInfo (File, &gEfiFileInfoGuid, Size, NewInfo);
  gBS->FreePool (NewInfo);
  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
  }

  return Status;
}

STATIC
EFI_STATUS
ConsumePayload (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT VOID               **Payload,
  OUT UINTN              *PayloadSize
  )
{
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  EFI_STATUS         Status;

  *Payload = NULL;
  Status   = Root->Open (Root, &File, PAYLOAD_NAME, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (Status == EFI_NOT_FOUND) {
    return AppendLog (Root, "no %s\n", PAYLOAD_NAME);
  }

  if (EFI_ERROR (Status)) {
    AppendLog (Root, "%s: open failed (%r), not started\n", PAYLOAD_NAME, Status);
    return Status;
  }

  Status = GetFileInfo (File, &Info);
  if (EFI_ERROR (Status)) {
    File->Close (File);
    AppendLog (Root, "%s: GetInfo failed (%r), not started\n", PAYLOAD_NAME, Status);
    return Status;
  }

  Status = ReadPayload (File, Info, Payload, PayloadSize);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (Info);
    File->Close (File);
    AppendLog (Root, "%s: read failed (%r), not started\n", PAYLOAD_NAME, Status);
    return Status;
  }

  Status = RenameFile (File, Info, CONSUMED_NAME);
  gBS->FreePool (Info);
  File->Close (File);
  if (!EFI_ERROR (Status)) {
    Status = Root->Open (Root, &File, PAYLOAD_NAME, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status)) {
      File->Close (File);
    }

    Status = Status == EFI_NOT_FOUND ? EFI_SUCCESS : EFI_ABORTED;
  }

  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Payload);
    AppendLog (Root, "%s: rename to %s failed (%r), not started\n", PAYLOAD_NAME, CONSUMED_NAME, Status);
  }

  return Status;
}

STATIC
EFI_STATUS
LoadPayload (
  IN  EFI_HANDLE                 ImageHandle,
  IN  EFI_FILE_PROTOCOL          *Root,
  OUT EFI_HANDLE                 *PayloadHandle,
  OUT EFI_LOADED_IMAGE_PROTOCOL  **PayloadImage
  )
{
  VOID        *Payload;
  UINTN       PayloadSize;
  UINT32      Crc;
  EFI_STATUS  Status;

  *PayloadHandle = NULL;
  Status         = ConsumePayload (Root, &Payload, &PayloadSize);
  if (EFI_ERROR (Status) || (Payload == NULL)) {
    return Status;
  }

  Crc = 0;
  gBS->CalculateCrc32 (Payload, PayloadSize, &Crc);
  Status = AppendLog (
             Root,
             "%s: %lu bytes, crc32 0x%08x, renamed to %s\n",
             PAYLOAD_NAME,
             (UINT64)PayloadSize,
             Crc,
             CONSUMED_NAME
             );
  if (!EFI_ERROR (Status)) {
    Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Payload, PayloadSize, PayloadHandle);
    if (EFI_ERROR (Status)) {
      if ((Status == EFI_SECURITY_VIOLATION) && (*PayloadHandle != NULL)) {
        gBS->UnloadImage (*PayloadHandle);
      }

      *PayloadHandle = NULL;
      AppendLog (Root, "LoadImage failed (%r), not started\n", Status);
    }
  }

  gBS->FreePool (Payload);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *PayloadImage = LoadedImageOf (*PayloadHandle);
  if (*PayloadImage == NULL) {
    AppendLog (Root, "payload has no LoadedImage, not started\n");
    Status = EFI_NOT_FOUND;
  } else {
    Status = AppendLog (
               Root,
               "payload loaded at 0x%p, 0x%lx bytes, starting\n",
               (*PayloadImage)->ImageBase,
               (*PayloadImage)->ImageSize
               );
  }

  if (EFI_ERROR (Status)) {
    gBS->UnloadImage (*PayloadHandle);
    *PayloadHandle = NULL;
  }

  return Status;
}

STATIC
EFI_STATUS
LogExit (
  IN EFI_STATUS  ExitStatus,
  IN BOOLEAN     EntryRan,
  IN CHAR16      *ExitData,
  IN UINTN       ExitDataSize
  )
{
  EFI_FILE_PROTOCOL  *Root;
  EFI_STATUS         Status;

  Status = OpenLogfsRoot (&Root);
  if (!EFI_ERROR (Status)) {
    if (EntryRan) {
      Status = AppendLog (Root, "payload returned %r, exit data %lu bytes\n", ExitStatus, (UINT64)ExitDataSize);
    } else {
      Status = AppendLog (Root, "StartImage failed (%r) before the entry point, payload unloaded\n", ExitStatus);
    }

    if (!EFI_ERROR (Status) && (ExitData != NULL) && (ExitDataSize != 0)) {
      Status = AppendExitText (Root, ExitData, ExitDataSize);
    }

    Root->Close (Root);
  }

  if (ExitData != NULL) {
    gBS->FreePool (ExitData);
  }

  return Status;
}

EFI_STATUS
EFIAPI
LauncherDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_FILE_PROTOCOL          *Root;
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  EFI_LOADED_IMAGE_PROTOCOL  *PayloadImage;
  EFI_HANDLE                 PayloadHandle;
  EFI_STATUS                 ClearStatus;
  EFI_STATUS                 Status;
  UINT32                     Before;
  UINT32                     After;
  BOOLEAN                    EntryRan;
  CHAR16                     *ExitData;
  UINTN                      ExitDataSize;

  Before      = MAX_UINT32;
  After       = MAX_UINT32;
  ClearStatus = ClearQuestReason (&Before, &After);
  if (EFI_ERROR (ClearStatus) && (ClearStatus != EFI_NOT_STARTED)) {
    return ClearStatus;
  }

  Status = OpenLogfsRoot (&Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  PayloadHandle = NULL;
  LoadedImage   = LoadedImageOf (ImageHandle);
  Status        = AppendLog (
                    Root,
                    "toolsfv launcher: image 0x%p, reset reason 0x%x -> 0x%x (%r)\n",
                    LoadedImage != NULL ? LoadedImage->ImageBase : NULL,
                    Before,
                    After,
                    ClearStatus
                    );
  if (!EFI_ERROR (Status) && (ClearStatus == EFI_SUCCESS)) {
    Status = LoadPayload (ImageHandle, Root, &PayloadHandle, &PayloadImage);
  }

  Root->Close (Root);
  if (PayloadHandle == NULL) {
    return Status;
  }

  ExitData     = NULL;
  ExitDataSize = 0;
  Status       = gBS->StartImage (PayloadHandle, &ExitDataSize, &ExitData);
  EntryRan     = !EFI_ERROR (Status) || (LoadedImageOf (PayloadHandle) != PayloadImage);
  if (!EntryRan) {
    gBS->UnloadImage (PayloadHandle);
  }

  return LogExit (Status, EntryRan, ExitData, ExitDataSize);
}
