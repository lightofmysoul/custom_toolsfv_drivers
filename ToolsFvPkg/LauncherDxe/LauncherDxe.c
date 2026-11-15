#include <PiDxe.h>
#include <Uefi/UefiGpt.h>
#include <Guid/FileInfo.h>
#include <Guid/HobList.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/HobLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define RESET_REASON_PROTOCOL_GUID \
  { 0xA022155A, 0x4828, 0x4535, { 0xA4, 0x99, 0x11, 0xF1, 0x52, 0x40, 0xB9, 0x1B } }

#define PMIC_PWRON_PROTOCOL_GUID \
  { 0x9BA45B66, 0xEFA4, 0x441C, { 0xA3, 0xE4, 0xED, 0x22, 0x24, 0x78, 0x6B, 0xE2 } }

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define INFO_BLK_HOB_GUID \
  { 0x90A49AFD, 0x422F, 0x08AE, { 0x96, 0x11, 0xE7, 0x88, 0xD3, 0x80, 0x48, 0x45 } }

#define SHLIB_HOB_GUID \
  { 0xBEDAEABC, 0x5E70, 0x4D66, { 0x97, 0x33, 0x21, 0x3D, 0x07, 0x2B, 0x9D, 0x04 } }

#define RESET_REASON_REVISION  0x10002
#define RESET_REASON_REG       3
#define RESET_REASON_MASK      0xFE
#define NO_REASON              MAX_UINT32
#define REASON_LINE            "[QUEST] Current Reset Reason Value : 0x"

#define KEY_SAMPLES    5
#define KEY_SAMPLE_US  20000
#define KEY_VOLUP      BIT0
#define KEY_VOLDOWN    BIT1
#define KEY_POWER      BIT7
#define OUR_KEYS       (KEY_VOLDOWN | KEY_POWER)

#define QUEST_PARAM_NAME  L"quest_param"
#define QUEST_PARAM_SIZE  0x1E8
#define QUEST_VERSION     0x00
#define QUEST_STEP        0x28
#define QUEST_HLOS        0x30
#define QUEST_QUEFI       0x34
#define QUEST_SUEFI       0x38
#define QUEST_DDRSCAN     0x3C
#define QUEST_IMPORT      0xE8
#define QUEST_BOOTS       3

#define LOGFS_LABEL       L"logfs"
#define MISC_LABEL        L"misc"
#define BCB_COMMAND_SIZE  32
#define PAYLOAD_NAME      L"payload.efi"
#define MAX_PAYLOAD_SIZE  SIZE_4MB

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

typedef
EFI_STATUS
(EFIAPI *PMIC_SET_SPARE_REG)(
  IN UINT32  PmicDeviceIndex,
  IN UINT32  SpareReg,
  IN UINT8   Value,
  IN UINT8   Mask
  );

typedef struct {
  UINT64                Revision;
  VOID                  *Reserved08[4];
  PMIC_SET_SPARE_REG    SetSpareReg;
} PMIC_PWRON_PROTOCOL;

typedef struct {
  UINT8     Reserved[0x38];
  CHAR8     *LogBuffer;
  UINT64    LogBufferSize;
} INFO_BLK;

typedef struct {
  UINT32        Version;
  VOID          *InstallLib;
  EFI_STATUS    (EFIAPI *LoadLib)(CONST CHAR8 *Name, UINT32 Version, VOID **Interface);
} SHLIB_LOADER;

typedef struct {
  UINT32    Version;
  VOID      *Initialize;
  UINTN     (EFIAPI *Write)(UINT8 *Buffer, UINTN Size, UINT32 Flags);
} SERIAL_PORT_LIB;

STATIC EFI_GUID  mResetReasonProtocolGuid = RESET_REASON_PROTOCOL_GUID;
STATIC EFI_GUID  mPmicPwrOnProtocolGuid   = PMIC_PWRON_PROTOCOL_GUID;
STATIC EFI_GUID  mPartitionRecordGuid     = PARTITION_RECORD_GUID;
STATIC EFI_GUID  mInfoBlkHobGuid          = INFO_BLK_HOB_GUID;
STATIC EFI_GUID  mShLibHobGuid            = SHLIB_HOB_GUID;

STATIC SERIAL_PORT_LIB  *mSerialPort;

STATIC
VOID *
FindHobPointer (
  IN CONST EFI_GUID  *Guid
  )
{
  EFI_PEI_HOB_POINTERS  Hob;
  UINTN                 Index;

  Hob.Raw = NULL;
  for (Index = 0; Index < gST->NumberOfTableEntries; Index++) {
    if (CompareGuid (&gST->ConfigurationTable[Index].VendorGuid, &gEfiHobListGuid)) {
      Hob.Raw = gST->ConfigurationTable[Index].VendorTable;
    }
  }

  for ( ; (Hob.Raw != NULL) && !END_OF_HOB_LIST (Hob); Hob.Raw = GET_NEXT_HOB (Hob)) {
    if ((GET_HOB_TYPE (Hob) == EFI_HOB_TYPE_GUID_EXTENSION) && CompareGuid (&Hob.Guid->Name, Guid) &&
        (Hob.Header->HobLength >= sizeof (EFI_HOB_GUID_TYPE) + sizeof (VOID *)))
    {
      return *(VOID **)GET_GUID_HOB_DATA (Hob.Guid);
    }
  }

  return NULL;
}

STATIC
VOID
InitializeLog (
  VOID
  )
{
  SHLIB_LOADER     *Loader;
  SERIAL_PORT_LIB  *SerialPort;
  EFI_STATUS       Status;

  mSerialPort = NULL;
  SerialPort  = NULL;
  Loader      = FindHobPointer (&mShLibHobGuid);
  if ((Loader != NULL) && (Loader->LoadLib != NULL)) {
    Status = Loader->LoadLib ("SerialPort Lib", 0, (VOID **)&SerialPort);
    if (!EFI_ERROR (Status) && (SerialPort != NULL) && (SerialPort->Write != NULL)) {
      mSerialPort = SerialPort;
    }
  }
}

STATIC
VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Line[192];
  UINTN    Length;

  if (mSerialPort == NULL) {
    return;
  }

  VA_START (Marker, Format);
  Length = AsciiVSPrint (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  // ConOut no longer mirrors text into the RAM log on AZJ2.
  mSerialPort->Write ((UINT8 *)Line, Length, 0);
}

STATIC
UINT64
Counter (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (Value));
  return Value;
}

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
WriteBackReason (
  IN UINT32  Reason
  )
{
  PMIC_PWRON_PROTOCOL  *PwrOn;
  EFI_STATUS           Status;

  Status = gBS->LocateProtocol (&mPmicPwrOnProtocolGuid, NULL, (VOID **)&PwrOn);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (PwrOn->SetSpareReg == NULL) {
    return EFI_UNSUPPORTED;
  }

  return PwrOn->SetSpareReg (0, RESET_REASON_REG, (UINT8)(Reason << 1), RESET_REASON_MASK);
}

STATIC
VOID
GiveBack (
  IN UINT32  Reason
  )
{
  if ((Reason == NO_REASON) || (Reason == 0) || (Reason > (RESET_REASON_MASK >> 1)) || IsQuestReason (Reason)) {
    return;
  }

  Log ("toolsfv: reset reason 0x%x written back (%r)\n", Reason, WriteBackReason (Reason));
}

STATIC
EFI_STATUS
ReadKeyMask (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input,
  OUT UINT16                             *Keys
  )
{
  EFI_KEY_DATA  Key;
  EFI_STATUS    Status;

  *Keys = 0;
  ZeroMem (&Key, sizeof (Key));
  Status = Input->ReadKeyStrokeEx (Input, &Key);
  if (Status == EFI_NOT_READY) {
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Keys = Key.Key.ScanCode;
  return Input->Reset (Input, FALSE);
}

STATIC
EFI_STATUS
ReadKeys (
  IN  EFI_HANDLE  ImageHandle,
  OUT UINT16      *Keys
  )
{
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input;
  UINT16                             Sample;
  UINTN                              Index;
  EFI_STATUS                         Status;

  *Keys  = 0;
  Status = gBS->OpenProtocol (
                  gST->ConsoleInHandle,
                  &gEfiSimpleTextInputExProtocolGuid,
                  (VOID **)&Input,
                  ImageHandle,
                  NULL,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; (Index < KEY_SAMPLES) && !EFI_ERROR (Status); Index++) {
    Status = ReadKeyMask (Input, &Sample);
    *Keys |= Sample;
    gBS->Stall (KEY_SAMPLE_US);
  }

  Input->Reset (Input, FALSE);
  gBS->CloseProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, ImageHandle, NULL);
  return Status;
}

STATIC
EFI_HANDLE
FindPartition (
  IN CONST CHAR16  *Label,
  IN EFI_GUID      *Protocol
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_HANDLE             Found;
  EFI_PARTITION_ENTRY    *Entry;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles))) {
    return NULL;
  }

  Found = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mPartitionRecordGuid, (VOID **)&Entry)) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) ||
        BlockIo->Media->RemovableMedia ||
        (StrnCmp (Entry->PartitionName, Label, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    if (Found != NULL) {
      Found = NULL;
      break;
    }

    Found = Handles[Index];
  }

  gBS->FreePool (Handles);
  return Found;
}

STATIC
EFI_STATUS
ReadMiscCommand (
  OUT CHAR8  *Command
  )
{
  EFI_HANDLE             Misc;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_PHYSICAL_ADDRESS   Block;
  UINTN                  Pages;
  UINT8                  *Data;
  UINTN                  Index;
  EFI_STATUS             Status;

  Command[0] = '\0';
  Misc       = FindPartition (MISC_LABEL, &gEfiBlockIoProtocolGuid);
  if (Misc == NULL) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->HandleProtocol (Misc, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((BlockIo->Media->BlockSize < BCB_COMMAND_SIZE) || (BlockIo->Media->BlockSize > SIZE_64KB)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Pages  = EFI_SIZE_TO_PAGES (BlockIo->Media->BlockSize);
  Status = gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, Pages, &Block);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Data   = (UINT8 *)(UINTN)Block;
  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, BlockIo->Media->BlockSize, Data);
  if (!EFI_ERROR (Status)) {
    for (Index = 0; (Index < BCB_COMMAND_SIZE) && (Data[Index] != 0) && (Data[Index] != 0xFF); Index++) {
      Command[Index] = ((Data[Index] >= 0x20) && (Data[Index] < 0x7F)) ? (CHAR8)Data[Index] : '?';
    }

    Command[Index] = '\0';
  }

  gBS->FreePages (Block, Pages);
  return Status;
}

STATIC
BOOLEAN
FindLast (
  IN  CONST CHAR8  *Buffer,
  IN  UINTN        Start,
  IN  UINTN        End,
  IN  CONST CHAR8  *Needle,
  OUT UINTN        *Offset
  )
{
  UINTN  Length;
  UINTN  Cursor;

  Length = AsciiStrLen (Needle);
  for (Cursor = End; Cursor >= Start + Length; Cursor--) {
    if ((Buffer[Cursor - Length] == Needle[0]) && (CompareMem (Buffer + Cursor - Length, Needle, Length) == 0)) {
      *Offset = Cursor - Length;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
UINT32
ReasonBeforeQuest (
  IN CONST CHAR8  *Marker
  )
{
  INFO_BLK  *InfoBlk;
  UINT32    Reason;
  UINTN     MarkerAt;
  UINTN     Line;
  UINTN     Index;
  UINTN     Digits;
  UINT8     Digit;

  InfoBlk = FindHobPointer (&mInfoBlkHobGuid);
  if ((InfoBlk == NULL) || (InfoBlk->LogBuffer == NULL) || (InfoBlk->LogBufferSize == 0) ||
      !FindLast (InfoBlk->LogBuffer, 0, InfoBlk->LogBufferSize, Marker, &MarkerAt) ||
      (!FindLast (InfoBlk->LogBuffer, 0, MarkerAt, REASON_LINE, &Line) &&
       !FindLast (InfoBlk->LogBuffer, MarkerAt, InfoBlk->LogBufferSize, REASON_LINE, &Line)))
  {
    return NO_REASON;
  }

  Reason = 0;
  Digits = 0;
  for (Index = Line + AsciiStrLen (REASON_LINE); (Index < InfoBlk->LogBufferSize) && (Digits <= 8); Index++) {
    Digit = InfoBlk->LogBuffer[Index];
    if ((Digit >= '0') && (Digit <= '9')) {
      Reason = Reason * 16 + Digit - '0';
    } else if ((Digit >= 'A') && (Digit <= 'F')) {
      Reason = Reason * 16 + Digit - 'A' + 10;
    } else if ((Digit >= 'a') && (Digit <= 'f')) {
      Reason = Reason * 16 + Digit - 'a' + 10;
    } else {
      break;
    }

    Digits++;
  }

  return ((Digits == 0) || (Digits > 8) || (Index >= InfoBlk->LogBufferSize)) ? NO_REASON : Reason;
}

STATIC
EFI_STATUS
OpenLogfsRoot (
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  EFI_HANDLE                       Logfs;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_STATUS                       Status;

  Logfs = FindPartition (LOGFS_LABEL, &gEfiSimpleFileSystemProtocolGuid);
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
ReadPayloadFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT VOID               **Payload,
  OUT UINTN              *PayloadSize
  )
{
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  EFI_STATUS         Status;

  *Payload = NULL;
  Status   = Root->Open (Root, &File, PAYLOAD_NAME, EFI_FILE_MODE_READ, 0);
  if (Status == EFI_NOT_FOUND) {
    Log ("toolsfv: no %s\n", PAYLOAD_NAME);
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status)) {
    Log ("toolsfv: %s: open failed (%r), not started\n", PAYLOAD_NAME, Status);
    return Status;
  }

  Status = GetFileInfo (File, &Info);
  if (EFI_ERROR (Status)) {
    File->Close (File);
    Log ("toolsfv: %s: GetInfo failed (%r), not started\n", PAYLOAD_NAME, Status);
    return Status;
  }

  Status = ReadPayload (File, Info, Payload, PayloadSize);
  gBS->FreePool (Info);
  File->Close (File);
  if (EFI_ERROR (Status)) {
    *Payload = NULL;
    Log ("toolsfv: %s: read failed (%r), not started\n", PAYLOAD_NAME, Status);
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
  Status         = ReadPayloadFile (Root, &Payload, &PayloadSize);
  if (EFI_ERROR (Status) || (Payload == NULL)) {
    return Status;
  }

  Crc = 0;
  gBS->CalculateCrc32 (Payload, PayloadSize, &Crc);
  Log ("toolsfv: %s: %lu bytes, crc32 0x%08x\n", PAYLOAD_NAME, (UINT64)PayloadSize, Crc);
  Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Payload, PayloadSize, PayloadHandle);
  gBS->FreePool (Payload);
  if (EFI_ERROR (Status)) {
    if ((Status == EFI_SECURITY_VIOLATION) && (*PayloadHandle != NULL)) {
      gBS->UnloadImage (*PayloadHandle);
    }

    *PayloadHandle = NULL;
    Log ("toolsfv: LoadImage failed (%r), not started\n", Status);
    return Status;
  }

  *PayloadImage = LoadedImageOf (*PayloadHandle);
  if (*PayloadImage == NULL) {
    gBS->UnloadImage (*PayloadHandle);
    *PayloadHandle = NULL;
    Log ("toolsfv: payload has no LoadedImage, not started\n");
    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

STATIC
UINT32
Field (
  IN CONST UINT8  *Data,
  IN UINTN        Offset
  )
{
  return ReadUnaligned32 ((CONST UINT32 *)(Data + Offset));
}

STATIC
EFI_STATUS
ReadQuestParam (
  IN  EFI_FILE_PROTOCOL  *File,
  OUT UINT8              *Data
  )
{
  UINTN       Size;
  EFI_STATUS  Status;

  Size   = QUEST_PARAM_SIZE;
  Status = File->Read (File, &Size, Data);
  if (!EFI_ERROR (Status) && (Size != QUEST_PARAM_SIZE)) {
    Status = EFI_END_OF_FILE;
  }

  return Status;
}

STATIC
EFI_STATUS
RearmQuest (
  IN EFI_FILE_PROTOCOL  *Root
  )
{
  EFI_FILE_PROTOCOL  *File;
  UINT8              Data[QUEST_PARAM_SIZE];
  UINT8              Check[QUEST_PARAM_SIZE];
  UINT32             Boots;
  UINTN              Size;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, QUEST_PARAM_NAME, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadQuestParam (File, Data);
  if (!EFI_ERROR (Status) &&
      ((Field (Data, QUEST_VERSION) != 1) || (Field (Data, QUEST_STEP) != 3) || (Field (Data, QUEST_HLOS) != 0) ||
       (Field (Data, QUEST_SUEFI) != 0) || (Field (Data, QUEST_DDRSCAN) != 0) || (Field (Data, QUEST_IMPORT) != 0)))
  {
    Status = EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    Boots  = QUEST_BOOTS;
    Size   = sizeof (Boots);
    Status = File->SetPosition (File, QUEST_QUEFI);
    if (!EFI_ERROR (Status)) {
      Status = File->Write (File, &Size, &Boots);
    }

    if (!EFI_ERROR (Status) && (Size != sizeof (Boots))) {
      Status = EFI_DEVICE_ERROR;
    }

    if (!EFI_ERROR (Status)) {
      Status = File->Flush (File);
    }
  }

  File->Close (File);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &File, QUEST_PARAM_NAME, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadQuestParam (File, Check);
  File->Close (File);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  WriteUnaligned32 ((UINT32 *)(Data + QUEST_QUEFI), QUEST_BOOTS);
  return CompareMem (Data, Check, QUEST_PARAM_SIZE) == 0 ? EFI_SUCCESS : EFI_VOLUME_CORRUPTED;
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
  EFI_STATUS                 Status;
  EFI_STATUS                 KeyStatus;
  EFI_STATUS                 MiscStatus;
  UINT32                     Before;
  UINT32                     After;
  UINT32                     Reason;
  UINT16                     Keys;
  CHAR8                      Marker[32];
  CHAR8                      Command[BCB_COMMAND_SIZE + 1];
  CHAR16                     *ExitData;
  UINTN                      ExitDataSize;

  Before      = MAX_UINT32;
  After       = MAX_UINT32;
  Status      = ClearQuestReason (&Before, &After);
  InitializeLog ();
  LoadedImage = LoadedImageOf (ImageHandle);
  AsciiSPrint (Marker, sizeof (Marker), "counter 0x%lx", Counter ());
  Log (
    "toolsfv: launcher at 0x%p, %a, reset reason 0x%x -> 0x%x (%r)\n",
    LoadedImage != NULL ? LoadedImage->ImageBase : NULL,
    Marker,
    Before,
    After,
    Status
    );
  if (Status == EFI_NOT_STARTED) {
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  KeyStatus  = ReadKeys (ImageHandle, &Keys);
  Reason     = ReasonBeforeQuest (Marker);
  MiscStatus = ReadMiscCommand (Command);
  Log (
    "toolsfv: keys 0x%02x (%r), misc command \"%a\" (%r), reset reason before quest 0x%x\n",
    Keys,
    KeyStatus,
    Command,
    MiscStatus,
    Reason
    );
  if (EFI_ERROR (KeyStatus) || EFI_ERROR (MiscStatus) || (Command[0] != '\0') ||
      (((Keys & (KEY_VOLUP | KEY_VOLDOWN)) != 0) && (Keys != OUR_KEYS)))
  {
    Log ("toolsfv: cancelled, not started\n");
    GiveBack (Reason);
    return EFI_SUCCESS;
  }

  Status = OpenLogfsRoot (&Root);
  if (EFI_ERROR (Status)) {
    Log ("toolsfv: logfs: open failed (%r), not started\n", Status);
    GiveBack (Reason);
    return Status;
  }

  Status = LoadPayload (ImageHandle, Root, &PayloadHandle, &PayloadImage);
  if (PayloadHandle == NULL) {
    Root->Close (Root);
    GiveBack (Reason);
    return Status;
  }

  Log ("toolsfv: %s re-armed for %u quest boots (%r)\n", QUEST_PARAM_NAME, QUEST_BOOTS, RearmQuest (Root));
  Root->Close (Root);
  Log (
    "toolsfv: payload loaded at 0x%p, 0x%lx bytes, starting\n",
    PayloadImage->ImageBase,
    PayloadImage->ImageSize
    );

  ExitData     = NULL;
  ExitDataSize = 0;
  Status       = gBS->StartImage (PayloadHandle, &ExitDataSize, &ExitData);
  if (EFI_ERROR (Status) && (LoadedImageOf (PayloadHandle) == PayloadImage)) {
    gBS->UnloadImage (PayloadHandle);
    Log ("toolsfv: StartImage failed (%r) before the entry point, payload unloaded\n", Status);
  } else {
    Log ("toolsfv: payload returned %r\n", Status);
  }

  if (ExitData != NULL) {
    gBS->FreePool (ExitData);
  }

  GiveBack (Reason);
  return EFI_SUCCESS;
}
