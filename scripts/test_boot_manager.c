#define _GNU_SOURCE
#include <dirent.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#undef NULL

#include "Files.c"
#include "Sha256.c"
#include "Vbmeta.c"
#include "BootManager.c"
#include "Hacks.c"
#include "DeviceTree.c"
#include "Overlay.c"
#include "OverlayFixup.c"

#define MAX_BOOTS   8
#define MAX_PARTS   4
#define LOG_SIZE    65536
#define BLOCK_SIZE  4096
#define FAT_PATH    260

EFI_GUID  gEfiBlockIoProtocolGuid          = EFI_BLOCK_IO_PROTOCOL_GUID;
EFI_GUID  gEfiSimpleFileSystemProtocolGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
EFI_GUID  gEfiFileInfoGuid                 = EFI_FILE_INFO_ID;
EFI_GUID  gEfiFileSystemInfoGuid           = EFI_FILE_SYSTEM_INFO_ID;
EFI_GUID  gEfiLoadedImageProtocolGuid      = EFI_LOADED_IMAGE_PROTOCOL_GUID;
EFI_GUID  gEfiEndOfDxeEventGroupGuid       = EFI_END_OF_DXE_EVENT_GROUP_GUID;

typedef struct {
  EFI_FILE_PROTOCOL    Protocol;
  char                 Path[2048];
  DIR                  *Dir;
  FILE                 *Stream;
} FAKE_FILE;

typedef struct {
  EFI_BLOCK_IO_PROTOCOL    Protocol;
  EFI_BLOCK_IO_MEDIA       Media;
  const char               *Label;
  const char               *Path;
} FAKE_PART;

typedef struct {
  EFI_DEVICE_PATH_PROTOCOL    Header;
  EFI_HANDLE                  Device;
  CHAR16                      Name[MAX_PATH];
} FAKE_DEVICE_PATH;

typedef struct {
  char       Kernel[64];
  char       CommandLine[MAX_COMMAND_LINE];
  UINT8      Initrd[64];
  UINTN      InitrdSize;
  char       Dtb[16];
  char       Compatible[32];
  char       Path[64];
  BOOLEAN    HasKmRoot;
} BOOT_RECORD;

STATIC EFI_BOOT_SERVICES     mFakeBootServices;
EFI_BOOT_SERVICES            *gBS = &mFakeBootServices;
STATIC EFI_RUNTIME_SERVICES  mFakeRuntimeServices;
EFI_RUNTIME_SERVICES         *gRT = &mFakeRuntimeServices;
EFI_SYSTEM_TABLE             *gST;

STATIC char         mRoot[512];
STATIC const char   *mLabel = "XRBOOT";
STATIC BOOLEAN      mDeleteFails;
STATIC long         mPools;
STATIC long         mPages;
STATIC long         mFiles;
STATIC char         mLog[LOG_SIZE];
STATIC size_t       mLogUsed;
STATIC BOOT_RECORD  mBoots[MAX_BOOTS];
STATIC int          mBootCount;
STATIC EFI_STATUS   mBootResult;
STATIC jmp_buf      mStarted;
STATIC int          mEfiStarts;
STATIC EFI_HANDLE   mEfiDevice;
STATIC char         mEfiPath[MAX_PATH];
STATIC char         mEfiOptions[MAX_COMMAND_LINE];
STATIC EFI_LOADED_IMAGE_PROTOCOL  mEfiImage;
STATIC int          mEndOfDxeSignals;
STATIC BOOLEAN      mBootSendsRoot;
STATIC BOOLEAN      mRootSent;
STATIC BOOLEAN      mMenuKeys;
STATIC int          mMenuRuns;
STATIC EFI_STATUS   mMenuResult;
STATIC UINTN        mMenuChoice;
STATIC UINTN        mMenuSelected;
STATIC UINTN        mMenuCount;
STATIC BOOLEAN      mMenuTimesOut;
STATIC char         mMenuItems[MAX_ENTRIES + 1][MAX_MENU_LABEL];
STATIC FAKE_PART    mParts[MAX_PARTS];
STATIC int          mPartCount;
STATIC const char   *mPanelText;
STATIC UINT32       mFakeRevision;
STATIC EFI_STATUS   mFakeBoardStatus;
STATIC HYP_OVERLAY  mFakeHyp[MAX_HYP_OVERLAYS];
STATIC UINTN        mFakeHypCount;
STATIC EFI_STATUS   mFakeHypStatus;
STATIC INT32        mFakeCcicActive;
STATIC EFI_TPL      mFakeTpl = TPL_APPLICATION;
STATIC int          mFailures;

#define CHECK(Condition, ...)  do { if (!(Condition)) { mFailures++; printf ("FAIL %s:%d: ", __FILE__, __LINE__); printf (__VA_ARGS__); printf ("\n"); } } while (0)

UINTN EFIAPI AsciiStrLen (CONST CHAR8 *String) { return strlen (String); }
INTN EFIAPI AsciiStrCmp (CONST CHAR8 *First, CONST CHAR8 *Second) { return strcmp (First, Second); }
INTN EFIAPI AsciiStriCmp (CONST CHAR8 *First, CONST CHAR8 *Second) { return strcasecmp (First, Second); }
INTN EFIAPI AsciiStrnCmp (CONST CHAR8 *First, CONST CHAR8 *Second, UINTN Length) { return strncmp (First, Second, Length); }
UINTN EFIAPI AsciiStrnLenS (CONST CHAR8 *String, UINTN MaxSize) { return strnlen (String, MaxSize); }
VOID * EFIAPI CopyMem (VOID *Destination, CONST VOID *Source, UINTN Length) { return memmove (Destination, Source, Length); }
VOID * EFIAPI ZeroMem (VOID *Buffer, UINTN Length) { return memset (Buffer, 0, Length); }
INTN EFIAPI CompareMem (CONST VOID *First, CONST VOID *Second, UINTN Length) { return memcmp (First, Second, Length); }
UINT32 EFIAPI SwapBytes32 (UINT32 Value) { return __builtin_bswap32 (Value); }
UINT64 EFIAPI SwapBytes64 (UINT64 Value) { return __builtin_bswap64 (Value); }
UINT32 EFIAPI ReadUnaligned32 (CONST VOID *Buffer) { UINT32 Value; memcpy (&Value, Buffer, sizeof (Value)); return Value; }
UINT64 EFIAPI ReadUnaligned64 (CONST VOID *Buffer) { UINT64 Value; memcpy (&Value, Buffer, sizeof (Value)); return Value; }
UINT32 EFIAPI WriteUnaligned32 (VOID *Buffer, UINT32 Value) { memcpy (Buffer, &Value, sizeof (Value)); return Value; }
UINT64 EFIAPI WriteUnaligned64 (VOID *Buffer, UINT64 Value) { memcpy (Buffer, &Value, sizeof (Value)); return Value; }
UINT64 EFIAPI MultU64x32 (UINT64 Multiplicand, UINT32 Multiplier) { return Multiplicand * Multiplier; }
UINT64 EFIAPI DivU64x32 (UINT64 Dividend, UINT32 Divisor) { return Dividend / Divisor; }

UINTN
EFIAPI
StrLen (
  CONST CHAR16  *String
  )
{
  UINTN  Length;

  for (Length = 0; String[Length] != 0; Length++) {
  }

  return Length;
}

INTN
EFIAPI
StrCmp (
  CONST CHAR16  *First,
  CONST CHAR16  *Second
  )
{
  while ((*First != 0) && (*First == *Second)) {
    First++;
    Second++;
  }

  return (INTN)*First - (INTN)*Second;
}

INTN
EFIAPI
StrnCmp (
  CONST CHAR16  *First,
  CONST CHAR16  *Second,
  UINTN         Length
  )
{
  for ( ; Length > 0; Length--, First++, Second++) {
    if ((*First != *Second) || (*First == 0)) {
      return (INTN)*First - (INTN)*Second;
    }
  }

  return 0;
}

RETURN_STATUS
EFIAPI
StrCpyS (
  CHAR16        *Destination,
  UINTN         Size,
  CONST CHAR16  *Source
  )
{
  if (StrLen (Source) >= Size) {
    return RETURN_BUFFER_TOO_SMALL;
  }

  memcpy (Destination, Source, (StrLen (Source) + 1) * sizeof (CHAR16));
  return RETURN_SUCCESS;
}

RETURN_STATUS
EFIAPI
AsciiStrCpyS (
  CHAR8        *Destination,
  UINTN        Size,
  CONST CHAR8  *Source
  )
{
  if (strlen (Source) >= Size) {
    return RETURN_BUFFER_TOO_SMALL;
  }

  strcpy (Destination, Source);
  return RETURN_SUCCESS;
}

RETURN_STATUS
EFIAPI
AsciiStrToUnicodeStrS (
  CONST CHAR8  *Source,
  CHAR16       *Destination,
  UINTN        Size
  )
{
  UINTN  Index;

  for (Index = 0; Source[Index] != '\0'; Index++) {
    if (Index + 1 >= Size) {
      return RETURN_BUFFER_TOO_SMALL;
    }

    Destination[Index] = (CHAR16)Source[Index];
  }

  Destination[Index] = 0;
  return RETURN_SUCCESS;
}

STATIC
void
Narrow (
  const CHAR16  *Wide,
  char          *Out,
  size_t        Size
  )
{
  size_t  Index;

  for (Index = 0; (Index + 1 < Size) && (Wide[Index] != 0); Index++) {
    Out[Index] = (char)Wide[Index];
  }

  Out[Index] = '\0';
}

UINTN
EFIAPI
UnicodeSPrint (
  CHAR16        *Buffer,
  UINTN         Size,
  CONST CHAR16  *Format,
  ...
  )
{
  va_list       Marker;
  UINTN         Used;
  UINTN         Max;
  CONST CHAR16  *Text;

  Max  = Size / sizeof (CHAR16);
  Used = 0;
  va_start (Marker, Format);
  for ( ; (*Format != 0) && (Used + 1 < Max); Format++) {
    if ((Format[0] == L'%') && (Format[1] == L's')) {
      for (Text = va_arg (Marker, CONST CHAR16 *); (*Text != 0) && (Used + 1 < Max); Text++) {
        Buffer[Used++] = *Text;
      }

      Format++;
    } else {
      Buffer[Used++] = *Format;
    }
  }

  va_end (Marker);
  Buffer[Used] = 0;
  return Used;
}

UINTN
EFIAPI
AsciiSPrint (
  CHAR8        *Buffer,
  UINTN        Size,
  CONST CHAR8  *Format,
  ...
  )
{
  va_list      Marker;
  UINTN        Used;
  CONST CHAR8  *Text;
  char         Number[16];

  Used = 0;
  va_start (Marker, Format);
  for ( ; (*Format != 0) && (Used + 1 < Size); Format++) {
    if ((Format[0] == '%') && (Format[1] == 'a')) {
      for (Text = va_arg (Marker, CONST CHAR8 *); (*Text != 0) && (Used + 1 < Size); Text++) {
        Buffer[Used++] = *Text;
      }

      Format++;
    } else if ((Format[0] == '%') && ((Format[1] == 'u') || (Format[1] == 'd'))) {
      snprintf (Number, sizeof (Number), (Format[1] == 'u') ? "%u" : "%d", va_arg (Marker, int));
      for (Text = Number; (*Text != 0) && (Used + 1 < Size); Text++) {
        Buffer[Used++] = *Text;
      }

      Format++;
    } else {
      Buffer[Used++] = *Format;
    }
  }

  va_end (Marker);
  Buffer[Used] = 0;
  return Used;
}

STATIC
const char *
StatusName (
  EFI_STATUS  Status
  )
{
  static char  Other[32];

  switch (Status) {
    case EFI_SUCCESS: return "Success";
    case EFI_NOT_FOUND: return "Not Found";
    case EFI_DEVICE_ERROR: return "Device Error";
    case EFI_INVALID_PARAMETER: return "Invalid Parameter";
    case EFI_UNSUPPORTED: return "Unsupported";
    case EFI_ACCESS_DENIED: return "Access Denied";
    case EFI_COMPROMISED_DATA: return "Compromised Data";
    case EFI_LOAD_ERROR: return "Load Error";
    case EFI_BAD_BUFFER_SIZE: return "Bad Buffer Size";
    case EFI_BUFFER_TOO_SMALL: return "Buffer Too Small";
    case EFI_WARN_DELETE_FAILURE: return "Warning Delete Failure";
  }

  snprintf (Other, sizeof (Other), "0x%llx", (unsigned long long)Status);
  return Other;
}

VOID
EFIAPI
Log (
  CONST CHAR8  *Format,
  ...
  )
{
  va_list  Marker;
  char     Spec[16];
  char     Text[512];
  size_t   Length;
  size_t   First;
  int      Long;
  char     Conversion;

  First = mLogUsed;
  va_start (Marker, Format);
  while (*Format != '\0') {
    if (*Format != '%') {
      if (mLogUsed + 1 < LOG_SIZE) {
        mLog[mLogUsed++] = *Format;
      }

      Format++;
      continue;
    }

    Format++;
    Length         = 0;
    Spec[Length++] = '%';
    while ((*Format >= '0') && (*Format <= '9') && (Length < 8)) {
      Spec[Length++] = *Format++;
    }

    for (Long = 0; *Format == 'l'; Format++) {
      Long = 1;
    }

    Conversion = *Format++;
    switch (Conversion) {
      case 'a':
        snprintf (Text, sizeof (Text), "%s", va_arg (Marker, const char *));
        break;
      case 's':
        Narrow (va_arg (Marker, const CHAR16 *), Text, sizeof (Text));
        break;
      case 'r':
        snprintf (Text, sizeof (Text), "%s", StatusName (va_arg (Marker, EFI_STATUS)));
        break;
      case 'p':
        snprintf (Text, sizeof (Text), "%p", va_arg (Marker, void *));
        break;
      case 'u':
      case 'x':
      case 'd':
        Spec[Length++] = 'l';
        Spec[Length++] = 'l';
        Spec[Length++] = Conversion;
        Spec[Length]   = '\0';
        if (Conversion == 'd') {
          snprintf (Text, sizeof (Text), Spec, Long ? va_arg (Marker, long long) : (long long)va_arg (Marker, int));
        } else {
          snprintf (Text, sizeof (Text), Spec, Long ? va_arg (Marker, unsigned long long) : (unsigned long long)va_arg (Marker, unsigned int));
        }

        break;
      default:
        snprintf (Text, sizeof (Text), "?");
        break;
    }

    Length = strlen (Text);
    if (mLogUsed + Length < LOG_SIZE) {
      memcpy (mLog + mLogUsed, Text, Length);
      mLogUsed += Length;
    }
  }

  va_end (Marker);
  mLog[mLogUsed] = '\0';
  if (getenv ("VERBOSE") != NULL) {
    fputs (mLog + First, stdout);
  }
}

VOID
StartFileLog (
  VOID
  )
{
}

EFI_STATUS
Unpack (
  IN  CONST UINT8  *Data,
  IN  UINTN        Size,
  OUT UINT8        **Buffer,
  OUT UINT32       *UnpackedSize
  )
{
  EFI_STATUS  Status;

  Status = gBS->AllocatePool (EfiLoaderData, Size + 9, (VOID **)Buffer);
  if (!EFI_ERROR (Status)) {
    memcpy (*Buffer, "unpacked:", 9);
    memcpy (*Buffer + 9, Data, Size);
    *UnpackedSize = (UINT32)Size + 9;
  }

  return Status;
}

BOOLEAN
RootOfTrustSent (
  VOID
  )
{
  return mRootSent;
}

BOOLEAN
MenuKeysHeld (
  VOID
  )
{
  return mMenuKeys;
}

EFI_STATUS
RunMenu (
  IN  CONST CHAR8  **Items,
  IN  UINTN        Count,
  IN  UINTN        Selected,
  IN  BOOLEAN      TimesOut,
  OUT UINTN        *Choice
  )
{
  UINTN  Index;

  mMenuRuns++;
  mMenuCount    = Count;
  mMenuSelected = Selected;
  mMenuTimesOut = TimesOut;
  for (Index = 0; (Index < Count) && (Index < ARRAY_SIZE (mMenuItems)); Index++) {
    snprintf (mMenuItems[Index], sizeof (mMenuItems[Index]), "%s", Items[Index]);
  }

  *Choice = mMenuChoice;
  return mMenuResult;
}

STATIC BOOLEAN  mFilePathFails;

EFI_DEVICE_PATH_PROTOCOL *
EFIAPI
FileDevicePath (
  IN EFI_HANDLE    Device OPTIONAL,
  IN CONST CHAR16  *FileName
  )
{
  FAKE_DEVICE_PATH  *Path;

  if (mFilePathFails || EFI_ERROR (gBS->AllocatePool (EfiBootServicesData, sizeof (*Path), (VOID **)&Path))) {
    return NULL;
  }

  memset (Path, 0, sizeof (*Path));
  Path->Device = Device;
  StrCpyS (Path->Name, MAX_PATH, FileName);
  return &Path->Header;
}

STATIC
EFI_STATUS
EFIAPI
FakeGetVariable (
  IN     CHAR16    *Name,
  IN     EFI_GUID  *Guid,
  OUT    UINT32    *Attributes OPTIONAL,
  IN OUT UINTN     *DataSize,
  OUT    VOID      *Data OPTIONAL
  )
{
  EFI_GUID  Expected = QCOM_TOKEN_SPACE_GUID;
  UINTN     Size;

  if ((mPanelText == NULL) || (StrCmp (Name, L"DisplayPanelConfiguration") != 0) || (memcmp (Guid, &Expected, sizeof (Expected)) != 0)) {
    return EFI_NOT_FOUND;
  }

  Size = strlen (mPanelText) + 1;
  if (*DataSize < Size) {
    *DataSize = Size;
    return EFI_BUFFER_TOO_SMALL;
  }

  memcpy (Data, mPanelText, Size);
  *DataSize = Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeCcicCheckActive (
  OUT INT32  *Active
  )
{
  *Active = mFakeCcicActive;
  return EFI_SUCCESS;
}

STATIC SEC_CCIC_PROTOCOL  mFakeCcic = { NULL, NULL, FakeCcicCheckActive };

STATIC
EFI_STATUS
EFIAPI
FakeLocateProtocol (
  IN  EFI_GUID  *Protocol,
  IN  VOID      *Registration OPTIONAL,
  OUT VOID      **Interface
  )
{
  if ((memcmp (Protocol, &mSecCcicGuid, sizeof (*Protocol)) == 0) && (mFakeCcicActive >= 0)) {
    *Interface = &mFakeCcic;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

EFI_STATUS
GetBoardRevision (
  OUT UINT32  *Revision
  )
{
  *Revision = mFakeRevision;
  return mFakeBoardStatus;
}

EFI_STATUS
GetHypervisorOverlays (
  OUT HYP_OVERLAY  Overlays[MAX_HYP_OVERLAYS],
  OUT UINTN        *Count
  )
{
  memcpy (Overlays, mFakeHyp, sizeof (mFakeHyp));
  *Count = EFI_ERROR (mFakeHypStatus) ? 0 : mFakeHypCount;
  return mFakeHypStatus;
}

UINT64
GetMilliseconds (
  VOID
  )
{
  return 0;
}

EFI_STATUS
BootLinux (
  IN EFI_HANDLE                ImageHandle,
  IN UINT8                     *Kernel,
  IN UINTN                     KernelSize,
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath OPTIONAL,
  IN UINT8                     *Dtb,
  IN UINT8                     *Initrd OPTIONAL,
  IN UINTN                     InitrdSize,
  IN CHAR8                     *CommandLine OPTIONAL,
  IN KM_ROOT                   *KmRoot OPTIONAL
  )
{
  BOOT_RECORD  *Record;
  const char   *Model;
  const char   *Compatible;

  if (mBootCount == MAX_BOOTS) {
    return EFI_OUT_OF_RESOURCES;
  }

  Record = &mBoots[mBootCount++];
  memset (Record, 0, sizeof (*Record));
  snprintf (Record->Kernel, sizeof (Record->Kernel), "%.*s", (int)MIN (KernelSize, sizeof (Record->Kernel) - 1), (char *)Kernel);
  snprintf (Record->CommandLine, sizeof (Record->CommandLine), "%s", (CommandLine != NULL) ? CommandLine : "");
  Record->InitrdSize = InitrdSize;
  memcpy (Record->Initrd, (Initrd != NULL) ? Initrd : (UINT8 *)"", MIN (InitrdSize, sizeof (Record->Initrd)));
  if (FdtCheckHeader (Dtb) == 0) {
    Model      = FdtGetProp (Dtb, 0, "model", NULL);
    Compatible = FdtGetProp (Dtb, 0, "compatible", NULL);
    snprintf (Record->Dtb, sizeof (Record->Dtb), "%s", (Model != NULL) ? Model : "");
    snprintf (Record->Compatible, sizeof (Record->Compatible), "%s", (Compatible != NULL) ? Compatible : "");
  } else {
    snprintf (Record->Dtb, sizeof (Record->Dtb), "%.*s", 8, (char *)Dtb + 8);
  }
  if (FilePath != NULL) {
    Narrow (((FAKE_DEVICE_PATH *)FilePath)->Name, Record->Path, sizeof (Record->Path));
  }

  Record->HasKmRoot = KmRoot != NULL;
  mRootSent        |= mBootSendsRoot;
  if (mBootResult == EFI_SUCCESS) {
    longjmp (mStarted, 1);
  }

  return mBootResult;
}

STATIC EFI_STATUS EFIAPI FileClose (EFI_FILE_PROTOCOL *This);

STATIC
EFI_STATUS
EFIAPI
FileUnsupported (
  VOID
  )
{
  return EFI_UNSUPPORTED;
}

STATIC
FAKE_FILE *
NewFile (
  const char  *Path
  );

STATIC
EFI_STATUS
EFIAPI
FileOpen (
  EFI_FILE_PROTOCOL  *This,
  EFI_FILE_PROTOCOL  **NewHandle,
  CHAR16             *FileName,
  UINT64             OpenMode,
  UINT64             Attributes
  )
{
  FAKE_FILE    *Parent;
  FAKE_FILE    *File;
  char         Name[512];
  char         Path[2048];
  char         *Slash;
  struct stat  Info;

  Parent = (FAKE_FILE *)This;
  Narrow (FileName, Name, sizeof (Name));
  for (Slash = Name; *Slash != '\0'; Slash++) {
    if (*Slash == '\\') {
      *Slash = '/';
    }
  }

  if (snprintf (Path, sizeof (Path), "%s/%s", (Name[0] == '/') ? mRoot : Parent->Path, Name + (Name[0] == '/')) >= (int)sizeof (Path)) {
    return EFI_INVALID_PARAMETER;
  }

  // EnhancedFatDxe counts X: and the NUL in its 260-character path limit
  if (strlen ("X:") + strlen (Path) - strlen (mRoot) + 1 > FAT_PATH) {
    return EFI_INVALID_PARAMETER;
  }

  if (stat (Path, &Info) != 0) {
    if ((OpenMode & EFI_FILE_MODE_CREATE) == 0) {
      return EFI_NOT_FOUND;
    }

    File         = NewFile (Path);
    File->Stream = fopen (Path, "w+b");
    if (File->Stream == NULL) {
      FileClose (&File->Protocol);
      return EFI_NOT_FOUND;
    }

    *NewHandle = &File->Protocol;
    return EFI_SUCCESS;
  }

  File = NewFile (Path);
  if (S_ISDIR (Info.st_mode)) {
    File->Dir = opendir (Path);
  } else {
    File->Stream = fopen (Path, ((OpenMode & EFI_FILE_MODE_WRITE) != 0) ? "r+b" : "rb");
  }

  *NewHandle = &File->Protocol;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileClose (
  EFI_FILE_PROTOCOL  *This
  )
{
  FAKE_FILE  *File;

  File = (FAKE_FILE *)This;
  if (File->Dir != NULL) {
    closedir (File->Dir);
  }

  if (File->Stream != NULL) {
    fclose (File->Stream);
  }

  free (File);
  mFiles--;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileDelete (
  EFI_FILE_PROTOCOL  *This
  )
{
  FAKE_FILE   *File;
  EFI_STATUS  Status;

  File   = (FAKE_FILE *)This;
  Status = (mDeleteFails || (unlink (File->Path) != 0)) ? EFI_WARN_DELETE_FAILURE : EFI_SUCCESS;
  FileClose (This);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
FileWrite (
  EFI_FILE_PROTOCOL  *This,
  UINTN              *BufferSize,
  VOID               *Buffer
  )
{
  FAKE_FILE  *File;

  File = (FAKE_FILE *)This;
  if (File->Stream == NULL) {
    return EFI_UNSUPPORTED;
  }

  *BufferSize = fwrite (Buffer, 1, *BufferSize, File->Stream);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileFlush (
  EFI_FILE_PROTOCOL  *This
  )
{
  FAKE_FILE  *File;

  File = (FAKE_FILE *)This;
  return ((File->Stream != NULL) && (fflush (File->Stream) == 0)) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
UINTN
FillInfo (
  const char     *Path,
  const char     *Name,
  EFI_FILE_INFO  *Info,
  UINTN          Size
  )
{
  struct stat  Status;
  UINTN        Needed;
  UINTN        Index;

  Needed = SIZE_OF_EFI_FILE_INFO + (strlen (Name) + 1) * sizeof (CHAR16);
  if ((Info == NULL) || (Size < Needed)) {
    return Needed;
  }

  stat (Path, &Status);
  memset (Info, 0, Needed);
  Info->Size         = Needed;
  Info->FileSize     = Status.st_size;
  Info->PhysicalSize = Status.st_size;
  Info->Attribute    = S_ISDIR (Status.st_mode) ? EFI_FILE_DIRECTORY : 0;
  for (Index = 0; Name[Index] != '\0'; Index++) {
    Info->FileName[Index] = (CHAR16)Name[Index];
  }

  return 0;
}

STATIC
EFI_STATUS
EFIAPI
FileRead (
  EFI_FILE_PROTOCOL  *This,
  UINTN              *BufferSize,
  VOID               *Buffer
  )
{
  FAKE_FILE      *File;
  struct dirent  *Entry;
  char           Path[4096];
  long           Position;
  UINTN          Needed;

  File = (FAKE_FILE *)This;
  if (File->Stream != NULL) {
    *BufferSize = fread (Buffer, 1, *BufferSize, File->Stream);
    return EFI_SUCCESS;
  }

  do {
    Position = telldir (File->Dir);
    Entry    = readdir (File->Dir);
  } while ((Entry != NULL) && ((strcmp (Entry->d_name, ".") == 0) || (strcmp (Entry->d_name, "..") == 0)));

  if (Entry == NULL) {
    *BufferSize = 0;
    return EFI_SUCCESS;
  }

  snprintf (Path, sizeof (Path), "%s/%s", File->Path, Entry->d_name);
  Needed = FillInfo (Path, Entry->d_name, Buffer, *BufferSize);
  if (Needed != 0) {
    seekdir (File->Dir, Position);
    *BufferSize = Needed;
    return EFI_BUFFER_TOO_SMALL;
  }

  *BufferSize = ((EFI_FILE_INFO *)Buffer)->Size;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileGetInfo (
  EFI_FILE_PROTOCOL  *This,
  EFI_GUID           *Type,
  UINTN              *BufferSize,
  VOID               *Buffer
  )
{
  FAKE_FILE             *File;
  EFI_FILE_SYSTEM_INFO  *System;
  UINTN                 Needed;
  UINTN                 Index;
  const char            *Name;

  File = (FAKE_FILE *)This;
  if (memcmp (Type, &gEfiFileSystemInfoGuid, sizeof (EFI_GUID)) == 0) {
    Needed = SIZE_OF_EFI_FILE_SYSTEM_INFO + (strlen (mLabel) + 1) * sizeof (CHAR16);
    if ((Buffer == NULL) || (*BufferSize < Needed)) {
      *BufferSize = Needed;
      return EFI_BUFFER_TOO_SMALL;
    }

    System       = Buffer;
    memset (System, 0, Needed);
    System->Size = Needed;
    for (Index = 0; mLabel[Index] != '\0'; Index++) {
      System->VolumeLabel[Index] = (CHAR16)mLabel[Index];
    }

    return EFI_SUCCESS;
  }

  if (memcmp (Type, &gEfiFileInfoGuid, sizeof (EFI_GUID)) != 0) {
    return EFI_UNSUPPORTED;
  }

  Name   = strrchr (File->Path, '/') + 1;
  Needed = FillInfo (File->Path, Name, (Buffer != NULL) ? Buffer : NULL, (Buffer != NULL) ? *BufferSize : 0);
  if (Needed != 0) {
    *BufferSize = Needed;
    return EFI_BUFFER_TOO_SMALL;
  }

  return EFI_SUCCESS;
}

STATIC
FAKE_FILE *
NewFile (
  const char  *Path
  )
{
  FAKE_FILE  *File;

  File = calloc (1, sizeof (*File));
  snprintf (File->Path, sizeof (File->Path), "%s", Path);
  File->Protocol.Revision    = EFI_FILE_PROTOCOL_REVISION;
  File->Protocol.Open        = FileOpen;
  File->Protocol.Close       = FileClose;
  File->Protocol.Delete      = FileDelete;
  File->Protocol.Read        = FileRead;
  File->Protocol.Write       = FileWrite;
  File->Protocol.GetPosition = (EFI_FILE_GET_POSITION)FileUnsupported;
  File->Protocol.SetPosition = (EFI_FILE_SET_POSITION)FileUnsupported;
  File->Protocol.GetInfo     = FileGetInfo;
  File->Protocol.SetInfo     = (EFI_FILE_SET_INFO)FileUnsupported;
  File->Protocol.Flush       = FileFlush;
  mFiles++;
  return File;
}

STATIC
EFI_STATUS
EFIAPI
OpenVolume (
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *This,
  EFI_FILE_PROTOCOL                **Root
  )
{
  *Root = &NewFile (mRoot)->Protocol;
  return EFI_SUCCESS;
}

STATIC EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  mFileSystem = { EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_REVISION, OpenVolume };
STATIC EFI_PARTITION_ENTRY              mPadEntry;

STATIC
EFI_STATUS
EFIAPI
FakeAllocatePool (
  EFI_MEMORY_TYPE  Type,
  UINTN            Size,
  VOID             **Buffer
  )
{
  *Buffer = malloc (Size + 1);
  mPools++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeFreePool (
  VOID  *Buffer
  )
{
  free (Buffer);
  mPools--;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeAllocatePages (
  EFI_ALLOCATE_TYPE     Type,
  EFI_MEMORY_TYPE       MemoryType,
  UINTN                 Pages,
  EFI_PHYSICAL_ADDRESS  *Memory
  )
{
  *Memory = (EFI_PHYSICAL_ADDRESS)(UINTN)aligned_alloc (EFI_PAGE_SIZE, Pages * EFI_PAGE_SIZE);
  mPages++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeFreePages (
  EFI_PHYSICAL_ADDRESS  Memory,
  UINTN                 Pages
  )
{
  free ((VOID *)(UINTN)Memory);
  mPages--;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeLocateHandleBuffer (
  EFI_LOCATE_SEARCH_TYPE  SearchType,
  EFI_GUID                *Protocol,
  VOID                    *SearchKey,
  UINTN                   *Count,
  EFI_HANDLE              **Buffer
  )
{
  FakeAllocatePool (EfiBootServicesData, sizeof (EFI_HANDLE), (VOID **)Buffer);
  (*Buffer)[0] = (EFI_HANDLE)&mPadEntry;
  *Count       = 1;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeHandleProtocol (
  EFI_HANDLE  Handle,
  EFI_GUID    *Protocol,
  VOID        **Interface
  )
{
  if (memcmp (Protocol, &mPartitionRecordGuid, sizeof (EFI_GUID)) == 0) {
    *Interface = &mPadEntry;
  } else if (memcmp (Protocol, &gEfiSimpleFileSystemProtocolGuid, sizeof (EFI_GUID)) == 0) {
    *Interface = &mFileSystem;
  } else if ((Handle == (EFI_HANDLE)0x1234) && (memcmp (Protocol, &gEfiLoadedImageProtocolGuid, sizeof (EFI_GUID)) == 0)) {
    *Interface = &mEfiImage;
  } else {
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeConnectController (
  EFI_HANDLE                Controller,
  EFI_HANDLE                *Drivers,
  EFI_DEVICE_PATH_PROTOCOL  *Remaining,
  BOOLEAN                   Recursive
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeLoadImage (
  BOOLEAN                   BootPolicy,
  EFI_HANDLE                Parent,
  EFI_DEVICE_PATH_PROTOCOL  *Path,
  VOID                      *Source,
  UINTN                     Size,
  EFI_HANDLE                *Image
  )
{
  FAKE_DEVICE_PATH  *File;
  char              Name[MAX_PATH];
  char              Host[1024];
  char              Magic[2];
  char              *Slash;
  FILE              *Stream;
  size_t            Read;

  memset (&mEfiImage, 0, sizeof (mEfiImage));
  *Image = (EFI_HANDLE)0x1234;
  if (Path == NULL) {
    return ((Size >= 2) && (memcmp (Source, "MZ", 2) == 0)) ? EFI_SUCCESS : EFI_LOAD_ERROR;
  }

  CHECK ((Source == NULL) && (Size == 0), "LoadImage: device path and a buffer");
  CHECK (mEndOfDxeSignals == 1, "LoadImage: device path after %d EndOfDxe signals", mEndOfDxeSignals);
  CHECK (mFakeTpl == TPL_APPLICATION, "LoadImage: at TPL %d", (int)mFakeTpl);
  File = (FAKE_DEVICE_PATH *)Path;
  CHECK (File->Device == (EFI_HANDLE)&mPadEntry, "LoadImage: device %p", File->Device);
  Narrow (File->Name, Name, sizeof (Name));
  for (Slash = strchr (Name, '\\'); Slash != NULL; Slash = strchr (Slash, '\\')) {
    *Slash = '/';
  }

  snprintf (Host, sizeof (Host), "%s%s", mRoot, Name);
  Stream = fopen (Host, "rb");
  if (Stream == NULL) {
    return EFI_NOT_FOUND;
  }

  Read = fread (Magic, 1, sizeof (Magic), Stream);
  fclose (Stream);
  if ((Read != sizeof (Magic)) || (memcmp (Magic, "MZ", 2) != 0)) {
    return EFI_LOAD_ERROR;
  }

  mEfiImage.DeviceHandle = File->Device;
  mEfiImage.FilePath     = FileDevicePath (NULL, File->Name);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeStartImage (
  EFI_HANDLE  Image,
  UINTN       *ExitDataSize,
  CHAR16      **ExitData
  )
{
  FAKE_DEVICE_PATH  *File;

  mEfiStarts++;
  File       = (FAKE_DEVICE_PATH *)mEfiImage.FilePath;
  mEfiDevice = mEfiImage.DeviceHandle;
  Narrow ((File != NULL) ? File->Name : L"", mEfiPath, sizeof (mEfiPath));
  if (File != NULL) {
    gBS->FreePool (File);
    mEfiImage.FilePath = NULL;
  }

  Narrow ((mEfiImage.LoadOptions != NULL) ? mEfiImage.LoadOptions : L"", mEfiOptions, sizeof (mEfiOptions));
  CHECK ((mEfiImage.LoadOptions == NULL) || (mEfiImage.LoadOptionsSize == (strlen (mEfiOptions) + 1) * sizeof (CHAR16)), "efi: load options size %u", mEfiImage.LoadOptionsSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeUnloadImage (
  EFI_HANDLE  Image
  )
{
  if (mEfiImage.FilePath != NULL) {
    gBS->FreePool (mEfiImage.FilePath);
    mEfiImage.FilePath = NULL;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_TPL
EFIAPI
FakeRaiseTpl (
  EFI_TPL  NewTpl
  )
{
  EFI_TPL  OldTpl;

  CHECK (NewTpl >= mFakeTpl, "RaiseTPL: %d below %d", (int)NewTpl, (int)mFakeTpl);
  OldTpl   = mFakeTpl;
  mFakeTpl = NewTpl;
  return OldTpl;
}

STATIC
VOID
EFIAPI
FakeRestoreTpl (
  EFI_TPL  OldTpl
  )
{
  mFakeTpl = OldTpl;
}

STATIC
EFI_STATUS
EFIAPI
FakeCreateEventEx (
  UINT32            Type,
  EFI_TPL           NotifyTpl,
  EFI_EVENT_NOTIFY  NotifyFunction,
  CONST VOID        *NotifyContext,
  CONST EFI_GUID    *EventGroup,
  EFI_EVENT         *Event
  )
{
  CHECK ((Type == EVT_NOTIFY_SIGNAL) && (NotifyFunction != NULL), "CreateEventEx: type 0x%x", Type);
  CHECK ((EventGroup != NULL) && (memcmp (EventGroup, &gEfiEndOfDxeEventGroupGuid, sizeof (EFI_GUID)) == 0), "CreateEventEx: not EndOfDxe");
  *Event = (EFI_EVENT)&mEndOfDxeSignals;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeSignalEvent (
  EFI_EVENT  Event
  )
{
  CHECK (Event == (EFI_EVENT)&mEndOfDxeSignals, "SignalEvent: unknown event");
  mEndOfDxeSignals++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FakeCloseEvent (
  EFI_EVENT  Event
  )
{
  CHECK (Event == (EFI_EVENT)&mEndOfDxeSignals, "CloseEvent: unknown event");
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PartReadBlocks (
  EFI_BLOCK_IO_PROTOCOL  *This,
  UINT32                 MediaId,
  EFI_LBA                Lba,
  UINTN                  Size,
  VOID                   *Buffer
  )
{
  FAKE_PART  *Part;
  FILE       *Stream;
  size_t     Read;

  Part = (FAKE_PART *)This;
  if ((Size % BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Stream = fopen (Part->Path, "rb");
  fseek (Stream, (long)(Lba * BLOCK_SIZE), SEEK_SET);
  Read = fread (Buffer, 1, Size, Stream);
  fclose (Stream);
  return (Read == Size) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
OpenPartition (
  IN  CONST CHAR16           *Label,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo
  )
{
  char  Name[64];
  int   Index;

  Narrow (Label, Name, sizeof (Name));
  for (Index = 0; Index < mPartCount; Index++) {
    if (strcmp (mParts[Index].Label, Name) == 0) {
      *BlockIo = &mParts[Index].Protocol;
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

STATIC
void
AddPart (
  const char  *Label,
  const char  *Path
  )
{
  FAKE_PART    *Part;
  struct stat  Info;

  Part = &mParts[mPartCount++];
  memset (Part, 0, sizeof (*Part));
  stat (Path, &Info);
  Part->Label                  = Label;
  Part->Path                   = Path;
  Part->Media.BlockSize        = BLOCK_SIZE;
  Part->Media.LastBlock        = Info.st_size / BLOCK_SIZE - 1;
  Part->Media.LogicalPartition = TRUE;
  Part->Media.MediaPresent     = TRUE;
  Part->Protocol.Media         = &Part->Media;
  Part->Protocol.ReadBlocks    = PartReadBlocks;
}

STATIC
void
WriteData (
  const char  *Name,
  const void  *Data,
  size_t      Size
  )
{
  char  Path[1024];
  char  *Slash;
  FILE  *Stream;

  snprintf (Path, sizeof (Path), "%s/%s", mRoot, Name);
  for (Slash = strchr (Path + strlen (mRoot) + 1, '/'); Slash != NULL; Slash = strchr (Slash + 1, '/')) {
    *Slash = '\0';
    mkdir (Path, 0755);
    *Slash = '/';
  }

  Stream = fopen (Path, "wb");
  fwrite (Data, 1, Size, Stream);
  fclose (Stream);
}

STATIC
void
WriteText (
  const char  *Name,
  const char  *Text
  )
{
  WriteData (Name, Text, strlen (Text));
}

STATIC
void
WriteDtb (
  const char  *Name,
  const char  *Tag
  )
{
  UINT8  Dtb[sizeof (FDT_HEADER)];

  memset (Dtb, 0, sizeof (Dtb));
  WriteUnaligned32 ((UINT32 *)Dtb, SwapBytes32 (FDT_MAGIC));
  WriteUnaligned32 ((UINT32 *)(Dtb + 4), SwapBytes32 (sizeof (Dtb)));
  memcpy (Dtb + 8, Tag, MIN (strlen (Tag), 8));
  WriteData (Name, Dtb, sizeof (Dtb));
}

STATIC
BOOLEAN
Exists (
  const char  *Name
  )
{
  char  Path[1024];

  snprintf (Path, sizeof (Path), "%s/%s", mRoot, Name);
  return access (Path, F_OK) == 0;
}

STATIC
const char *
ReadText (
  const char  *Name
  )
{
  static char  Text[256];
  char         Path[1024];
  FILE         *Stream;
  size_t       Size;

  snprintf (Path, sizeof (Path), "%s/%s", mRoot, Name);
  Stream = fopen (Path, "rb");
  if (Stream == NULL) {
    return "(missing)";
  }

  Size = fread (Text, 1, sizeof (Text) - 1, Stream);
  fclose (Stream);
  Text[Size] = '\0';
  return Text;
}

STATIC
void
NewRoot (
  void
  )
{
  char  Command[1024];

  if (mRoot[0] != '\0') {
    snprintf (Command, sizeof (Command), "rm -rf '%s'", mRoot);
    CHECK (system (Command) == 0, "rm %s", mRoot);
  }

  snprintf (mRoot, sizeof (mRoot), "/tmp/test_boot_manager.XXXXXX");
  CHECK (mkdtemp (mRoot) != NULL, "mkdtemp");
  mLabel         = "XRBOOT";
  mDeleteFails   = FALSE;
  mBootCount     = 0;
  mBootResult    = EFI_SUCCESS;
  mEfiStarts     = 0;
  mEfiOptions[0] = '\0';
  mBootSendsRoot = FALSE;
  mRootSent      = FALSE;
  mMenuKeys      = FALSE;
  mMenuRuns      = 0;
  mMenuResult    = EFI_SUCCESS;
  mMenuChoice    = 0;
  mLogUsed       = 0;
  mLog[0]        = '\0';
  mPartCount     = 0;
  mKmRootStatus  = EFI_NOT_STARTED;
  mPanelText     = NULL;
  mFakeRevision    = 0;
  mFakeBoardStatus = EFI_NOT_FOUND;
  mFakeHypCount    = 0;
  mFakeHypStatus   = EFI_SUCCESS;
  mFakeCcicActive  = -1;
  WriteDtb ("dtb", "basedtb");
}

STATIC
EFI_STATUS
Run (
  const char  *Name,
  BOOLEAN     *Started
  )
{
  EFI_STATUS  Status;
  long        Pools;
  long        Pages;
  long        Files;

  Pools            = mPools;
  Pages            = mPages;
  Files            = mFiles;
  mEndOfDxe        = FALSE;
  mEndOfDxeSignals = 0;
  *Started         = FALSE;
  Status   = EFI_ABORTED;
  if (setjmp (mStarted) == 0) {
    Status = RunBootManager ((EFI_HANDLE)0x42);
    CHECK (mPools == Pools, "%s: %ld pool buffers leaked", Name, mPools - Pools);
    CHECK (mPages == Pages, "%s: %ld page allocations leaked", Name, mPages - Pages);
    CHECK (mFiles == Files, "%s: %ld file handles left open", Name, mFiles - Files);
  } else {
    *Started = TRUE;
    mPools   = Pools;
    mPages   = Pages;
    mFiles   = Files;
  }

  return Status;
}

STATIC
void
WriteEntry (
  const char  *Id,
  const char  *Body
  )
{
  char  Name[512];
  char  Text[MAX_COMMAND_LINE * 2];

  snprintf (Name, sizeof (Name), "loader/entries/%s.conf", Id);
  snprintf (Text, sizeof (Text), "%s%s", ((strstr (Body, "linux ") != NULL) && (strstr (Body, "devicetree ") == NULL)) ? "devicetree /dtb\n" : "", Body);
  WriteText (Name, Text);
}

STATIC
void
TestEntryFiles (
  void
  )
{
  BOOLEAN     Started;
  EFI_STATUS  Status;

  NewRoot ();
  WriteText ("Image.lzma", "KPLAIN");
  WriteText ("initrd", "IPLAIN");
  Status = Run ("files without entries", &Started);
  CHECK (!Started && (Status == EFI_NOT_FOUND) && (mBootCount == 0), "files without entries: %s", StatusName (Status));

  WriteText ("loader/entries/nodt.conf", "linux /Image.lzma\ninitrd /initrd\n");
  Status = Run ("no devicetree", &Started);
  CHECK (!Started && (mBootCount == 0) && (strstr (mLog, "entry nodt: needs devicetree") != NULL), "no devicetree: log %s", mLog);

  WriteEntry ("packed", "linux /Image.lzma\ninitrd /initrd\n");
  Run ("packed kernel", &Started);
  CHECK (Started && (mBootCount == 1), "packed kernel: not booted");
  CHECK (strcmp (mBoots[0].Kernel, "unpacked:KPLAIN") == 0, "packed kernel: kernel %s", mBoots[0].Kernel);
  CHECK ((mBoots[0].InitrdSize == 6) && (memcmp (mBoots[0].Initrd, "IPLAIN", 6) == 0), "packed kernel: initrd");
  CHECK (mBoots[0].CommandLine[0] == '\0', "packed kernel: command line %s", mBoots[0].CommandLine);
  CHECK (strcmp (mBoots[0].Dtb, "basedtb") == 0, "packed kernel: dtb %s", mBoots[0].Dtb);
  CHECK (!mBoots[0].HasKmRoot, "packed kernel: root of trust without vbmeta");
}

STATIC
void
TestDefaultNewest (
  void
  )
{
  BOOLEAN  Started;

  NewRoot ();
  WriteText ("k1", "K1");
  WriteText ("k2", "K2");
  WriteText ("k10", "K10");
  WriteText ("other", "OTHER");
  WriteEntry ("ubuntu-5.10.240-1", "title Ubuntu\nversion 5.10.240-1\nlinux /k1\n");
  WriteEntry ("ubuntu-5.10.240-10", "title Ubuntu\nversion 5.10.240-10\nlinux /k10\n");
  WriteEntry ("ubuntu-5.10.240-2", "title Ubuntu\nversion 5.10.240-2\nlinux /k2\n");
  WriteEntry ("zz-other", "linux /other\n");
  WriteText ("loader/loader.conf", "# default\ndefault ubuntu-*\n");
  Run ("newest", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "K10") == 0), "newest: booted %s", mBoots[0].Kernel);
  CHECK (mBoots[0].Path[0] == '\0', "newest: linux with the path '%s'", mBoots[0].Path);

  NewRoot ();
  WriteText ("ka", "KA");
  WriteText ("kb", "KB");
  WriteEntry ("a", "sort-key zzz\nversion 9\nlinux ka\n");
  WriteEntry ("b", "sort-key aaa\nversion 1\nlinux kb\n");
  Run ("sort-key", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KB") == 0), "sort-key: booted %s", mBoots[0].Kernel);

  NewRoot ();
  WriteText ("ka", "KA");
  WriteText ("kb", "KB");
  WriteEntry ("a", "version 6.1\nlinux ka\n");
  WriteEntry ("b", "version 5.10\nlinux kb\n");
  Run ("no sort-key", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KB") == 0), "no sort-key: booted %s", mBoots[0].Kernel);

  NewRoot ();
  WriteText ("ka", "KA");
  WriteText ("kb", "KB");
  WriteEntry ("a", "sort-key ubuntu\nversion 6.1\nlinux ka\n");
  WriteEntry ("b", "sort-key ubuntu\nversion 5.10\nlinux kb\n");
  Run ("same sort-key", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KA") == 0), "same sort-key: booted %s", mBoots[0].Kernel);

  NewRoot ();
  WriteText ("rc", "KRC");
  WriteText ("final", "KFINAL");
  WriteEntry ("linux-6.12~rc1", "version 6.12~rc1\nlinux /rc\n");
  WriteEntry ("linux-6.12", "version 6.12\nlinux /final\n");
  Run ("prerelease", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KFINAL") == 0), "prerelease: booted %s", mBoots[0].Kernel);
}

STATIC
void
TestOneShot (
  void
  )
{
  BOOLEAN     Started;
  EFI_STATUS  Status;

  NewRoot ();
  WriteText ("kdef", "KDEF");
  WriteText ("kdev", "KDEV");
  WriteEntry ("ubuntu-1", "version 1\nlinux /kdef\n");
  WriteEntry ("dev-6.18", "linux /kdev\noptions rd.shell\n");
  WriteText ("loader/loader.conf", "default ubuntu-*\n");
  WriteText ("loader/oneshot", "dev-6.18\n");
  Run ("one-shot", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEV") == 0), "one-shot: booted %s", mBoots[0].Kernel);
  CHECK (!Exists ("loader/oneshot"), "one-shot: file not deleted");
  CHECK (strcmp (mBoots[0].CommandLine, "rd.shell") == 0, "one-shot: command line %s", mBoots[0].CommandLine);

  mBootCount = 0;
  Run ("one-shot consumed", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEF") == 0), "one-shot consumed: booted %s", mBoots[0].Kernel);

  WriteText ("loader/oneshot", "dev-6.18");
  mBootCount  = 0;
  mBootResult = EFI_LOAD_ERROR;
  Status      = Run ("one-shot fails", &Started);
  CHECK (!Started && (mBootCount == 2), "one-shot fails: %d attempts", mBootCount);
  CHECK ((strcmp (mBoots[0].Kernel, "KDEV") == 0) && (strcmp (mBoots[1].Kernel, "KDEF") == 0), "one-shot fails: order %s %s", mBoots[0].Kernel, mBoots[1].Kernel);
  CHECK (Status == EFI_NOT_FOUND, "one-shot fails: status %s", StatusName (Status));
  CHECK (!Exists ("loader/oneshot"), "one-shot fails: one-shot written without a root of trust");

  WriteText ("loader/oneshot", "dev-6.18");
  mBootCount     = 0;
  mBootSendsRoot = TRUE;
  Status         = Run ("root of trust sent", &Started);
  CHECK (!Started && (mBootCount == 2) && (Status == EFI_NOT_FOUND), "root of trust sent: %s, %d attempts", StatusName (Status), mBootCount);
  CHECK (strcmp (ReadText ("loader/oneshot"), "android\n") == 0, "root of trust sent: one-shot '%s'", ReadText ("loader/oneshot"));
  mBootSendsRoot = FALSE;
  mRootSent      = FALSE;

  mBootResult = EFI_SUCCESS;
  mBootCount  = 0;
  Status      = Run ("android after root of trust", &Started);
  CHECK (!Started && (mBootCount == 0) && (Status == EFI_SUCCESS), "android after root of trust: %s, %d boots", StatusName (Status), mBootCount);
  CHECK (!Exists ("loader/oneshot"), "android after root of trust: file not deleted");

  WriteText ("loader/oneshot", "android\n");
  mBootCount = 0;
  Status     = Run ("android", &Started);
  CHECK (!Started && (mBootCount == 0) && (Status == EFI_SUCCESS), "android: status %s, %d boots", StatusName (Status), mBootCount);
  CHECK (mEndOfDxeSignals == 0, "android: %d EndOfDxe signals", mEndOfDxeSignals);
  CHECK (!Exists ("loader/oneshot"), "android: file not deleted");

  WriteText ("loader/oneshot", "nosuch");
  mBootCount = 0;
  Run ("unknown one-shot", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEF") == 0), "unknown one-shot: booted %s", mBoots[0].Kernel);

  WriteText ("loader/oneshot", "dev-6.18");
  mDeleteFails = TRUE;
  mBootCount   = 0;
  Run ("undeletable one-shot", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEF") == 0), "undeletable one-shot: booted %s", mBoots[0].Kernel);
  mDeleteFails = FALSE;

  WriteText ("loader/oneshot", "   \n");
  mBootCount = 0;
  Run ("empty one-shot", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEF") == 0) && !Exists ("loader/oneshot"), "empty one-shot");

}

STATIC
void
TestMenu (
  void
  )
{
  BOOLEAN     Started;
  EFI_STATUS  Status;

  NewRoot ();
  WriteText ("kdef", "KDEF");
  WriteText ("kdev", "KDEV");
  WriteEntry ("ubuntu-1", "title Ubuntu\nversion 1\nlinux /kdef\n");
  WriteEntry ("dev", "linux /kdev\n");
  WriteText ("loader/loader.conf", "default ubuntu-*\n");
  WriteText ("loader/oneshot", "menu\n");
  mMenuChoice = 1;
  Run ("menu one-shot", &Started);
  CHECK ((mMenuRuns == 1) && (mMenuCount == 3) && (mMenuSelected == 0), "menu one-shot: %d runs, %zu items, selected %zu", mMenuRuns, (size_t)mMenuCount, (size_t)mMenuSelected);
  CHECK (mMenuTimesOut, "menu one-shot: no timeout");
  CHECK ((strcmp (mMenuItems[0], "Ubuntu") == 0) && (strcmp (mMenuItems[1], "dev") == 0) && (strcmp (mMenuItems[2], "Android") == 0), "menu one-shot: items %s, %s, %s", mMenuItems[0], mMenuItems[1], mMenuItems[2]);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEV") == 0) && !Exists ("loader/oneshot"), "menu one-shot: booted %s", mBoots[0].Kernel);

  mBootCount  = 0;
  mMenuKeys   = TRUE;
  mMenuChoice = 2;
  Status      = Run ("menu android", &Started);
  CHECK (!Started && (mBootCount == 0) && (Status == EFI_SUCCESS) && (mMenuRuns == 2), "menu android: %s, %d boots", StatusName (Status), mBootCount);
  CHECK (!mMenuTimesOut, "menu keys: timeout");

  mBootCount  = 0;
  mMenuChoice = 0;
  mMenuResult = EFI_TIMEOUT;
  Run ("menu timeout", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEF") == 0), "menu timeout: booted %s", mBoots[0].Kernel);

  WriteText ("loader/oneshot", "dev");
  mBootCount = 0;
  Run ("menu over one-shot", &Started);
  CHECK ((mMenuRuns == 4) && (mMenuSelected == 1), "menu over one-shot: selected %zu", (size_t)mMenuSelected);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KDEV") == 0), "menu over one-shot: booted %s", mBoots[0].Kernel);

  mBootCount  = 0;
  mMenuKeys   = FALSE;
  mMenuResult = EFI_SUCCESS;
  mMenuChoice = 1;
  mBootResult = EFI_LOAD_ERROR;
  WriteText ("loader/oneshot", "menu");
  Run ("menu choice fails", &Started);
  CHECK ((mBootCount == 2) && (strcmp (mBoots[0].Kernel, "KDEV") == 0) && (strcmp (mBoots[1].Kernel, "KDEF") == 0), "menu choice fails: %d attempts", mBootCount);
  mBootResult = EFI_SUCCESS;

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("ubuntu-1", "title Ubuntu\nversion 1\nlinux /k\n");
  WriteEntry ("ubuntu-2", "title Ubuntu\nversion 2\nlinux /k\n");
  WriteEntry ("shell-2", "title Shell\nversion 2\nlinux /k\n");
  WriteText ("loader/oneshot", "menu");
  Run ("menu titles", &Started);
  CHECK ((mMenuCount == 4) && (strcmp (mMenuItems[0], "Ubuntu (2)") == 0) && (strcmp (mMenuItems[1], "Ubuntu (1)") == 0) && (strcmp (mMenuItems[2], "Shell") == 0), "menu titles: %s, %s, %s", mMenuItems[0], mMenuItems[1], mMenuItems[2]);
}

STATIC
void
TestEntryContents (
  void
  )
{
  BOOLEAN     Started;
  EFI_STATUS  Status;
  char        Long[MAX_COMMAND_LINE + 32];

  NewRoot ();
  WriteText ("k", "K");
  WriteText ("a", "AAAAA");
  WriteText ("b", "BB");
  WriteDtb ("custom.dtb", "custom");
  WriteEntry ("two", "linux /k\ninitrd /a\ninitrd /b\ndevicetree /custom.dtb\noptions root=x\noptions  ro \n");
  Run ("contents", &Started);
  CHECK (Started && (mBoots[0].InitrdSize == 12), "contents: initrd size %zu", (size_t)mBoots[0].InitrdSize);
  CHECK (memcmp (mBoots[0].Initrd, "AAAAA\0\0\0BB\0\0", 12) == 0, "contents: initrd bytes");
  CHECK (strcmp (mBoots[0].Dtb, "custom") == 0, "contents: dtb %s", mBoots[0].Dtb);
  CHECK (strcmp (mBoots[0].CommandLine, "root=x ro") == 0, "contents: command line '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  memset (Long, 'x', sizeof (Long));
  memcpy (Long, "linux /k\noptions ", 17);
  Long[17 + MAX_COMMAND_LINE - 1] = '\n';
  Long[17 + MAX_COMMAND_LINE]     = '\0';
  WriteEntry ("longest", Long);
  Run ("longest options", &Started);
  CHECK (Started && (strlen (mBoots[0].CommandLine) == MAX_COMMAND_LINE - 1), "longest options: %zu characters", strlen (mBoots[0].CommandLine));
  CHECK (mEndOfDxeSignals == 1, "longest options: %d EndOfDxe signals", mEndOfDxeSignals);

  NewRoot ();
  WriteText ("k", "K");
  memset (Long, 'x', sizeof (Long));
  memcpy (Long, "options ", 8);
  Long[sizeof (Long) - 2] = '\n';
  Long[sizeof (Long) - 1] = '\0';
  WriteEntry ("a-both", "linux /k\nefi /tool.efi\n");
  WriteEntry ("b-neither", "title nothing\n");
  WriteEntry ("c-initrds", "linux /k\ninitrd /k\ninitrd /k\ninitrd /k\ninitrd /k\ninitrd /k\n");
  WriteEntry ("d-long", Long);
  WriteEntry ("e-control", "linux /k\noptions a\tb\x01\n");
  WriteEntry ("f-good", "linux /k\n");
  WriteText ("loader/entries/notes.txt", "linux /k\n");
  Run ("bad entries", &Started);
  CHECK (Started && (mBootCount == 1) && (strstr (mLog, "booting f-good") != NULL), "bad entries: log %s", mLog);
  CHECK (strstr (mLog, "1 entries") != NULL, "bad entries: count");

  NewRoot ();
  WriteText ("kx", "KX");
  WriteText ("ka", "KA");
  WriteEntry ("fedora-x64", "title Fedora\nsort-key fedora\nversion 6.12\narchitecture x64\nlinux /kx\n");
  WriteEntry ("fedora-aa64", "title Fedora\nsort-key fedora\nversion 6.11\narchitecture AA64\nlinux /ka\n");
  Run ("architecture", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KA") == 0), "architecture: booted %s", mBoots[0].Kernel);
  CHECK (strstr (mLog, "entry fedora-x64: architecture x64, not aa64") != NULL, "architecture: log %s", mLog);

  WriteText ("loader/oneshot", "menu");
  Run ("architecture menu", &Started);
  CHECK ((mMenuCount == 2) && (strcmp (mMenuItems[0], "Fedora") == 0), "architecture menu: %zu items, first %s", (size_t)mMenuCount, mMenuItems[0]);

  NewRoot ();
  WriteEntry ("broken", "linux /missing\n");
  WriteEntry ("tool", "efi /tool.efi\noptions -v x\n");
  WriteText ("tool.efi", "MZtool");
  WriteText ("loader/loader.conf", "default tool\n");
  WriteText ("loader/oneshot", "broken");
  Status = Run ("efi default", &Started);
  CHECK (!Started && (mEfiStarts == 1) && (Status == EFI_NOT_FOUND) && (strstr (mLog, "\\missing: Not Found") != NULL), "efi default: %d efi starts, %s", mEfiStarts, StatusName (Status));
  CHECK ((mEfiDevice == (EFI_HANDLE)&mPadEntry) && (strcmp (mEfiPath, "\\tool.efi") == 0), "efi default: path %s", mEfiPath);
  CHECK (strcmp (mEfiOptions, "-v x") == 0, "efi default: options '%s'", mEfiOptions);
  CHECK (mEndOfDxeSignals == 1, "efi default: %d EndOfDxe signals", mEndOfDxeSignals);

  NewRoot ();
  WriteEntry ("tool", "efi /missing.efi\n");
  Status = Run ("efi missing", &Started);
  CHECK ((mEfiStarts == 0) && (Status == EFI_NOT_FOUND) && (strstr (mLog, "\\missing.efi: Not Found") != NULL), "efi missing: %d efi starts, %s", mEfiStarts, StatusName (Status));

  NewRoot ();
  WriteEntry ("tool", "efi /tool.efi\n");
  WriteText ("tool.efi", "MZtool");
  mBootResult = EFI_LOAD_ERROR;
  Run ("efi without options", &Started);
  CHECK ((mEfiStarts == 1) && (mEfiImage.LoadOptions == NULL) && (mEfiOptions[0] == '\0'), "efi without options: '%s'", mEfiOptions);
  mBootResult = EFI_SUCCESS;
}

STATIC
void
TestUki (
  void
  )
{
  STATIC CONST struct {
    UINT32        Revision;
    const char    *Compatible;
  } Boards[] = {
    { 0,   "samsung,xrvst2-rev22" },
    { 22,  "samsung,xrvst2-rev22" },
    { 24,  "samsung,xrvst2-rev22" },
    { 25,  "samsung,xrvst2-rev25" },
    { 255, "samsung,xrvst2-rev25" }
  };
  BOOLEAN     Started;
  EFI_STATUS  Status;
  UINTN       Index;

  for (Index = 0; Index < ARRAY_SIZE (Boards); Index++) {
    NewRoot ();
    WriteText ("u", "UKI");
    WriteText ("a", "AA");
    WriteEntry ("uki", "uki /u\ninitrd /a\noptions root=x\n");
    mFakeRevision    = Boards[Index].Revision;
    mFakeBoardStatus = EFI_SUCCESS;
    Run ("uki", &Started);
    CHECK (Started && (strcmp (mBoots[0].Kernel, "UKI") == 0), "uki revision %u: booted %s", Boards[Index].Revision, mBoots[0].Kernel);
    CHECK (strcmp (mBoots[0].Compatible, Boards[Index].Compatible) == 0, "uki revision %u: %s", Boards[Index].Revision, mBoots[0].Compatible);
    CHECK (strcmp (mBoots[0].Path, "\\u") == 0, "uki revision %u: path '%s'", Boards[Index].Revision, mBoots[0].Path);
    CHECK ((mBoots[0].InitrdSize == 2) && (strstr (mBoots[0].CommandLine, "root=x") == mBoots[0].CommandLine), "uki revision %u: initrd %zu, '%s'", Boards[Index].Revision, (size_t)mBoots[0].InitrdSize, mBoots[0].CommandLine);
  }

  mFakeRevision = 24;
  NewRoot ();
  WriteText ("u", "UKI");
  WriteEntry ("uki", "uki /u\n");
  Status = Run ("uki without board info", &Started);
  CHECK (!Started && (Status == EFI_NOT_FOUND) && (strstr (mLog, "board device tree: Not Found") != NULL), "uki without board info: %s", StatusName (Status));

  NewRoot ();
  WriteText ("u", "UKI");
  WriteEntry ("uki", "uki /u\n");
  mFakeBoardStatus = EFI_SUCCESS;
  mFilePathFails   = TRUE;
  Status           = Run ("uki without a file path", &Started);
  mFilePathFails   = FALSE;
  CHECK (!Started && (mBootCount == 0) && (strstr (mLog, "entry uki: \\u: 0x8000000000000009") != NULL), "uki without a file path: %s, %d boots", StatusName (Status), (int)mBootCount);

  NewRoot ();
  WriteText ("u", "UKI");
  WriteEntry ("a-both", "uki /u\nlinux /u\n");
  WriteEntry ("b-tool", "uki /u\nefi /u\n");
  Status = Run ("uki with another image", &Started);
  CHECK (!Started && EFI_ERROR (Status) && (strstr (mLog, "needs either linux, uki or efi") != NULL), "uki with another image: %s", StatusName (Status));
}

STATIC
void
TestPanelOptions (
  void
  )
{
  BOOLEAN  Started;
  char     Long[MAX_COMMAND_LINE + 32];

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions root=x msm_drm.dsi_display1=MINE: msm_drm.lcd_id1=1\n");
  mPanelText = " msm_drm.dsi_display0=P0: msm_drm.dsi_display1=P1: msm_drm.lcd_id=AABBCC msm_drm.lcd_id1=DDEEFF";
  Run ("panel options", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "root=x msm_drm.dsi_display1=MINE: msm_drm.lcd_id1=1 msm_drm.dsi_display0=P0: msm_drm.lcd_id=AABBCC") == 0), "panel options: '%s'", mBoots[0].CommandLine);
  CHECK (strstr (mLog, "2 options added, 2 already in the entry") != NULL, "panel options: log %s", mLog);
  CHECK (strstr (mLog, "AABBCC") == NULL, "panel options: a value in the log");

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\n");
  mPanelText = " msm_drm.dsi_display0=P0:";
  Run ("panel options alone", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "msm_drm.dsi_display0=P0:") == 0), "panel options alone: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1\n");
  Run ("no panel variable", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "DisplayPanelConfiguration: Not Found") != NULL), "no panel variable: '%s'", mBoots[0].CommandLine);

  mBootCount = 0;
  mPanelText = " msm_drm.dsi_display0=P0:\t";
  Run ("panel options not printable", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "not printable") != NULL), "panel options not printable: '%s'", mBoots[0].CommandLine);

  mBootCount = 0;
  mPanelText = " msm_drm.dsi_display0=\"P0: -- x";
  Run ("panel options with an unterminated quote", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "unterminated quote, ignored") != NULL), "panel options with an unterminated quote: '%s'", mBoots[0].CommandLine);

  mBootCount = 0;
  mPanelText = " \"a=2 3\" msm_drm.dsi_display0=\"P0: x\"";
  Run ("panel options with quotes", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1 msm_drm.dsi_display0=\"P0: x\"") == 0), "panel options with quotes: '%s'", mBoots[0].CommandLine);

  mBootCount = 0;
  memset (Long, 'x', 300);
  Long[0]    = ' ';
  Long[300]  = '\0';
  mPanelText = Long;
  Run ("panel options too long", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "Buffer Too Small") != NULL), "panel options too long: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  memset (Long, 'x', sizeof (Long));
  memcpy (Long, "linux /k\noptions ", 17);
  Long[17 + 2040] = '\n';
  Long[17 + 2041] = '\0';
  WriteEntry ("x", Long);
  mPanelText = " msm_drm.dsi_display0=P0:";
  Run ("panel options no room", &Started);
  CHECK (
    !Started && (mBootCount == 0) && (strstr (mLog, "DisplayPanelConfiguration: no room for its options") != NULL) &&
    (strstr (mLog, "entry x: no room for XrBoot's options in 2047 characters") != NULL),
    "panel options no room: log %s",
    mLog
    );

  NewRoot ();
  WriteEntry ("tool", "efi /tool.efi\noptions -v\n");
  WriteText ("tool.efi", "MZtool");
  mPanelText = " msm_drm.dsi_display0=P0:";
  Run ("panel options efi", &Started);
  CHECK ((mEfiStarts == 1) && (strcmp (mEfiOptions, "-v") == 0), "panel options efi: '%s'", mEfiOptions);
}

STATIC
void
TestLimits (
  void
  )
{
  BOOLEAN     Started;
  EFI_STATUS  Status;
  char        Id[32];
  char        Long[FAT_PATH];
  char        Text[FAT_PATH + 16];
  size_t      Longest;
  int         Index;

  NewRoot ();
  WriteText ("k", "K");
  for (Index = 0; Index < 40; Index++) {
    snprintf (Id, sizeof (Id), "e%02d", Index);
    WriteEntry (Id, "linux /k\n");
  }

  Run ("many entries", &Started);
  CHECK (Started && (strstr (mLog, "32 entries") != NULL), "many entries: log %s", mLog);

  NewRoot ();
  mLabel = "OTHER";
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\n");
  Status = Run ("wrong label", &Started);
  CHECK (!Started && (Status == EFI_NOT_FOUND), "wrong label: %s", StatusName (Status));

  NewRoot ();
  memcpy (mPadEntry.PartitionName, L"other", sizeof (L"other"));
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\n");
  Run ("any partition name", &Started);
  CHECK (Started, "any partition name: not booted");
  memcpy (mPadEntry.PartitionName, L"pad", sizeof (L"pad"));

  NewRoot ();
  Status = Run ("nothing", &Started);
  CHECK (!Started && (Status == EFI_NOT_FOUND) && (mBootCount == 0), "nothing: %s", StatusName (Status));

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\n");
  WriteText ("dtb", "not a dtb");
  mBootResult = EFI_SUCCESS;
  Status      = Run ("bad dtb", &Started);
  CHECK (!Started && (Status == EFI_NOT_FOUND), "bad dtb: %s", StatusName (Status));

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("good", "linux /k\n");
  WriteText ("loader/loader.conf", "default removed-kernel\n");
  Run ("stale default", &Started);
  CHECK (Started && (mBootCount == 1) && (strstr (mLog, "default removed-kernel: no such entry, using good") != NULL), "stale default: log %s", mLog);

  Longest = FAT_PATH - sizeof ("X:\\loader\\entries\\.conf");
  NewRoot ();
  WriteText ("k", "K");
  WriteText ("long", "KLONG");
  memset (Long, 'a', Longest);
  Long[Longest] = '\0';
  WriteEntry (Long, "linux /long\n");
  WriteEntry ("short", "linux /k\n");
  snprintf (Text, sizeof (Text), "%s\n", Long);
  WriteText ("loader/oneshot", Text);
  Run ("longest name one-shot", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KLONG") == 0), "longest name one-shot: booted %s", mBoots[0].Kernel);

  mBootCount = 0;
  snprintf (Text, sizeof (Text), "default %s\n", Long);
  WriteText ("loader/loader.conf", Text);
  Run ("longest name default", &Started);
  CHECK (Started && (strcmp (mBoots[0].Kernel, "KLONG") == 0), "longest name default: booted %s", mBoots[0].Kernel);

  NewRoot ();
  WriteText ("k", "K");
  memset (Long, 'a', Longest + 1);
  Long[Longest + 1] = '\0';
  WriteEntry (Long, "linux /k\n");
  Run ("name over the path limit", &Started);
  CHECK (!Started && (strstr (mLog, ": unreadable") != NULL), "name over the path limit: log %s", mLog);
}

STATIC
void
TestHelpers (
  void
  )
{
  STATIC CONST CHAR8  *Ordered[] = {
    "122.1", "123~rc1-1", "123", "123-a", "123-a.1", "123-1", "123-1.1", "123^post1", "123.a-1", "123.1-1", "123a-1", "124-1"
  };
  UINTN               Index;

  CHECK (MatchGlob ("ubuntu-*", "ubuntu-5.10"), "glob 1");
  CHECK (MatchGlob ("UBUNTU-*", "ubuntu-5.10"), "glob 2");
  CHECK (!MatchGlob ("ubuntu-*", "dev-ubuntu-5"), "glob 3");
  CHECK (MatchGlob ("*", ""), "glob 4");
  CHECK (MatchGlob ("a?c*", "abcdef"), "glob 5");
  CHECK (!MatchGlob ("a?c", "ac"), "glob 6");
  CHECK (MatchGlob ("*-*-*", "a-b-c"), "glob 7");
  CHECK (!MatchGlob ("abc", "abcd"), "glob 8");
  CHECK (CompareVersions ("5.10.240-10", "5.10.240-2") > 0, "version 1");
  CHECK (CompareVersions ("6.1", "5.10") > 0, "version 2");
  CHECK (CompareVersions ("1.02", "1.2") == 0, "version 3");
  CHECK (CompareVersions ("1.2", "1.2a") < 0, "version 4");
  CHECK (CompareVersions ("", "") == 0, "version 5");
  CHECK (CompareVersions ("6.12", "6.12~rc1") > 0, "version 6");
  CHECK (CompareVersions ("6.18.0-1", "6.18.0-rc3") > 0, "version 7");
  CHECK (CompareVersions ("123_a", "123a") == 0, "version 8");
  for (Index = 1; Index < ARRAY_SIZE (Ordered); Index++) {
    CHECK (CompareVersions (Ordered[Index - 1], Ordered[Index]) < 0, "version order %s < %s", Ordered[Index - 1], Ordered[Index]);
    CHECK (CompareVersions (Ordered[Index], Ordered[Index - 1]) > 0, "version order %s > %s", Ordered[Index], Ordered[Index - 1]);
  }
}

STATIC
void
TestSha256 (
  void
  )
{
  static const struct {
    const char    *Text;
    size_t        Repeat;
    const char    *Digest;
  } Vectors[] = {
    { "", 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
    { "abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
    { "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
    { "a", 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" },
    { "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcd", 3, "" },
  };
  SHA256_CONTEXT  Context;
  UINT8           Digest[SHA256_DIGEST_SIZE];
  UINT8           Whole[SHA256_DIGEST_SIZE];
  char            Hex[65];
  size_t          Index;
  size_t          Round;
  size_t          Byte;
  char            *Joined;

  for (Index = 0; Index < ARRAY_SIZE (Vectors); Index++) {
    Sha256Init (&Context);
    for (Round = 0; Round < Vectors[Index].Repeat; Round++) {
      Sha256Update (&Context, Vectors[Index].Text, strlen (Vectors[Index].Text));
    }

    Sha256Final (&Context, Digest);
    if (Vectors[Index].Digest[0] == '\0') {
      Joined = calloc (Vectors[Index].Repeat, strlen (Vectors[Index].Text) + 1);
      for (Round = 0; Round < Vectors[Index].Repeat; Round++) {
        strcat (Joined, Vectors[Index].Text);
      }

      Sha256Init (&Context);
      for (Byte = 0; Joined[Byte] != '\0'; Byte++) {
        Sha256Update (&Context, Joined + Byte, 1);
      }

      Sha256Final (&Context, Whole);
      free (Joined);
      CHECK (memcmp (Digest, Whole, sizeof (Digest)) == 0, "sha256 chunking of a 63-byte block");
      continue;
    }

    for (Byte = 0; Byte < sizeof (Digest); Byte++) {
      sprintf (Hex + Byte * 2, "%02x", Digest[Byte]);
    }

    CHECK (strcmp (Hex, Vectors[Index].Digest) == 0, "sha256 vector %zu: %s", Index, Hex);
  }
}

STATIC
void
TestVbmeta (
  const char  *VbmetaPath,
  const char  *DtboPath,
  const char  *DigestPath
  )
{
  KM_ROOT     Root;
  EFI_STATUS  Status;
  FILE        *Stream;
  char        Want[80];
  char        Have[80];
  size_t      Byte;

  NewRoot ();
  AddPart ("vbmeta", VbmetaPath);
  AddPart ("dtbo", DtboPath);
  Status = ReadVerifiedBootRoot (&Root);
  CHECK (Status == EFI_SUCCESS, "vbmeta: %s, log %s", StatusName (Status), mLog);
  CHECK (Root.SecurityPatch == 0x29A2, "vbmeta: patch 0x%x", Root.SecurityPatch);
  CHECK (
    (Root.OsVersion == 140000) && (Root.OsPatchLevel == 202602) && (Root.VendorPatchLevel == 20260205),
    "vbmeta: levels %u,%u,%u",
    Root.OsVersion,
    Root.OsPatchLevel,
    Root.VendorPatchLevel
    );
  Stream = fopen (DigestPath, "r");
  CHECK ((Stream != NULL) && (fscanf (Stream, "%64s", Want) == 1), "vbmeta: digest file");
  if (Stream != NULL) {
    fclose (Stream);
  }

  for (Byte = 0; Byte < sizeof (Root.Vbh); Byte++) {
    sprintf (Have + Byte * 2, "%02x", Root.Vbh[Byte]);
  }

  CHECK (strcmp (Have, Want) == 0, "vbmeta: vbh %s, want %s", Have, Want);
  CHECK (memcmp (Root.KeyDigest, Root.RotDigest, sizeof (Root.KeyDigest)) != 0, "vbmeta: key and rot digests equal");
  for (Byte = 0; Byte < sizeof (Root.KeyDigest); Byte++) {
    printf ("%02x", Root.KeyDigest[Byte]);
  }

  printf (" key digest\n");
  for (Byte = 0; Byte < sizeof (Root.RotDigest); Byte++) {
    printf ("%02x", Root.RotDigest[Byte]);
  }

  printf (" rot digest\n");

  NewRoot ();
  AddPart ("vbmeta", VbmetaPath);
  Status = ReadVerifiedBootRoot (&Root);
  CHECK (Status == EFI_NOT_FOUND, "vbmeta without dtbo: %s", StatusName (Status));

  NewRoot ();
  AddPart ("vbmeta", DtboPath);
  Status = ReadVerifiedBootRoot (&Root);
  CHECK (EFI_ERROR (Status), "dtbo as vbmeta: %s", StatusName (Status));

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\n");
  AddPart ("vbmeta", VbmetaPath);
  AddPart ("dtbo", DtboPath);
  {
    BOOLEAN  Started;

    Run ("entry with vbmeta", &Started);
    CHECK (Started && mBoots[0].HasKmRoot, "entry with vbmeta: no root of trust");
    CHECK (Started && (strcmp (mBoots[0].CommandLine, "rd.galaxyxr.keymint=140000,202602,20260205") == 0), "entry with vbmeta: '%s'", mBoots[0].CommandLine);
  }
}

STATIC
void
WriteDts (
  const char  *Name,
  const char  *Source
  )
{
  char  Command[1200];
  FILE  *Pipe;

  WriteData (Name, "", 0);
  snprintf (Command, sizeof (Command), "dtc -@ -q -I dts -O dtb -o '%s/%s' -", mRoot, Name);
  Pipe = popen (Command, "w");
  fputs (Source, Pipe);
  CHECK (pclose (Pipe) == 0, "dtc %s", Name);
}

STATIC
HYP_OVERLAY
CompileOverlay (
  const char  *Source
  )
{
  char  Path[1024];
  void  *Data;
  FILE  *Stream;
  long  Size;

  WriteDts ("hyp.dtbo", Source);
  snprintf (Path, sizeof (Path), "%s/hyp.dtbo", mRoot);
  Stream = fopen (Path, "rb");
  fseek (Stream, 0, SEEK_END);
  Size = ftell (Stream);
  rewind (Stream);
  Data = malloc (Size);
  CHECK (fread (Data, 1, Size, Stream) == (size_t)Size, "read hyp.dtbo");
  fclose (Stream);
  return (HYP_OVERLAY){ Data, (UINTN)Size };
}

STATIC
EFI_STATUS
LoadTree (
  const char  *Name,
  CHAR16      *Path,
  UINT8       **Dtb
  )
{
  EFI_FILE_PROTOCOL  *Root;
  UINTN              Size;
  long               Pools;
  long               Files;
  EFI_STATUS         Status;

  *Dtb  = NULL;
  Size  = 0;
  Pools = mPools;
  Files = mFiles;
  OpenVolume (&mFileSystem, &Root);
  Status = LoadDeviceTree (Root, Path, NULL, 0, Dtb, &Size);
  Root->Close (Root);
  CHECK (mPools == Pools + (EFI_ERROR (Status) ? 0 : 1), "%s: %ld pool buffers leaked", Name, mPools - Pools);
  CHECK (mFiles == Files, "%s: %ld file handles left open", Name, mFiles - Files);
  CHECK (EFI_ERROR (Status) || (FdtTotalSize (*Dtb) == Size), "%s: size %zu", Name, (size_t)Size);
  return Status;
}

STATIC
BOOLEAN
IsFile (
  const UINT8  *Dtb,
  const char   *Name
  )
{
  char    Path[1024];
  UINT8   Data[65536];
  FILE    *Stream;
  size_t  Size;

  snprintf (Path, sizeof (Path), "%s/%s", mRoot, Name);
  Stream = fopen (Path, "rb");
  Size   = fread (Data, 1, sizeof (Data), Stream);
  fclose (Stream);
  return (FdtTotalSize (Dtb) == Size) && (memcmp (Dtb, Data, Size) == 0);
}

STATIC
const char *
Prop (
  const void  *Dtb,
  const char  *Path,
  const char  *Name
  )
{
  const char  *Value;

  Value = (FdtPathOffset (Dtb, Path) >= 0) ? FdtGetProp (Dtb, FdtPathOffset (Dtb, Path), Name, NULL) : NULL;
  return (Value != NULL) ? Value : "(none)";
}

STATIC
BOOLEAN
HasBytes (
  const void   *Dtb,
  const char   *Path,
  const char   *Name,
  const UINT8  *Expected,
  int          Size
  )
{
  const UINT8  *Value;
  int          Length;

  Value = (FdtPathOffset (Dtb, Path) >= 0) ? FdtGetProp (Dtb, FdtPathOffset (Dtb, Path), Name, &Length) : NULL;
  return (Value != NULL) && (Length == Size) && (memcmp (Value, Expected, Size) == 0);
}

STATIC
UINTN
TruncatedTree (
  OUT UINT8  *Blob
  )
{
  static const UINT8  Struct[] = {
    0, 0, 0, 1, 0, 0, 0, 0,
    0, 0, 0, 3, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0x02, 0x89, 0, 1, 0, 0,
    0, 0, 0, 1, 'a', 'b', 0
  };
  static const char   Strings[] = "qcom,msm-id";
  UINT32              Header[10];
  UINTN               Index;

  Header[0] = FDT_MAGIC;
  Header[1] = 56 + sizeof (Strings) + sizeof (Struct);
  Header[2] = 56 + sizeof (Strings);
  Header[3] = 56;
  Header[4] = 40;
  Header[5] = 17;
  Header[6] = 16;
  Header[7] = 0;
  Header[8] = sizeof (Strings);
  Header[9] = sizeof (Struct);
  for (Index = 0; Index < ARRAY_SIZE (Header); Index++) {
    Header[Index] = SwapBytes32 (Header[Index]);
  }

  memset (Blob, 0, 56);
  memcpy (Blob, Header, sizeof (Header));
  memcpy (Blob + 56, Strings, sizeof (Strings));
  memcpy (Blob + 56 + sizeof (Strings), Struct, sizeof (Struct));
  return 56 + sizeof (Strings) + sizeof (Struct);
}

STATIC
void
TestBrokenTrees (
  void
  )
{
  UINT8        Blob[128];
  UINT8        *Dtb;
  UINTN        Size;
  HYP_OVERLAY  Hyp;
  void         *Short;
  void         *Tiny;
  EFI_STATUS   Status;

  NewRoot ();
  Size   = TruncatedTree (Blob);
  WriteData ("truncated.dtb", Blob, Size);
  Status = LoadTree ("truncated tree", L"\\truncated.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && IsFile (Dtb, "truncated.dtb"), "truncated tree: %s", StatusName (Status));
  CHECK (strstr (mLog, "device tree: 0 hypervisor overlays: Compromised Data") != NULL, "truncated tree: log %s", mLog);
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  WriteDts ("base.dtb", "/dts-v1/;\n/ {\n\tmodel = \"Base\";\n};\n");
  mFakeHyp[0]   = (HYP_OVERLAY){ Blob, Size };
  mFakeHypCount = 1;
  mLogUsed      = 0;
  Status        = LoadTree ("truncated hypervisor overlay", L"\\base.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && IsFile (Dtb, "base.dtb"), "truncated hypervisor overlay: %s", StatusName (Status));
  CHECK (strstr (mLog, "device tree: 1 hypervisor overlays: Compromised Data") != NULL, "truncated hypervisor overlay: log %s", mLog);
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  Hyp = CompileOverlay ("/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/\"; __overlay__ { hypervisor { compatible = \"qcom,gunyah-hypervisor\"; }; }; };\n};\n");
  CHECK (FdtTotalSize (Hyp.Data) > 160, "hypervisor overlay of %u bytes", FdtTotalSize (Hyp.Data));
  Short = malloc (160);
  Tiny  = malloc (16);
  memcpy (Short, Hyp.Data, 160);
  memcpy (Tiny, Hyp.Data, 16);
  mFakeHyp[0]   = (HYP_OVERLAY){ Short, 160 };
  mFakeHyp[1]   = (HYP_OVERLAY){ Tiny, 16 };
  mFakeHyp[2]   = Hyp;
  mFakeHypCount = 3;
  mLogUsed      = 0;
  Status        = LoadTree ("hypervisor overlays past their size", L"\\base.dtb", &Dtb);
  CHECK (
    !EFI_ERROR (Status) && (strstr (mLog, "hypervisor overlay 0: no device tree in its 0xa0 bytes, skipped") != NULL) &&
    (strstr (mLog, "hypervisor overlay 1: no device tree in its 0x10 bytes, skipped") != NULL) &&
    (strstr (mLog, "device tree: 1 hypervisor overlays: Success") != NULL),
    "hypervisor overlays past their size: %s",
    StatusName (Status)
    );
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/hypervisor", "compatible"), "qcom,gunyah-hypervisor") == 0, "hypervisor overlays past their size: the valid one not applied");
    gBS->FreePool (Dtb);
  }

  WriteText ("broken.dtb", "broken");
  Status = LoadTree ("broken file", L"\\broken.dtb", &Dtb);
  CHECK (Status == EFI_COMPROMISED_DATA, "broken file: %s", StatusName (Status));
  Status = LoadTree ("missing file", L"\\none", &Dtb);
  CHECK (Status == EFI_NOT_FOUND, "missing file: %s", StatusName (Status));
  WriteDts ("dtbs/base.dtb", "/dts-v1/;\n/ {\n\tmodel = \"Base\";\n};\n");
  Status = LoadTree ("directory", L"\\dtbs", &Dtb);
  CHECK (EFI_ERROR (Status), "directory: %s", StatusName (Status));

  free (Short);
  free (Tiny);
  free ((void *)Hyp.Data);
  mFakeHypCount = 0;
}

STATIC
HYP_OVERLAY
WritePhandleTrees (
  const char  *Phandle
  )
{
  char  Source[1024];

  snprintf (
    Source,
    sizeof (Source),
    "/dts-v1/;\n/ {\n\tbig: big { phandle = <%s>; };\n\tsmall: small { };\n\tuser { ref = <&small>; };\n};\n",
    Phandle
    );
  WriteDts ("base.dtb", Source);
  return CompileOverlay (
           "/dts-v1/;\n/plugin/;\n/ {\n"
           "\tfragment@0 { target = <&big>; __overlay__ { merged = <1>; local: local { }; other { ref = <&local>; }; }; };\n};\n"
           );
}

STATIC
void
TestPhandles (
  void
  )
{
  static const UINT8  Local[4] = { 0x80, 0, 0, 1 };
  UINT8               *Dtb;
  EFI_STATUS          Status;

  NewRoot ();
  mFakeHyp[0]   = WritePhandleTrees ("0x80000000");
  mFakeHypCount = 1;
  Status        = LoadTree ("sparse phandle", L"\\base.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status), "sparse phandle: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/big", "merged"), "(none)") != 0, "sparse phandle: fragment not applied");
    CHECK (HasBytes (Dtb, "/big/local", "phandle", Local, sizeof (Local)) && HasBytes (Dtb, "/big/other", "ref", Local, sizeof (Local)), "sparse phandle: local phandle not moved past the base's");
    gBS->FreePool (Dtb);
  }

  free ((void *)mFakeHyp[0].Data);
  NewRoot ();
  mFakeHyp[0]   = WritePhandleTrees ("0xfffffffe");
  mFakeHypCount = 1;
  Status        = LoadTree ("phandle overflow", L"\\base.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && IsFile (Dtb, "base.dtb"), "phandle overflow: %s", StatusName (Status));
  CHECK (strstr (mLog, "device tree: 1 hypervisor overlays: Compromised Data") != NULL, "phandle overflow: log %s", mLog);
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  free ((void *)mFakeHyp[0].Data);
  NewRoot ();
  mFakeHyp[0]   = WritePhandleTrees ("0xfffffffd");
  mFakeHypCount = 1;
  Status        = LoadTree ("highest phandle", L"\\base.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && (strcmp (Prop (Dtb, "/big", "merged"), "(none)") != 0), "highest phandle: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  free ((void *)mFakeHyp[0].Data);
  mFakeHypCount = 0;
}

STATIC
void
TestAliases (
  void
  )
{
  static const UINT8  Cells[7][4] = {
    { 0, 0, 0, 1 }, { 0, 0, 0, 2 }, { 0, 0, 0, 3 }, { 0, 0, 0, 4 }, { 0, 0, 0, 5 }, { 0, 0, 0, 6 }, { 0, 0, 0, 7 }
  };
  UINT8               *Dtb;
  HYP_OVERLAY         Hyp;
  EFI_STATUS          Status;

  NewRoot ();
  WriteDts (
    "base.dtb",
    "/dts-v1/;\n/ {\n"
    "\taliases { chip = \"/soc\"; relative = \"soc\"; slash = \"/soc/\"; gone = \"/gone\"; };\n"
    "\t__symbols__ { tick = \"chip/timer\"; };\n"
    "\tsoc { timer { phandle = <0x10>; }; };\n};\n"
    );
  Hyp = CompileOverlay (
          "/dts-v1/;\n/plugin/;\n/ {\n"
          "\tfragment@0 { target-path = \"chip\"; __overlay__ { a = <1>; }; };\n"
          "\tfragment@1 { target-path = \"chip//timer\"; __overlay__ { b = <2>; }; };\n"
          "\tfragment@2 { target-path = \"relative\"; __overlay__ { c = <3>; }; };\n"
          "\tfragment@3 { target-path = \"slash\"; __overlay__ { d = <4>; }; };\n"
          "\tfragment@4 { target-path = \"gone/timer\"; __overlay__ { e = <5>; }; };\n"
          "\tfragment@5 { target-path = \"soc\"; __overlay__ { f = <6>; }; };\n"
          "\tfragment@6 { target = <&tick>; __overlay__ { g = <7>; }; };\n};\n"
          );
  mFakeHyp[0]   = Hyp;
  mFakeHypCount = 1;
  mLogUsed      = 0;
  Status        = LoadTree ("aliases", L"\\base.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status), "aliases: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (HasBytes (Dtb, "/soc", "a", Cells[0], 4), "aliases: an alias as the path");
    CHECK (HasBytes (Dtb, "/soc/timer", "b", Cells[1], 4), "aliases: a path below an alias");
    CHECK (HasBytes (Dtb, "/soc", "c", Cells[2], 4), "aliases: a relative alias value, walked from the root");
    CHECK (HasBytes (Dtb, "/soc/timer", "g", Cells[6], 4), "aliases: a symbol path through an alias");
    CHECK ((strcmp (Prop (Dtb, "/soc", "d"), "(none)") == 0) && (strstr (mLog, "fragment@3: no slash, skipped") != NULL), "aliases: a value ending in / found a node");
    CHECK (strstr (mLog, "fragment@4: no gone/timer, skipped") != NULL, "aliases: an alias to nothing");
    CHECK ((strcmp (Prop (Dtb, "/soc", "f"), "(none)") == 0) && (strstr (mLog, "fragment@5: no soc, skipped") != NULL), "aliases: a node name taken as an alias");
    gBS->FreePool (Dtb);
  }

  free ((void *)Hyp.Data);
  mFakeHypCount = 0;
}

STATIC
void
TestDeviceTree (
  void
  )
{
  static const UINT8  Irq[12]   = { 0, 0, 0, 0, 0, 0, 0x03, 0xA2, 0, 0, 0, 1 };
  static const UINT8  Own[12]   = { 0, 0, 0, 0, 0, 0, 0, 0x07, 0, 0, 0, 4 };
  static const UINT8  Queues[4] = { 0, 0, 0, 2 };
  UINT8               *Dtb;
  HYP_OVERLAY         Hyp;
  BOOLEAN             Started;
  EFI_STATUS          Status;

  NewRoot ();
  Hyp = CompileOverlay (
          "/dts-v1/;\n/plugin/;\n/ {\n\tmodel = \"Hypervisor\";\n"
          "\tfragment@0 { target-path = \"/\"; __overlay__ { hyp: hypervisor { compatible = \"qcom,gunyah-hypervisor\"; }; }; };\n"
          "\tfragment@1 { target = <&arch_timer>; __overlay__ { always-on; }; };\n"
          "\tfragment@2 { target-path = \"/firmware/qcom_scm\"; __overlay__ { compatible = \"qcom,scm-v1.1\", \"qcom,scm\";\n"
          "\t\tqcom,max-queues = <2>; interrupts = <0 930 1>; }; };\n"
          "\tfragment@3 { target-path = \"/\"; __overlay__ { both { a = <&intc>; b = <&missing>; }; }; };\n"
          "\tfragment@4 { target-path = \"/soc/qcom,wdt@17410000\"; __overlay__ { status = \"disabled\"; }; };\n};\n"
          );
  mFakeHyp[0]   = Hyp;
  mFakeHypCount = 1;
  WriteDts (
    "upstream.dtb",
    "/dts-v1/;\n/ {\n\tmodel = \"Upstream\";\n\tfirmware { scm { compatible = \"qcom,scm-halliday\", \"qcom,scm\"; }; };\n"
    "\ttimer { compatible = \"arm,armv8-timer\"; };\n};\n"
    );
  Status = LoadTree ("upstream tree", L"\\upstream.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status), "upstream tree: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/", "model"), "Upstream") == 0, "upstream tree: model %s", Prop (Dtb, "/", "model"));
    CHECK (strcmp (Prop (Dtb, "/hypervisor", "compatible"), "qcom,gunyah-hypervisor") == 0, "upstream tree: no hypervisor node");
    CHECK (strcmp (Prop (Dtb, "/firmware/scm", "compatible"), "qcom,scm-halliday") == 0, "upstream tree: compatible %s", Prop (Dtb, "/firmware/scm", "compatible"));
    CHECK (HasBytes (Dtb, "/firmware/scm", "interrupts", Irq, sizeof (Irq)), "upstream tree: no interrupts");
    CHECK (HasBytes (Dtb, "/firmware/scm", "qcom,max-queues", Queues, sizeof (Queues)), "upstream tree: no qcom,max-queues");
    CHECK (FdtPathOffset (Dtb, "/firmware/qcom_scm") < 0, "upstream tree: qcom_scm created");
    CHECK (strcmp (Prop (Dtb, "/timer", "always-on"), "(none)") != 0, "upstream tree: no always-on");
    CHECK (strcmp (Prop (Dtb, "/timer", "phandle"), "(none)") == 0, "upstream tree: the timer got a phandle");
    CHECK (FdtPathOffset (Dtb, "/both") < 0, "upstream tree: a fragment with a missing label applied");
    gBS->FreePool (Dtb);
  }

  CHECK (strstr (mLog, "overlay 0 fragment@1: no symbol arch_timer, node timer used") != NULL, "upstream tree: log %s", mLog);
  CHECK (strstr (mLog, "overlay 0 fragment@2: no /firmware/qcom_scm, node scm filled") != NULL, "upstream tree: log %s", mLog);
  CHECK (strstr (mLog, "overlay 0 fragment@4: no /soc/qcom,wdt@17410000, skipped") != NULL, "upstream tree: log %s", mLog);
  CHECK (strstr (mLog, "device tree: 1 hypervisor overlays: Success") != NULL, "upstream tree: log %s", mLog);

  mLogUsed = 0;
  WriteDts (
    "own.dtb",
    "/dts-v1/;\n/ {\n\tfirmware { scm { compatible = \"qcom,scm\"; interrupts = <0 7 4>; }; };\n};\n"
    );
  Status = LoadTree ("own interrupts", L"\\own.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && HasBytes (Dtb, "/firmware/scm", "interrupts", Own, sizeof (Own)), "own interrupts: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  CHECK (strstr (mLog, "overlay 0 fragment@1: no symbol arch_timer, skipped") != NULL, "tree without a timer: log %s", mLog);

  mLogUsed = 0;
  WriteDts (
    "labels.dtb",
    "/dts-v1/;\n/ {\n\tfirmware { scm { compatible = \"qcom,scm-halliday\"; }; qcom_scm { compatible = \"qcom,scm\"; }; };\n"
    "\tarch_timer: timer { };\n\tintc: interrupt-controller { };\n};\n"
    );
  Status = LoadTree ("labelled tree", L"\\labels.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status), "labelled tree: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/timer", "always-on"), "(none)") != 0, "labelled tree: no always-on");
    CHECK (strcmp (Prop (Dtb, "/firmware/qcom_scm", "compatible"), "qcom,scm-v1.1") == 0, "labelled tree: compatible %s", Prop (Dtb, "/firmware/qcom_scm", "compatible"));
    CHECK (strcmp (Prop (Dtb, "/firmware/scm", "interrupts"), "(none)") == 0, "labelled tree: scm filled next to qcom_scm");
    CHECK (FdtPathOffset (Dtb, "/both") < 0, "labelled tree: a fragment with a missing label applied");
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "arch_timer"), "/timer") == 0, "labelled tree: symbol %s", Prop (Dtb, "/__symbols__", "arch_timer"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "hyp"), "(none)") == 0, "labelled tree: the overlay's symbol merged");
    gBS->FreePool (Dtb);
  }

  CHECK (strstr (mLog, "overlay 0 fragment@3: no symbol missing, skipped") != NULL, "labelled tree: log %s", mLog);

  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\ndevicetree /upstream.dtb\n");
  Run ("entry with a tree", &Started);
  CHECK (Started && (strcmp (mBoots[0].Dtb, "Upstream") == 0), "entry with a tree: %s", mBoots[0].Dtb);

  mFakeHypStatus = EFI_DEVICE_ERROR;
  mLogUsed       = 0;
  Status         = LoadTree ("no hypervisor", L"\\upstream.dtb", &Dtb);
  CHECK (!EFI_ERROR (Status) && IsFile (Dtb, "upstream.dtb"), "no hypervisor: %s", StatusName (Status));
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  CHECK (strstr (mLog, "device tree: 0 hypervisor overlays: Device Error") != NULL, "no hypervisor: log %s", mLog);
  mFakeHypStatus = EFI_SUCCESS;

  free ((void *)Hyp.Data);
  mFakeHypCount = 0;
}

STATIC
void
TestOverlayKey (
  void
  )
{
  static const struct {
    const char    *Name;
    const char    *Body;
    const char    *Log;
  } Refused[] = {
    { "missing overlay",               "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /a.dtbo /none.dtbo\n",  "entry x: \\none.dtbo: Not Found"                  },
    { "broken overlay",                "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /broken.dtbo\n",        "entry x: \\broken.dtbo: Compromised Data"         },
    { "overlay with an unknown label", "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /a.dtbo /label.dtbo\n", "overlay 1: no symbol nowhere\n"                   },
    { "overlay with a missing target", "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /target.dtbo\n",        "overlay 0 fragment@0: no /nothing\n"              },
    { "nine overlays",                 "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /a.dtbo /a.dtbo /a.dtbo /a.dtbo /a.dtbo /a.dtbo /a.dtbo /a.dtbo /a.dtbo\n", "entry x: bad devicetree-overlay" },
    { "overlay without a tree",        "uki /u\ndevicetree-overlay /a.dtbo\n",                                     "entry x: devicetree-overlay needs devicetree"     }
  };
  HYP_OVERLAY  Hyp;
  UINTN        Index;
  BOOLEAN      Started;

  NewRoot ();
  mFakeBoardStatus = EFI_SUCCESS;
  WriteText ("k", "K");
  WriteText ("u", "UKI");
  WriteText ("broken.dtbo", "broken");
  WriteDts ("tree.dtb", "/dts-v1/;\n/ {\n\tmodel = \"Base\";\n\tcompatible = \"base\";\n\tsoc: soc { };\n};\n");
  WriteDts ("a.dtbo", "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/\"; __overlay__ { model = \"A\"; compatible = \"a\"; }; };\n};\n");
  WriteDts ("b.dtbo", "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/\"; __overlay__ { model = \"B\"; }; };\n\tfragment@1 { target = <&soc>; __overlay__ { b; }; };\n};\n");
  WriteDts ("label.dtbo", "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target = <&nowhere>; __overlay__ { x; }; };\n};\n");
  WriteDts ("target.dtbo", "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/nothing\"; __overlay__ { x; }; };\n};\n");

  WriteEntry ("x", "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay /a.dtbo /b.dtbo\n");
  Run ("overlays", &Started);
  CHECK (Started && (strcmp (mBoots[0].Dtb, "B") == 0) && (strcmp (mBoots[0].Compatible, "a") == 0), "overlays: model %s, compatible %s", mBoots[0].Dtb, mBoots[0].Compatible);
  CHECK (strstr (mLog, "device tree: 2 overlays: Success") != NULL, "overlays: log %s", mLog);

  mBootCount = 0;
  WriteEntry ("x", "linux /k\ndevicetree /tree.dtb\ndevicetree-overlay  /b.dtbo\t/a.dtbo \ndevicetree-overlay\n");
  Run ("overlays in the other order", &Started);
  CHECK (Started && (strcmp (mBoots[0].Dtb, "A") == 0), "overlays in the other order: model %s", mBoots[0].Dtb);

  mBootCount = 0;
  WriteEntry ("x", "linux /k\ndevicetree-overlay /a.dtbo\ndevicetree /tree.dtb\ndevicetree-overlay /b.dtbo\n");
  Run ("overlays on two lines", &Started);
  CHECK (Started && (strcmp (mBoots[0].Dtb, "B") == 0) && (strcmp (mBoots[0].Compatible, "a") == 0), "overlays on two lines: model %s, compatible %s", mBoots[0].Dtb, mBoots[0].Compatible);

  Hyp = CompileOverlay (
          "/dts-v1/;\n/plugin/;\n/ {\n"
          "\tfragment@0 { target-path = \"/\"; __overlay__ { model = \"Hyp\"; }; };\n"
          "\tfragment@1 { target = <&soc>; __overlay__ { hyp; }; };\n};\n"
          );
  mFakeHyp[0]   = Hyp;
  mFakeHypCount = 1;
  mBootCount    = 0;
  mLogUsed      = 0;
  Run ("overlays before the hypervisor's", &Started);
  CHECK (Started && (strcmp (mBoots[0].Dtb, "Hyp") == 0) && (strcmp (mBoots[0].Compatible, "a") == 0), "overlays before the hypervisor's: model %s, compatible %s", mBoots[0].Dtb, mBoots[0].Compatible);
  CHECK ((strstr (mLog, "device tree: 1 hypervisor overlays: Success") != NULL) && (strstr (mLog, "no symbol") == NULL), "overlays before the hypervisor's: log %s", mLog);

  for (Index = 0; Index < ARRAY_SIZE (Refused); Index++) {
    mBootCount = 0;
    mLogUsed   = 0;
    WriteEntry ("x", Refused[Index].Body);
    Run (Refused[Index].Name, &Started);
    CHECK (!Started && (mBootCount == 0) && (strstr (mLog, Refused[Index].Log) != NULL), "%s: %d boots, log %s", Refused[Index].Name, (int)mBootCount, mLog);
  }

  free ((void *)Hyp.Data);
  mFakeHypCount = 0;
}

STATIC
EFI_STATUS
ApplySources (
  const char  *Name,
  const char  *Base,
  const char  *First,
  const char  *Second,
  BOOLEAN     Strict,
  UINT8       **Dtb
  )
{
  HYP_OVERLAY  Blobs[3];
  UINT8        *Overlays[2];
  UINTN        Count;
  UINTN        Index;
  UINTN        Size;
  long         Pools;
  EFI_STATUS   Status;

  Count    = (Second != NULL) ? 2 : 1;
  Blobs[0] = CompileOverlay (Base);
  Blobs[1] = CompileOverlay (First);
  if (Second != NULL) {
    Blobs[2] = CompileOverlay (Second);
  }

  for (Index = 0; Index < Count; Index++) {
    Overlays[Index] = (UINT8 *)Blobs[Index + 1].Data;
  }

  *Dtb     = NULL;
  mLogUsed = 0;
  mLog[0]  = '\0';
  Pools    = mPools;
  Status   = ApplyOverlays ((UINT8 *)Blobs[0].Data, Overlays, Count, Strict, Dtb, &Size);
  CHECK (mPools == Pools + (EFI_ERROR (Status) ? 0 : 1), "%s: %ld pool buffers leaked", Name, mPools - Pools);
  CHECK (EFI_ERROR (Status) || (FdtCheckHeader (*Dtb) == 0), "%s: bad tree", Name);
  for (Index = 0; Index <= Count; Index++) {
    free ((void *)Blobs[Index].Data);
  }

  return Status;
}

STATIC
void
TestEntryOverlays (
  void
  )
{
  static const char  Base[]       = "/dts-v1/;\n/ {\n\tsoc: soc { };\n\tfirmware { scm { status = \"disabled\"; }; };\n};\n";
  static const char  TimerBase[]  = "/dts-v1/;\n/ {\n\tlonger { compatible = \"arm,armv8-timer-mem\"; };\n\tshorter { compatible = \"arm,armv8\"; };\n"
                                    "\tsoc { timer { compatible = \"vendor,timer\", \"arm,armv8-timer\"; }; };\n};\n";
  static const char  TimerUsers[] = "/dts-v1/;\n/plugin/;\n/ {\n"
                                    "\tfragment@0 { target-path = \"/\"; __overlay__ { user { ref = <&arch_timer>; }; }; };\n"
                                    "\tfragment@1 { target = <&arch_timer>; __overlay__ { always-on; }; };\n"
                                    "\tfragment@2 { target-path = \"/\"; __overlay__ { target = <&arch_timer>; }; };\n};\n";
  static const struct {
    const char    *Name;
    const char    *Overlay;
    EFI_STATUS    Status;
    const char    *Log;
  } Refused[] = {
    { "content without a target",     "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { __overlay__ { z; }; };\n};\n",                                   EFI_NOT_FOUND,        "overlay 0 fragment@0: no target\n"             },
    { "target of two cells",          "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target = <1 2>; target-path = \"/soc\"; __overlay__ { z; }; };\n};\n", EFI_NOT_FOUND,  "overlay 0 fragment@0: no target\n"             },
    { "fixup of a missing fragment",  "/dts-v1/;\n/ {\n\tfragment@0 { target-path = \"/soc\"; __overlay__ { ref = <0xffffffff>; }; };\n\t__fixups__ { soc = \"/fragment@9/__overlay__:ref:0\"; };\n};\n", EFI_COMPROMISED_DATA, "" },
    { "fixup of a missing property",  "/dts-v1/;\n/ {\n\tfragment@0 { target-path = \"/soc\"; __overlay__ { ref = <0xffffffff>; }; };\n\t__fixups__ { soc = \"/fragment@0/__overlay__:none:0\"; };\n};\n", EFI_COMPROMISED_DATA, "" },
    { "downstream SCM node",          "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/firmware/qcom_scm\"; __overlay__ { status = \"okay\"; }; };\n};\n", EFI_NOT_FOUND, "overlay 0 fragment@0: no /firmware/qcom_scm\n" },
    { "symbol that is not a path",    "/dts-v1/;\n/ {\n\tfragment@0 { target-path = \"/soc\"; __overlay__ { z; }; };\n\t__symbols__ { bad = \"fragment@0/__overlay__\"; };\n};\n", EFI_COMPROMISED_DATA, "" },
    { "symbol of a missing fragment", "/dts-v1/;\n/ {\n\tfragment@0 { target-path = \"/soc\"; __overlay__ { z; }; };\n\t__symbols__ { bad = \"/fragment@9/__overlay__/z\"; };\n};\n", EFI_COMPROMISED_DATA, "" }
  };
  UINT8       *Dtb;
  UINTN       Index;
  UINTN       Mode;
  EFI_STATUS  Status;

  NewRoot ();
  for (Mode = 0; Mode < 2; Mode++) {
    Status = ApplySources (
               "label of a node with a phandle",
               "/dts-v1/;\n/ {\n\ta: a { deep: deep { }; };\n\tb { ref = <&a &deep>; };\n};\n",
               "/dts-v1/;\n/plugin/;\n/ {\n"
               "\tfragment@0 { target-path = \"/\"; __overlay__ { again: a { new; below: deep { }; fresh: fresh { }; }; }; };\n"
               "\tfragment@1 { target = <&again>; __overlay__ { c { ref = <&again &below &fresh>; }; }; };\n};\n",
               NULL,
               Mode == 0,
               &Dtb
               );
    CHECK (!EFI_ERROR (Status), "label of a node with a phandle: %s, log %s", StatusName (Status), mLog);
    if (!EFI_ERROR (Status)) {
      CHECK (memcmp (Prop (Dtb, "/b", "ref"), Prop (Dtb, "/a", "phandle"), sizeof (UINT32)) == 0, "label of a node with a phandle: the tree's reference, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/b", "ref") + sizeof (UINT32), Prop (Dtb, "/a/deep", "phandle"), sizeof (UINT32)) == 0, "label of a node with a phandle: the tree's deep reference, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/a/c", "ref"), Prop (Dtb, "/b", "ref"), 2 * sizeof (UINT32)) == 0, "label of a node with a phandle: the overlay's references, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/a/c", "ref") + 2 * sizeof (UINT32), Prop (Dtb, "/a/fresh", "phandle"), sizeof (UINT32)) == 0, "label of a node with a phandle: new node, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/a", "phandle"), Prop (Dtb, "/a/fresh", "phandle"), sizeof (UINT32)) != 0, "label of a node with a phandle: one phandle for two nodes");
      CHECK (strcmp (Prop (Dtb, "/a", "new"), "(none)") != 0, "label of a node with a phandle: not applied");
      gBS->FreePool (Dtb);
    }

    Status = ApplySources (
               "target labelled by a later fragment",
               "/dts-v1/;\n/ {\n\ta: a { deep: deep { }; };\n\tb { ref = <&a &deep>; };\n};\n",
               "/dts-v1/;\n/plugin/;\n/ {\n"
               "\tfragment@0 { target = <&again>; __overlay__ { below: deep { x; }; c { ref = <&again &below>; }; }; };\n"
               "\tfragment@1 { target-path = \"/\"; __overlay__ { again: a { new; }; }; };\n};\n",
               NULL,
               Mode == 0,
               &Dtb
               );
    CHECK (!EFI_ERROR (Status), "target labelled by a later fragment: %s, log %s", StatusName (Status), mLog);
    if (!EFI_ERROR (Status)) {
      CHECK (memcmp (Prop (Dtb, "/b", "ref"), Prop (Dtb, "/a", "phandle"), sizeof (UINT32)) == 0, "target labelled by a later fragment: the tree's reference, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/b", "ref") + sizeof (UINT32), Prop (Dtb, "/a/deep", "phandle"), sizeof (UINT32)) == 0, "target labelled by a later fragment: the tree's deep reference, mode %d", (int)Mode);
      CHECK (memcmp (Prop (Dtb, "/a/c", "ref"), Prop (Dtb, "/b", "ref"), 2 * sizeof (UINT32)) == 0, "target labelled by a later fragment: the overlay's references, mode %d", (int)Mode);
      CHECK (strcmp (Prop (Dtb, "/a/deep", "x"), "(none)") != 0, "target labelled by a later fragment: not applied");
      gBS->FreePool (Dtb);
    }
  }

  Status = ApplySources (
             "label of an earlier overlay",
             Base,
             "/dts-v1/;\n/plugin/;\n&soc { fresh: fresh { }; };\n",
             "/dts-v1/;\n/plugin/;\n&fresh { x; };\n/ {\n\tfragment@9 { target-path = \"/\"; __overlay__ { ref = <&fresh>; }; };\n};\n",
             TRUE,
             &Dtb
             );
  CHECK (!EFI_ERROR (Status), "label of an earlier overlay: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/soc/fresh", "x"), "(none)") != 0, "label of an earlier overlay: not applied");
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "fresh"), "/soc/fresh") == 0, "label of an earlier overlay: symbol %s", Prop (Dtb, "/__symbols__", "fresh"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "soc"), "/soc") == 0, "label of an earlier overlay: symbol of the tree %s", Prop (Dtb, "/__symbols__", "soc"));
    CHECK (memcmp (Prop (Dtb, "/", "ref"), Prop (Dtb, "/soc/fresh", "phandle"), sizeof (UINT32)) == 0, "label of an earlier overlay: reference");
    gBS->FreePool (Dtb);
  }

  Status = ApplySources (
             "labels in a tree without symbols",
             "/dts-v1/;\n/ {\n\tsoc { };\n};\n",
             "/dts-v1/;\n/plugin/;\n/ {\n"
             "\tfragment@0 { target-path = \"/\"; __overlay__ { top: top { deep: deep { }; }; }; };\n"
             "\tfragment@1 { target-path = \"/soc\"; inner: __overlay__ { leaf: leaf@1 { }; }; };\n"
             "\tout: fragment@2 { target-path = \"/soc\"; __overlay__ { }; };\n};\n",
             "/dts-v1/;\n/plugin/;\n&deep { d; };\n&leaf { l; };\n&inner { i; };\n",
             TRUE,
             &Dtb
             );
  CHECK (!EFI_ERROR (Status), "labels in a tree without symbols: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "top"), "/top") == 0, "labels in a tree without symbols: top %s", Prop (Dtb, "/__symbols__", "top"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "deep"), "/top/deep") == 0, "labels in a tree without symbols: deep %s", Prop (Dtb, "/__symbols__", "deep"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "leaf"), "/soc/leaf@1") == 0, "labels in a tree without symbols: leaf %s", Prop (Dtb, "/__symbols__", "leaf"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "inner"), "/soc") == 0, "labels in a tree without symbols: inner %s", Prop (Dtb, "/__symbols__", "inner"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "out"), "(none)") == 0, "labels in a tree without symbols: a fragment's label exported");
    CHECK (strcmp (Prop (Dtb, "/top/deep", "d"), "(none)") != 0, "labels in a tree without symbols: deep not applied");
    CHECK (strcmp (Prop (Dtb, "/soc/leaf@1", "l"), "(none)") != 0, "labels in a tree without symbols: leaf not applied");
    CHECK (strcmp (Prop (Dtb, "/soc", "i"), "(none)") != 0, "labels in a tree without symbols: inner not applied");
    gBS->FreePool (Dtb);
  }

  Status = ApplySources (
             "label of the root",
             Base,
             "/dts-v1/;\n/plugin/;\n/ {\n\tfragment@0 { target-path = \"/\"; root: __overlay__ { soc: other { }; }; };\n};\n",
             "/dts-v1/;\n/plugin/;\n&root { r; };\n&soc { o; };\n",
             TRUE,
             &Dtb
             );
  CHECK (!EFI_ERROR (Status), "label of the root: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "root"), "/") == 0, "label of the root: %s", Prop (Dtb, "/__symbols__", "root"));
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "soc"), "/other") == 0, "label of the root: replaced label %s", Prop (Dtb, "/__symbols__", "soc"));
    CHECK ((strcmp (Prop (Dtb, "/", "r"), "(none)") != 0) && (strcmp (Prop (Dtb, "/other", "o"), "(none)") != 0), "label of the root: not applied");
    gBS->FreePool (Dtb);
  }

  Status = ApplySources (
             "target made by an earlier fragment",
             Base,
             "/dts-v1/;\n/plugin/;\n/ {\n"
             "\tfragment@0 { target = <&soc>; __overlay__ { fresh: fresh { }; }; };\n"
             "\tfragment@1 { target = <&fresh>; __overlay__ { y; }; };\n};\n",
             NULL,
             TRUE,
             &Dtb
             );
  CHECK (!EFI_ERROR (Status), "target made by an earlier fragment: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/soc/fresh", "y"), "(none)") != 0, "target made by an earlier fragment: not applied");
    gBS->FreePool (Dtb);
  }

  Status = ApplySources (
             "nodes that are not fragments",
             Base,
             "/dts-v1/;\n/plugin/;\n/ {\n"
             "\tfragment@0 { target-path = \"/nothing\"; __dormant__ { z; }; };\n"
             "\tfragment@1 { target = <&soc>; __overlay__ { target: named { }; }; };\n};\n",
             NULL,
             TRUE,
             &Dtb
             );
  CHECK (!EFI_ERROR (Status), "nodes that are not fragments: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/__symbols__", "target"), "/soc/named") == 0, "nodes that are not fragments: symbol %s", Prop (Dtb, "/__symbols__", "target"));
    gBS->FreePool (Dtb);
  }

  Status = ApplySources ("timer without a label", TimerBase, TimerUsers, NULL, FALSE, &Dtb);
  CHECK (!EFI_ERROR (Status), "timer without a label: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    CHECK (strcmp (Prop (Dtb, "/soc/timer", "always-on"), "(none)") != 0, "timer without a label: no always-on");
    CHECK (strcmp (Prop (Dtb, "/soc/timer", "phandle"), "(none)") == 0, "timer without a label: the timer got a phandle");
    CHECK (strcmp (Prop (Dtb, "/longer", "always-on"), "(none)") == 0, "timer without a label: a longer compatible taken");
    CHECK (strcmp (Prop (Dtb, "/shorter", "always-on"), "(none)") == 0, "timer without a label: a shorter compatible taken");
    CHECK (FdtPathOffset (Dtb, "/user") < 0, "timer without a label: a reference to the label applied");
    CHECK (strcmp (Prop (Dtb, "/", "target"), "(none)") == 0, "timer without a label: a reference named target applied");
    gBS->FreePool (Dtb);
  }

  CHECK (strstr (mLog, "overlay 0 fragment@0: no symbol arch_timer, skipped\n") != NULL, "timer without a label: log %s", mLog);
  CHECK (strstr (mLog, "overlay 0 fragment@1: no symbol arch_timer, node timer used\n") != NULL, "timer without a label: log %s", mLog);
  CHECK (strstr (mLog, "overlay 0 fragment@2: no symbol arch_timer, skipped\n") != NULL, "timer without a label: log %s", mLog);

  Status = ApplySources ("timer without a label in an entry's overlay", TimerBase, TimerUsers, NULL, TRUE, &Dtb);
  CHECK ((Status == EFI_NOT_FOUND) && (strstr (mLog, "overlay 0: no symbol arch_timer\n") != NULL), "timer without a label in an entry's overlay: %s, log %s", StatusName (Status), mLog);
  if (!EFI_ERROR (Status)) {
    gBS->FreePool (Dtb);
  }

  for (Index = 0; Index < ARRAY_SIZE (Refused); Index++) {
    Status = ApplySources (Refused[Index].Name, Base, Refused[Index].Overlay, NULL, TRUE, &Dtb);
    CHECK ((Status == Refused[Index].Status) && (strstr (mLog, Refused[Index].Log) != NULL), "%s: %s, log %s", Refused[Index].Name, StatusName (Status), mLog);
    if (!EFI_ERROR (Status)) {
      gBS->FreePool (Dtb);
    }
  }
}

STATIC
void
TestFixupProtocol (
  void
  )
{
  static const UINT8  Irq[12] = { 0, 0, 0, 0, 0, 0, 0x03, 0xA2, 0, 0, 0, 1 };
  UINT8               Buffer[4096];
  EFI_FILE_PROTOCOL   *Root;
  UINT8               *Dtb;
  UINTN               Size;
  UINTN               TreeSize;
  HYP_OVERLAY         Hyp;
  long                Pools;
  EFI_STATUS          Status;

  NewRoot ();
  Hyp = CompileOverlay (
          "/dts-v1/;\n/plugin/;\n/ {\n"
          "\tfragment@0 { target-path = \"/\"; __overlay__ { hypervisor { compatible = \"qcom,gunyah-hypervisor\"; }; }; };\n"
          "\tfragment@1 { target = <&arch_timer>; __overlay__ { always-on; }; };\n"
          "\tfragment@2 { target-path = \"/firmware/qcom_scm\"; __overlay__ { interrupts = <0 930 1>; }; };\n};\n"
          );
  mFakeHyp[0]   = Hyp;
  mFakeHypCount = 1;
  WriteDts (
    "uki.dtb",
    "/dts-v1/;\n/ {\n\tcompatible = \"samsung,xrvst2-rev22\";\n\tfirmware { scm { compatible = \"qcom,scm\"; }; };\n\ttimer { };\n};\n"
    );
  OpenVolume (&mFileSystem, &Root);
  Status = ReadFile (Root, L"\\uki.dtb", &Dtb, &TreeSize);
  Root->Close (Root);
  CHECK (!EFI_ERROR (Status), "fixup: uki.dtb: %s", StatusName (Status));
  Pools = mPools;

  memset (Buffer, 0xEE, sizeof (Buffer));
  memcpy (Buffer, Dtb, TreeSize);
  Size   = TreeSize;
  Status = FixupDeviceTree (Buffer, &Size);
  CHECK ((Status == EFI_BUFFER_TOO_SMALL) && (Size > TreeSize) && (Size < sizeof (Buffer)), "fixup of an exact buffer: %s, 0x%zx", StatusName (Status), (size_t)Size);
  CHECK ((memcmp (Buffer, Dtb, TreeSize) == 0) && (Buffer[TreeSize] == 0xEE), "fixup of an exact buffer: the tree changed");

  TreeSize = Size;
  Size     = sizeof (Buffer);
  Status   = FixupDeviceTree (Buffer, &Size);
  CHECK (!EFI_ERROR (Status) && (Size == sizeof (Buffer)) && (FdtTotalSize (Buffer) == TreeSize), "fixup: %s, 0x%x bytes", StatusName (Status), FdtTotalSize (Buffer));
  CHECK (strcmp (Prop (Buffer, "/", "compatible"), "samsung,xrvst2-rev22") == 0, "fixup: compatible %s", Prop (Buffer, "/", "compatible"));
  CHECK (strcmp (Prop (Buffer, "/hypervisor", "compatible"), "qcom,gunyah-hypervisor") == 0, "fixup: no hypervisor node");
  CHECK (HasBytes (Buffer, "/firmware/scm", "interrupts", Irq, sizeof (Irq)), "fixup: no interrupts");
  CHECK (Buffer[TreeSize] == 0xEE, "fixup: wrote past the tree");

  memcpy (Buffer, Dtb, FdtTotalSize (Dtb));
  mFakeHypStatus = EFI_DEVICE_ERROR;
  Size           = sizeof (Buffer);
  Status         = FixupDeviceTree (Buffer, &Size);
  CHECK (!EFI_ERROR (Status) && (memcmp (Buffer, Dtb, FdtTotalSize (Dtb)) == 0), "fixup without the hypervisor: %s", StatusName (Status));
  mFakeHypStatus = EFI_SUCCESS;

  Size   = sizeof (FDT_HEADER) - 1;
  Status = FixupDeviceTree (Buffer, &Size);
  CHECK (Status == EFI_INVALID_PARAMETER, "fixup of a short buffer: %s", StatusName (Status));
  Size   = FdtTotalSize (Dtb) - 1;
  Status = FixupDeviceTree (Buffer, &Size);
  CHECK (Status == EFI_INVALID_PARAMETER, "fixup of a cut tree: %s", StatusName (Status));
  memset (Buffer, 0, sizeof (Buffer));
  Size   = sizeof (Buffer);
  Status = FixupDeviceTree (Buffer, &Size);
  CHECK (Status == EFI_INVALID_PARAMETER, "fixup of zeros: %s", StatusName (Status));
  CHECK (mPools == Pools, "fixup: %ld pool buffers leaked", mPools - Pools);

  gBS->FreePool (Dtb);
  free ((void *)Hyp.Data);
  mFakeHypCount = 0;
}

STATIC
void
WriteParam (
  const char  *Code
  )
{
  static char  Path[1024];
  static char  Image[2 * SIZE_1MB];

  memset (Image, 0, sizeof (Image));
  memcpy (Image + SIZE_1MB + SALES_CODE_OFFSET - 16, "SERIAL0123456789", 16);
  memcpy (Image + SIZE_1MB + SALES_CODE_OFFSET, Code, strlen (Code));
  WriteData ("param.img", Image, sizeof (Image));
  snprintf (Path, sizeof (Path), "%s/param.img", mRoot);
  AddPart ("param", Path);
}

STATIC
void
TestBoardOptions (
  void
  )
{
  STATIC CONST char  *KernelCases[][2] = {
    { "\"sec_qc_hw_param.revision=7\"",       "\"sec_qc_hw_param.revision=7\""                                },
    { "sec_qc_hw_param.revision",             "sec_qc_hw_param.revision"                                      },
    { "a=1 \"--\" b",                         "a=1 sec_qc_hw_param.revision=24 \"--\" b"                      },
    { "\"sec_qc_hw_param.revision\"=7",       "\"sec_qc_hw_param.revision\"=7 sec_qc_hw_param.revision=24"    },
    { "a=\"sec_qc_hw_param.revision=7 --\"",  "a=\"sec_qc_hw_param.revision=7 --\" sec_qc_hw_param.revision=24" },
  };
  STATIC CONST char  *OpenQuotes[] = {
    "\"sec_qc_hw_param.revision=7", "a=1 \"-- b", "a=1 x=\"y z", "a=1 \"", "\""
  };
  BOOLEAN            Started;
  char               Long[MAX_COMMAND_LINE + 32];
  UINTN              Index;

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 1;
  WriteParam ("XAA");
  Run ("board options", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1 sec_qc_hw_param.revision=24 common_muic.muic_param_pdic_info=1 sec-battery.sales_code=XAA") == 0), "board options: '%s'", mBoots[0].CommandLine);
  CHECK (strstr (mLog, "board options: 3 added, 0 already in the entry (board Success, CCIC Success, sales code Success)") != NULL, "board options: log %s", mLog);
  CHECK ((strstr (mLog, "XAA") == NULL) && (strstr (mLog, "SERIAL") == NULL), "board options: a value in the log");

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1 sec_qc_hw_param.revision=7 sec-battery.sales_code=ZZZ\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 0;
  WriteParam ("XAA");
  Run ("board options in the entry", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1 sec_qc_hw_param.revision=7 sec-battery.sales_code=ZZZ common_muic.muic_param_pdic_info=0") == 0), "board options in the entry: '%s'", mBoots[0].CommandLine);
  CHECK (strstr (mLog, "1 added, 2 already in the entry") != NULL, "board options in the entry: log %s", mLog);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1\n");
  WriteParam ("xaa");
  Run ("bad sales code", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "board Not Found, CCIC Not Found, sales code Compromised Data") != NULL), "bad sales code: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1\n");
  WriteParam ("");
  Run ("no sales code", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1") == 0) && (strstr (mLog, "sales code Not Found") != NULL), "no sales code: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  memset (Long, 'x', sizeof (Long));
  memcpy (Long, "linux /k\noptions ", 17);
  Long[17 + 2040] = '\n';
  Long[17 + 2041] = '\0';
  WriteEntry ("x", Long);
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 1;
  Run ("board options no room", &Started);
  CHECK (
    !Started && (mBootCount == 0) && (strstr (mLog, "0 added, 0 already in the entry, no room for the rest") != NULL) &&
    (strstr (mLog, "entry x: no room for XrBoot's options") != NULL),
    "board options no room: log %s",
    mLog
    );

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1 sec_battery.sales_code=ZZZ sec-qc-hw-param.revision=7\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 1;
  WriteParam ("XAA");
  Run ("board options spelled differently", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1 sec_battery.sales_code=ZZZ sec-qc-hw-param.revision=7 common_muic.muic_param_pdic_info=1") == 0), "board options spelled differently: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=\"x sec_qc_hw_param.revision=7\" \"common_muic.muic_param_pdic_info=5\"\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 1;
  Run ("board options and quotes", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=\"x sec_qc_hw_param.revision=7\" \"common_muic.muic_param_pdic_info=5\" sec_qc_hw_param.revision=24") == 0), "board options and quotes: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=1 -- sec_qc_hw_param.revision=7 b\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  mFakeCcicActive     = 1;
  Run ("board options before --", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=1 sec_qc_hw_param.revision=24 common_muic.muic_param_pdic_info=1 -- sec_qc_hw_param.revision=7 b") == 0), "board options before --: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions -- b\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  Run ("board options before a leading --", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "sec_qc_hw_param.revision=24 -- b") == 0), "board options before a leading --: '%s'", mBoots[0].CommandLine);

  for (Index = 0; Index < ARRAY_SIZE (KernelCases); Index++) {
    NewRoot ();
    WriteText ("k", "K");
    snprintf (Long, sizeof (Long), "linux /k\noptions %s\n", KernelCases[Index][0]);
    WriteEntry ("x", Long);
    mFakeRevision = 24;
    mFakeBoardStatus    = EFI_SUCCESS;
    Run ("board options as the kernel parses them", &Started);
    CHECK (Started && (strcmp (mBoots[0].CommandLine, KernelCases[Index][1]) == 0), "board options as the kernel parses '%s': '%s'", KernelCases[Index][0], mBoots[0].CommandLine);
  }

  for (Index = 0; Index < ARRAY_SIZE (OpenQuotes); Index++) {
    NewRoot ();
    WriteText ("k", "K");
    snprintf (Long, sizeof (Long), "linux /k\noptions %s\n", OpenQuotes[Index]);
    WriteEntry ("x", Long);
    mFakeRevision = 24;
    mFakeBoardStatus    = EFI_SUCCESS;
    Run ("unterminated quote", &Started);
    CHECK (!Started && (mBootCount == 0) && (strstr (mLog, "entry x: unterminated quote in options") != NULL), "unterminated quote '%s': log %s", OpenQuotes[Index], mLog);
  }

  NewRoot ();
  WriteText ("k", "K");
  WriteEntry ("x", "linux /k\noptions a=\"b\noptions c\" d\n");
  mFakeRevision = 24;
  mFakeBoardStatus    = EFI_SUCCESS;
  Run ("quote across options lines", &Started);
  CHECK (Started && (strcmp (mBoots[0].CommandLine, "a=\"b c\" d sec_qc_hw_param.revision=24") == 0), "quote across options lines: '%s'", mBoots[0].CommandLine);

  NewRoot ();
  WriteEntry ("tool", "efi /tool.efi\noptions -v \"x\n");
  WriteText ("tool.efi", "MZtool");
  Run ("efi options with a quote", &Started);
  CHECK ((mEfiStarts == 1) && (strcmp (mEfiOptions, "-v \"x") == 0), "efi options with a quote: '%s'", mEfiOptions);
}

STATIC
void
TestKeyMintOptions (
  void
  )
{
  STATIC CONST struct {
    const char    *Before;
    const char    *After;
  } Cases[] = {
    { "",                                  "rd.galaxyxr.keymint=140000,202602,20260205"                                  },
    { "a=1 -- b",                          "a=1 rd.galaxyxr.keymint=140000,202602,20260205 -- b"                         },
    { "rd.galaxyxr.keymint=1,2,3 a",       "rd.galaxyxr.keymint=1,2,3 a"                                                 },
    { "\"rd.galaxyxr.keymint=1,2,3\"",     "\"rd.galaxyxr.keymint=1,2,3\""                                               },
    { "rd.galaxyxr.keymint=\"1,2,3\"",     "rd.galaxyxr.keymint=\"1,2,3\""                                               },
    { "-- rd.galaxyxr.keymint=1,2,3",      "rd.galaxyxr.keymint=140000,202602,20260205 -- rd.galaxyxr.keymint=1,2,3"     },
    { "\"--\" rd.galaxyxr.keymint=1,2,3",  "rd.galaxyxr.keymint=140000,202602,20260205 \"--\" rd.galaxyxr.keymint=1,2,3" },
  };
  KM_ROOT     Root;
  CHAR8       Line[96];
  UINTN       Index;
  EFI_STATUS  Status;

  ZeroMem (&Root, sizeof (Root));
  Root.OsVersion        = 140000;
  Root.OsPatchLevel     = 202602;
  Root.VendorPatchLevel = 20260205;
  for (Index = 0; Index < ARRAY_SIZE (Cases); Index++) {
    AsciiStrCpyS (Line, sizeof (Line), Cases[Index].Before);
    Status = AddKeyMintOptions (Line, sizeof (Line), &Root);
    CHECK (!EFI_ERROR (Status) && (strcmp (Line, Cases[Index].After) == 0), "keymint options '%s': %s '%s'", Cases[Index].Before, StatusName (Status), Line);
  }

  AsciiStrCpyS (Line, sizeof (Line), "a=123456789012345678901234567890");
  Status = AddKeyMintOptions (Line, 64, &Root);
  CHECK ((Status == EFI_BUFFER_TOO_SMALL) && (strcmp (Line, "a=123456789012345678901234567890") == 0), "keymint options no room: %s '%s'", StatusName (Status), Line);
  Status = AddKeyMintOptions (Line, sizeof (Line), NULL);
  CHECK (!EFI_ERROR (Status) && (strcmp (Line, "a=123456789012345678901234567890") == 0), "keymint options without vbmeta: %s '%s'", StatusName (Status), Line);
  Root.VendorPatchLevel = 0;
  Status                = AddKeyMintOptions (Line, sizeof (Line), &Root);
  CHECK (!EFI_ERROR (Status) && (strcmp (Line, "a=123456789012345678901234567890") == 0), "keymint options without a level: %s '%s'", StatusName (Status), Line);

  CHECK (ParseVersion ((CONST UINT8 *)"14", 2) == 140000, "os version 14");
  CHECK (ParseVersion ((CONST UINT8 *)"16.1.2", 6) == 160102, "os version 16.1.2");
  CHECK (ParseVersion ((CONST UINT8 *)"9.0", 3) == 90000, "os version 9.0");
  CHECK (ParseVersion ((CONST UINT8 *)"", 0) == 0, "os version empty");
  CHECK (ParseVersion ((CONST UINT8 *)"14.", 3) == 0, "os version 14.");
  CHECK (ParseVersion ((CONST UINT8 *)".14", 3) == 0, "os version .14");
  CHECK (ParseVersion ((CONST UINT8 *)"140", 3) == 0, "os version 140");
  CHECK (ParseVersion ((CONST UINT8 *)"1.2.3.4", 7) == 0, "os version 1.2.3.4");
  CHECK (ParseVersion ((CONST UINT8 *)"14a", 3) == 0, "os version 14a");
  CHECK (ParseVersion ((CONST UINT8 *)"14\0", 3) == 0, "os version with a NUL");
}

int
main (
  int   Argc,
  char  **Argv
  )
{
  char  Command[1024];

  memcpy (mPadEntry.PartitionName, L"pad", sizeof (L"pad"));
  mFakeBootServices.AllocatePool       = FakeAllocatePool;
  mFakeBootServices.FreePool           = FakeFreePool;
  mFakeBootServices.AllocatePages      = FakeAllocatePages;
  mFakeBootServices.FreePages          = FakeFreePages;
  mFakeBootServices.LocateHandleBuffer = FakeLocateHandleBuffer;
  mFakeBootServices.HandleProtocol     = FakeHandleProtocol;
  mFakeBootServices.ConnectController  = FakeConnectController;
  mFakeBootServices.LoadImage          = FakeLoadImage;
  mFakeBootServices.StartImage         = FakeStartImage;
  mFakeBootServices.UnloadImage        = FakeUnloadImage;
  mFakeBootServices.CreateEventEx      = FakeCreateEventEx;
  mFakeBootServices.SignalEvent        = FakeSignalEvent;
  mFakeBootServices.CloseEvent         = FakeCloseEvent;
  mFakeBootServices.LocateProtocol     = FakeLocateProtocol;
  mFakeBootServices.RaiseTPL           = FakeRaiseTpl;
  mFakeBootServices.RestoreTPL         = FakeRestoreTpl;
  mFakeRuntimeServices.GetVariable     = FakeGetVariable;

  TestHelpers ();
  TestSha256 ();
  TestEntryFiles ();
  TestDefaultNewest ();
  TestOneShot ();
  TestMenu ();
  TestEntryContents ();
  TestUki ();
  TestPanelOptions ();
  TestDeviceTree ();
  TestOverlayKey ();
  TestEntryOverlays ();
  TestBrokenTrees ();
  TestPhandles ();
  TestAliases ();
  TestFixupProtocol ();
  TestBoardOptions ();
  TestKeyMintOptions ();
  TestLimits ();
  if (Argc == 4) {
    TestVbmeta (Argv[1], Argv[2], Argv[3]);
  } else {
    printf ("skipped vbmeta (usage: %s vbmeta.img dtbo.img vbmeta.digest)\n", Argv[0]);
  }

  snprintf (Command, sizeof (Command), "rm -rf '%s'", mRoot);
  CHECK (system (Command) == 0, "rm %s", mRoot);
  printf ("%s: %d failures\n", mFailures == 0 ? "OK" : "FAILED", mFailures);
  return mFailures == 0 ? 0 : 1;
}
