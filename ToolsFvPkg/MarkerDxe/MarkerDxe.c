#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Library/BaseLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define RESET_REASON_PROTOCOL_GUID \
  { 0xA022155A, 0x4828, 0x4535, { 0xA4, 0x99, 0x11, 0xF1, 0x52, 0x40, 0xB9, 0x1B } }

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define RESET_REASON_REVISION  0x10002

#define LOGFS_LABEL  L"logfs"
#define MARKER_PATH  L"toolsfv_marker.txt"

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
AppendMarker (
  IN CHAR8  *Line
  )
{
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  UINTN              Size;
  EFI_STATUS         Status;

  Status = OpenLogfsRoot (&Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &File, MARKER_PATH, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size   = AsciiStrLen (Line);
  Status = File->SetPosition (File, MAX_UINT64);
  if (!EFI_ERROR (Status)) {
    Status = File->Write (File, &Size, Line);
  }

  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
  }

  File->Close (File);
  return Status;
}

EFI_STATUS
EFIAPI
MarkerDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *LoadedImage;
  EFI_STATUS                 ClearStatus;
  UINT32                     Before;
  UINT32                     After;
  CHAR8                      Line[128];

  Before      = MAX_UINT32;
  After       = MAX_UINT32;
  ClearStatus = ClearQuestReason (&Before, &After);
  if (EFI_ERROR (ClearStatus) && (ClearStatus != EFI_NOT_STARTED)) {
    return ClearStatus;
  }

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage))) {
    LoadedImage = NULL;
  }

  AsciiSPrint (
    Line,
    sizeof (Line),
    "toolsfv marker: image 0x%p, reset reason 0x%x -> 0x%x (%r)\n",
    LoadedImage != NULL ? LoadedImage->ImageBase : NULL,
    Before,
    After,
    ClearStatus
    );
  return AppendMarker (Line);
}
