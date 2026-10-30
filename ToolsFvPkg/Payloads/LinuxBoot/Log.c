#include "LinuxBoot.h"

#define LOG_PARTITION  L"logfs"
#define LOG_FILE       L"linuxboot.log"

STATIC EFI_FILE_PROTOCOL       *mLogFile;
STATIC EFI_TEXT_STRING         mConsoleOutput;
STATIC EFI_EXIT_BOOT_SERVICES  mExitBootServices;

VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Line[160];

  if (gST->ConOut == NULL) {
    return;
  }

  VA_START (Marker, Format);
  UnicodeVSPrintAsciiFormat (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  gST->ConOut->OutputString (gST->ConOut, Line);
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
  gST->ConOut->OutputString = mConsoleOutput;
  return mExitBootServices (ImageHandle, MapKey);
}

VOID
StartFileLog (
  VOID
  )
{
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;

  if ((gST->ConOut == NULL) || EFI_ERROR (OpenFileSystem (LOG_PARTITION, NULL, NULL, &Root))) {
    return;
  }

  if (!EFI_ERROR (Root->Open (Root, &File, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    File->Delete (File);
  }

  if (!EFI_ERROR (Root->Open (Root, &mLogFile, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
    mConsoleOutput            = gST->ConOut->OutputString;
    gST->ConOut->OutputString = LogOutput;
    mExitBootServices         = gBS->ExitBootServices;
    gBS->ExitBootServices     = ExitBootServicesAfterLog;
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

  gST->ConOut->OutputString = mConsoleOutput;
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
        "linuxboot: map %2u 0x%09lx-0x%09lx 0x%lx\n",
        Entry->Type,
        Entry->PhysicalStart,
        Entry->PhysicalStart + EFI_PAGES_TO_SIZE (Entry->NumberOfPages),
        Entry->Attribute
        );
    }
  }

  gBS->FreePool (Map);
}
