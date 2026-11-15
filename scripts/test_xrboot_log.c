// Exercise the real logger and EDK2 formatter with fake firmware services.
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef NULL

#include "Log.c"

#define CHECK(Condition) do { if (!(Condition)) { fprintf (stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #Condition); exit (1); } } while (0)

EFI_GUID  gEfiHobListGuid = HOB_LIST_GUID;

STATIC EFI_SYSTEM_TABLE                 mSystem;
STATIC EFI_BOOT_SERVICES                mServices;
STATIC EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  mConsole;
STATIC EFI_CONFIGURATION_TABLE         mTables[2];
STATIC EFI_FILE_PROTOCOL                mRoot;
STATIC EFI_FILE_PROTOCOL                mFile;
EFI_SYSTEM_TABLE                       *gST = &mSystem;
EFI_BOOT_SERVICES                      *gBS = &mServices;

// Independently lay out the Qualcomm interfaces at their firmware offsets.
STATIC struct {
  UINT32        Version;
  UINT32        Padding;
  VOID          *Install;
  EFI_STATUS    (EFIAPI *Load)(CONST CHAR8 *, UINT32, VOID **);
} mLoader;

STATIC struct {
  UINT32    Version;
  UINT32    Padding;
  VOID      *Initialize;
  UINTN     (EFIAPI *Write)(UINT8 *, UINTN, UINT32);
} mSerial;

STATIC UINT64      mHobs[9];
STATIC char        mSerialText[4096];
STATIC char        mFileText[4096];
STATIC UINTN       mSerialUsed;
STATIC UINTN       mFileUsed;
STATIC unsigned    mLoads;
STATIC unsigned    mSerialWrites;
STATIC unsigned    mConsoleWrites;
STATIC unsigned    mFileWrites;
STATIC unsigned    mFlushes;
STATIC unsigned    mFileCloses;
STATIC unsigned    mRootCloses;
STATIC unsigned    mCrcUpdates;
STATIC unsigned    mExits;
STATIC unsigned    mTests;
STATIC BOOLEAN     mFileOpen;
STATIC BOOLEAN     mNullInterface;
STATIC BOOLEAN     mConsoleMirrorsSerial;
STATIC EFI_STATUS  mLoadStatus;
STATIC EFI_STATUS  mFileSystemStatus;
STATIC EFI_STATUS  mCreateStatus;

BOOLEAN EFIAPI CompareGuid (CONST GUID *First, CONST GUID *Second) { return memcmp (First, Second, sizeof (*First)) == 0; }
UINT16 EFIAPI ReadUnaligned16 (CONST VOID *Buffer) { UINT16 Value; memcpy (&Value, Buffer, sizeof (Value)); return Value; }
UINT32 EFIAPI ReadUnaligned32 (CONST VOID *Buffer) { UINT32 Value; memcpy (&Value, Buffer, sizeof (Value)); return Value; }

UINT64
EFIAPI
DivU64x32Remainder (
  UINT64  Dividend,
  UINT32  Divisor,
  UINT32  *Remainder
  )
{
  if (Remainder != NULL) {
    *Remainder = (UINT32)(Dividend % Divisor);
  }

  return Dividend / Divisor;
}

STATIC
UINTN
EFIAPI
SerialWrite (
  UINT8   *Buffer,
  UINTN   Size,
  UINT32  Flags
  )
{
  CHECK (Flags == 0);
  CHECK (memchr (Buffer, 0, Size) == NULL);
  CHECK (mSerialUsed + Size < sizeof (mSerialText));
  memcpy (mSerialText + mSerialUsed, Buffer, Size);
  mSerialUsed += Size;
  mSerialText[mSerialUsed] = '\0';
  mSerialWrites++;
  return Size;
}

STATIC
EFI_STATUS
EFIAPI
LoadLibrary (
  CONST CHAR8  *Name,
  UINT32       Version,
  VOID         **Interface
  )
{
  CHECK (strcmp (Name, "SerialPort Lib") == 0);
  CHECK (Version == 0);
  mLoads++;
  *Interface = mNullInterface ? NULL : &mSerial;
  return mLoadStatus;
}

STATIC
EFI_STATUS
EFIAPI
ConsoleOutput (
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *This,
  CHAR16                           *String
  )
{
  UINT8  Text[1024];
  UINTN  Size;

  CHECK (This == &mConsole);
  mConsoleWrites++;
  for (Size = 0; String[Size] != 0; Size++) {
    CHECK (Size < sizeof (Text));
    Text[Size] = (String[Size] < 0x80) ? (UINT8)String[Size] : '?';
  }

  if (mConsoleMirrorsSerial) {
    SerialWrite (Text, Size, 0);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileWrite (
  EFI_FILE_PROTOCOL  *This,
  UINTN              *Size,
  VOID               *Buffer
  )
{
  CHECK (This == &mFile && mFileOpen);
  CHECK (memchr (Buffer, '\r', *Size) == NULL);
  CHECK (memchr (Buffer, 0, *Size) == NULL);
  CHECK (mFileUsed + *Size < sizeof (mFileText));
  memcpy (mFileText + mFileUsed, Buffer, *Size);
  mFileUsed += *Size;
  mFileText[mFileUsed] = '\0';
  mFileWrites++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileFlush (
  EFI_FILE_PROTOCOL  *This
  )
{
  CHECK (This == &mFile && mFileOpen);
  mFlushes++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FileClose (
  EFI_FILE_PROTOCOL  *This
  )
{
  CHECK (This == &mFile && mFileOpen);
  mFileOpen = FALSE;
  mFileCloses++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RootClose (
  EFI_FILE_PROTOCOL  *This
  )
{
  CHECK (This == &mRoot);
  mRootCloses++;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RootOpen (
  EFI_FILE_PROTOCOL  *This,
  EFI_FILE_PROTOCOL  **File,
  CHAR16             *Name,
  UINT64             Mode,
  UINT64             Attributes
  )
{
  CHECK (This == &mRoot);
  CHECK (memcmp (Name, L"xrboot.log", sizeof (L"xrboot.log")) == 0);
  CHECK (Attributes == 0);
  if (!(Mode & EFI_FILE_MODE_CREATE)) {
    return EFI_NOT_FOUND;
  }

  CHECK (!mFileOpen);
  if (EFI_ERROR (mCreateStatus)) {
    return mCreateStatus;
  }

  mFileOpen = TRUE;
  *File = &mFile;
  return EFI_SUCCESS;
}

EFI_STATUS
OpenFileSystem (
  CONST CHAR16       *PartitionName,
  CONST CHAR16       *Label,
  EFI_HANDLE         *Device,
  EFI_FILE_PROTOCOL  **Root
  )
{
  CHECK (memcmp (PartitionName, L"logfs", sizeof (L"logfs")) == 0);
  CHECK (Label == NULL && Device == NULL);
  if (!EFI_ERROR (mFileSystemStatus)) {
    *Root = &mRoot;
  }

  return mFileSystemStatus;
}

VOID UpdateBootServicesCrc (VOID) { mCrcUpdates++; }

STATIC
EFI_STATUS
EFIAPI
ExitServices (
  EFI_HANDLE  Image,
  UINTN       Key
  )
{
  CHECK (Image == (EFI_HANDLE)0x1234 && Key == 42);
  CHECK (gST->ConOut == NULL || gST->ConOut->OutputString == ConsoleOutput);
  mExits++;
  Log ("during exit\n");
  return EFI_INVALID_PARAMETER;
}

STATIC
VOID
Reset (
  VOID
  )
{
  CHECK (!mFileOpen);
  memset (&mSystem, 0, sizeof (mSystem));
  memset (&mServices, 0, sizeof (mServices));
  memset (mTables, 0, sizeof (mTables));
  memset (mHobs, 0, sizeof (mHobs));
  mSystem.ConOut = &mConsole;
  mSystem.NumberOfTableEntries = 2;
  mSystem.ConfigurationTable = mTables;
  mTables[1].VendorGuid = gEfiHobListGuid;
  mTables[1].VendorTable = mHobs;
  mHobs[0] = EFI_HOB_TYPE_UNUSED | (8ULL << 16);
  mHobs[1] = EFI_HOB_TYPE_GUID_EXTENSION | (24ULL << 16);
  mHobs[4] = EFI_HOB_TYPE_GUID_EXTENSION | (32ULL << 16);
  memcpy (&mHobs[5], &mShLibHobGuid, sizeof (EFI_GUID));
  mHobs[7] = (UINTN)&mLoader;
  mHobs[8] = EFI_HOB_TYPE_END_OF_HOB_LIST | (8ULL << 16);
  mLoader.Load = LoadLibrary;
  mSerial.Write = SerialWrite;
  mConsole.OutputString = ConsoleOutput;
  mServices.ExitBootServices = ExitServices;
  mRoot.Open = RootOpen;
  mRoot.Close = RootClose;
  mFile.Write = FileWrite;
  mFile.Flush = FileFlush;
  mFile.Close = FileClose;
  mSerialUsed = mFileUsed = 0;
  mSerialText[0] = mFileText[0] = '\0';
  mLoads = mSerialWrites = mConsoleWrites = mFileWrites = mFlushes = 0;
  mFileCloses = mRootCloses = mCrcUpdates = mExits = 0;
  mNullInterface = mConsoleMirrorsSerial = FALSE;
  mLoadStatus = mFileSystemStatus = mCreateStatus = EFI_SUCCESS;
  mTests++;
}

STATIC
VOID
CheckUnavailable (
  VOID
  )
{
  InitializeLog ();
  Log ("must not use ConOut\n");
  CHECK (mSerialWrites == 0 && mConsoleWrites == 0);
}

int
main (
  void
  )
{
  unsigned  Index;
  unsigned  Writes;
  unsigned  Flushes;
  CHAR8     Long[800];
  CHAR16    Child[305];

  _Static_assert (offsetof (SHLIB_LOADER, LoadLib) == 0x10, "loader ABI");
  _Static_assert (offsetof (SERIAL_PORT_LIB, Write) == 0x10, "serial ABI");

  Reset ();
  InitializeLog ();
  Log ("xrboot: %a %s %r 0x%lx %u\n", "ascii", L"unicode", EFI_NOT_FOUND, (UINT64)0x12345678, 7U);
  CHECK (strcmp (mSerialText, "xrboot: ascii unicode Not Found 0x12345678 7\r\n") == 0);
  CHECK (mLoads == 1 && mSerialWrites == 1 && mConsoleWrites == 0);
  Log ("again\n");
  CHECK (mLoads == 1 && mSerialWrites == 2);

  Reset ();
  gST->ConOut = NULL;
  InitializeLog ();
  Log ("no console\n");
  CHECK (strcmp (mSerialText, "no console\r\n") == 0);

  // UTF-16 names must not turn into NUL, CR, LF or unrelated ASCII.
  for (Index = 0; Index < 2; Index++) {
    Reset ();
    if (Index == 0) {
      gST->NumberOfTableEntries = 0;
    }

    InitializeLog ();
    StartFileLog ();
    Log ("xrboot: %s: %r\n", L"\x0100.dtb", EFI_NOT_FOUND);
    Log ("xrboot: %s\n", L"\x010A-\x010D-\x0141-\x00E9.dtbo");
    CHECK (strcmp (mFileText, "xrboot: ?.dtb: Not Found\nxrboot: ?-?-?-?.dtbo\n") == 0);
    if (Index == 0) {
      CHECK (mSerialWrites == 0);
    } else {
      CHECK (strcmp (mSerialText, "xrboot: ?.dtb: Not Found\r\nxrboot: ?-?-?-?.dtbo\r\n") == 0);
    }

    CHECK (mFileWrites == 2 && mFlushes == 2 && mConsoleWrites == 0);
    StopFileLog ();
  }

  Reset ();
  gST->NumberOfTableEntries = 0;
  CheckUnavailable ();
  Reset ();
  mTables[1].VendorTable = NULL;
  CheckUnavailable ();
  Reset ();
  mHobs[5] ^= 1;
  CheckUnavailable ();
  Reset ();
  mHobs[4] = EFI_HOB_TYPE_UNUSED | (32ULL << 16);
  CheckUnavailable ();
  Reset ();
  mHobs[4] = EFI_HOB_TYPE_GUID_EXTENSION | (24ULL << 16);
  mHobs[7] = EFI_HOB_TYPE_END_OF_HOB_LIST | (8ULL << 16);
  CheckUnavailable ();
  Reset ();
  mHobs[7] = 0;
  CheckUnavailable ();
  Reset ();
  mLoader.Load = NULL;
  CheckUnavailable ();
  Reset ();
  mLoadStatus = EFI_NOT_FOUND;
  CheckUnavailable ();
  Reset ();
  mNullInterface = TRUE;
  CheckUnavailable ();
  Reset ();
  mSerial.Write = NULL;
  CheckUnavailable ();

  // XrBoot is logged once with either AZCI or AZJ2 console behavior.
  for (Index = 0; Index < 2; Index++) {
    Reset ();
    mConsoleMirrorsSerial = Index != 0;
    InitializeLog ();
    StartFileLog ();
    StartFileLog ();
    Log ("xrboot: own message\n");
    CHECK (strcmp (mSerialText, "xrboot: own message\r\n") == 0);
    CHECK (strcmp (mFileText, "xrboot: own message\n") == 0);
    CHECK (mConsoleWrites == 0 && mSerialWrites == 1 && mFlushes == 1);
    CHECK (mRootCloses == 1 && mCrcUpdates == 1);
    gST->ConOut->OutputString (gST->ConOut, L"child: message\r\n");
    CHECK (strcmp (mFileText, "xrboot: own message\nchild: message\n") == 0);
    CHECK (mConsoleWrites == 1 && mSerialWrites == 1 + Index);
    StopFileLog ();
    StopFileLog ();
    CHECK (mFileCloses == 1 && mCrcUpdates == 2);
    CHECK (gST->ConOut->OutputString == ConsoleOutput);
    CHECK (gBS->ExitBootServices == ExitServices);
    Log ("after close\n");
    CHECK (mFileWrites == 2 && mFlushes == 2);
  }

  Reset ();
  InitializeLog ();
  StartFileLog ();
  memset (Long, 'x', sizeof (Long) - 1);
  Long[sizeof (Long) - 1] = '\0';
  Log ("%a", Long);
  CHECK (mSerialUsed == 511 && mFileUsed == 511);
  CHECK (memcmp (mSerialText, Long, 511) == 0);
  CHECK (strcmp (mSerialText, mFileText) == 0);
  StopFileLog ();

  Reset ();
  InitializeLog ();
  StartFileLog ();
  for (Index = 0; Index < 300; Index++) {
    Child[Index] = 'c';
  }

  Child[300] = 0x3a9;
  Child[301] = '\r';
  Child[302] = '\n';
  Child[303] = 0;
  gST->ConOut->OutputString (gST->ConOut, Child);
  CHECK (mFileUsed == 302 && mFileText[300] == '?' && mFileText[301] == '\n');
  CHECK (mFileWrites == 3 && mFlushes == 1 && mConsoleWrites == 1);
  StopFileLog ();

  // File logging does not depend on either the console or shared library.
  Reset ();
  gST->ConOut = NULL;
  gST->NumberOfTableEntries = 0;
  InitializeLog ();
  StartFileLog ();
  Log ("file only\n");
  CHECK (strcmp (mFileText, "file only\n") == 0);
  CHECK (mSerialWrites == 0 && mConsoleWrites == 0);
  StopFileLog ();
  CHECK (gBS->ExitBootServices == ExitServices && mFileCloses == 1);

  for (Index = 0; Index < 2; Index++) {
    Reset ();
    if (Index == 0) {
      mFileSystemStatus = EFI_NOT_FOUND;
    } else {
      mCreateStatus = EFI_VOLUME_FULL;
    }

    InitializeLog ();
    StartFileLog ();
    Log ("serial only\n");
    StopFileLog ();
    CHECK (strcmp (mSerialText, "serial only\r\n") == 0);
    CHECK (mFileWrites == 0 && mCrcUpdates == 0);
    CHECK (gST->ConOut->OutputString == ConsoleOutput);
    CHECK (gBS->ExitBootServices == ExitServices);
  }

  // An ExitBootServices attempt stops file I/O, including on retry.
  for (Index = 0; Index < 2; Index++) {
    Reset ();
    if (Index == 0) {
      gST->ConOut = NULL;
    }

    InitializeLog ();
    StartFileLog ();
    Log ("before exit\n");
    Writes = mFileWrites;
    Flushes = mFlushes;
    CHECK (gBS->ExitBootServices ((EFI_HANDLE)0x1234, 42) == EFI_INVALID_PARAMETER);
    Log ("after failed exit\n");
    CHECK (gBS->ExitBootServices ((EFI_HANDLE)0x1234, 42) == EFI_INVALID_PARAMETER);
    CHECK (mExits == 2 && mFileWrites == Writes && mFlushes == Flushes);
    CHECK (strcmp (mFileText, "before exit\n") == 0);
    CHECK (strcmp (mSerialText, "before exit\r\nduring exit\r\nafter failed exit\r\nduring exit\r\n") == 0);
    StopFileLog ();
    CHECK (gBS->ExitBootServices == ExitServices && mFileCloses == 1);
  }

  printf ("XrBoot logging: %u scenarios passed\n", mTests);
  return 0;
}
