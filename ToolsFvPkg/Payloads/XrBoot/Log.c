#include "XrBoot.h"
#include <PiDxe.h>
#include <Guid/HobList.h>
#include <Library/HobLib.h>

#define LOG_PARTITION  L"logfs"
#define LOG_FILE       L"xrboot.log"

#define SHLIB_HOB_GUID \
  { 0xBEDAEABC, 0x5E70, 0x4D66, { 0x97, 0x33, 0x21, 0x3D, 0x07, 0x2B, 0x9D, 0x04 } }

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

STATIC EFI_GUID                mShLibHobGuid = SHLIB_HOB_GUID;
STATIC SERIAL_PORT_LIB         *mSerialPort;
STATIC EFI_FILE_PROTOCOL       *mLogFile;
STATIC BOOLEAN                 mFileLogActive;
STATIC EFI_TEXT_STRING         mConsoleOutput;
STATIC EFI_EXIT_BOOT_SERVICES  mExitBootServices;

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

VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   UnicodeLine[512];
  CHAR8    Line[512];
  UINTN    Length;
  UINTN    Index;
  UINTN    Size;

  if ((mSerialPort == NULL) && !mFileLogActive) {
    return;
  }

  VA_START (Marker, Format);
  Length = UnicodeVSPrintAsciiFormat (UnicodeLine, sizeof (UnicodeLine), Format, Marker);
  VA_END (Marker);
  // Preserve the console hook's replacement of non-ASCII text.
  for (Index = 0; Index < Length; Index++) {
    Line[Index] = (UnicodeLine[Index] < 0x80) ? (CHAR8)UnicodeLine[Index] : '?';
  }

  Line[Length] = '\0';
  if (mSerialPort != NULL) {
    mSerialPort->Write ((UINT8 *)Line, Length, 0);
  }

  // Our messages bypass the console hook used for child images.
  if (mFileLogActive) {
    Size = 0;
    for (Index = 0; Index < Length; Index++) {
      if (Line[Index] != '\r') {
        Line[Size++] = Line[Index];
      }
    }

    mLogFile->Write (mLogFile, &Size, Line);
    mLogFile->Flush (mLogFile);
  }
}

STATIC
EFI_STATUS
EFIAPI
LogOutput (
  IN EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *This,
  IN CHAR16                           *String
  )
{
  CHAR8  Text[128];
  UINTN  Size;
  UINTN  Index;

  Size = 0;
  for (Index = 0; String[Index] != L'\0'; Index++) {
    if (String[Index] != L'\r') {
      Text[Size++] = (String[Index] < 0x80) ? (CHAR8)String[Index] : '?';
    }

    if ((Size == sizeof (Text)) || ((String[Index + 1] == L'\0') && (Size > 0))) {
      mLogFile->Write (mLogFile, &Size, Text);
      Size = 0;
    }
  }

  mLogFile->Flush (mLogFile);
  return mConsoleOutput (This, String);
}

STATIC
EFI_STATUS
EFIAPI
ExitBootServicesAfterLog (
  IN EFI_HANDLE  ImageHandle,
  IN UINTN       MapKey
  )
{
  mFileLogActive = FALSE;
  if (mConsoleOutput != NULL) {
    gST->ConOut->OutputString = mConsoleOutput;
  }

  return mExitBootServices (ImageHandle, MapKey);
}

VOID
StartFileLog (
  VOID
  )
{
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;

  if ((mLogFile != NULL) || EFI_ERROR (OpenFileSystem (LOG_PARTITION, NULL, NULL, &Root))) {
    return;
  }

  if (!EFI_ERROR (Root->Open (Root, &File, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    File->Delete (File);
  }

  if (!EFI_ERROR (Root->Open (Root, &mLogFile, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
    mFileLogActive = TRUE;
    if (gST->ConOut != NULL) {
      mConsoleOutput            = gST->ConOut->OutputString;
      gST->ConOut->OutputString = LogOutput;
    }

    mExitBootServices     = gBS->ExitBootServices;
    gBS->ExitBootServices = ExitBootServicesAfterLog;
    UpdateBootServicesCrc ();
  }

  Root->Close (Root);
}

VOID
StopFileLog (
  VOID
  )
{
  if (mLogFile == NULL) {
    return;
  }

  mFileLogActive = FALSE;
  if (mConsoleOutput != NULL) {
    gST->ConOut->OutputString = mConsoleOutput;
    mConsoleOutput           = NULL;
  }

  gBS->ExitBootServices     = mExitBootServices;
  UpdateBootServicesCrc ();
  mLogFile->Close (mLogFile);
  mLogFile = NULL;
}

VOID
LogMemoryMap (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map;
  EFI_MEMORY_DESCRIPTOR  *Entry;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescriptorSize;
  UINT32                 DescriptorVersion;

  MapSize = 0;
  if ((mLogFile == NULL) ||
      (gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescriptorSize, &DescriptorVersion) != EFI_BUFFER_TOO_SMALL) ||
      EFI_ERROR (gBS->AllocatePool (EfiLoaderData, MapSize + SIZE_4KB, (VOID **)&Map)))
  {
    return;
  }

  MapSize += SIZE_4KB;
  if (!EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescriptorSize, &DescriptorVersion))) {
    for (Entry = Map; (UINT8 *)Entry < (UINT8 *)Map + MapSize; Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Entry + DescriptorSize)) {
      Log (
        "xrboot: map %2u 0x%09lx-0x%09lx 0x%lx\n",
        Entry->Type,
        Entry->PhysicalStart,
        Entry->PhysicalStart + EFI_PAGES_TO_SIZE (Entry->NumberOfPages),
        Entry->Attribute
        );
    }
  }

  gBS->FreePool (Map);
}
