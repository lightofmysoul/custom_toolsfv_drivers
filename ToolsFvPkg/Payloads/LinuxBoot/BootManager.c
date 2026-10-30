#include "LinuxBoot.h"

#define LOADER_PARTITION  L"pad"
#define LOADER_LABEL      L"LINUXBOOT"
#define LOADER_CONF       L"\\loader\\loader.conf"
#define ENTRIES_DIR       L"\\loader\\entries"
#define ONESHOT_FILE      L"\\loader\\oneshot"
#define BASE_DTB          L"\\dtb"
#define BASE_CMDLINE      L"\\cmdline"
#define PLAIN_KERNEL      L"\\Image.lzma"
#define PLAIN_INITRD      L"\\initrd"
#define ENTRY_SUFFIX      L".conf"
#define MAX_ENTRIES       32
#define MAX_INITRDS       4
#define MAX_ID            64
#define MAX_PATH          128
#define MAX_TEXT          96
#define MAX_OPTIONS       1024
#define MAX_ONESHOT       64
#define MAX_COMMAND_LINE  2048
#define INFO_SIZE         (SIZE_OF_EFI_FILE_INFO + 512)
#define ONESHOT_ANDROID   "android"
#define ONESHOT_MENU      "menu"
#define MENU_ANDROID      "Android"
#define MAX_MENU_LABEL    64

typedef struct {
  CHAR8      Id[MAX_ID];
  CHAR8      Title[MAX_TEXT];
  CHAR8      Version[MAX_ID];
  CHAR8      SortKey[MAX_ID];
  CHAR16     Linux[MAX_PATH];
  CHAR16     Initrd[MAX_INITRDS][MAX_PATH];
  UINTN      InitrdCount;
  CHAR16     Devicetree[MAX_PATH];
  CHAR16     Efi[MAX_PATH];
  CHAR8      Options[MAX_OPTIONS];
  BOOLEAN    BaseCmdline;
} BOOT_ENTRY;

typedef struct {
  CHAR8      Default[MAX_ID];
  BOOLEAN    FileLog;
} LOADER_CONFIG;

STATIC KM_ROOT     mKmRoot;
STATIC EFI_STATUS  mKmRootStatus = EFI_NOT_STARTED;
STATIC EFI_HANDLE  mLoaderDevice;

STATIC
BOOLEAN
IsSpace (
  IN CHAR8  Char
  )
{
  return (Char == ' ') || (Char == '\t') || (Char == '\r');
}

STATIC
BOOLEAN
IsDigit (
  IN CHAR8  Char
  )
{
  return (Char >= '0') && (Char <= '9');
}

STATIC
CHAR8
ToLower (
  IN CHAR8  Char
  )
{
  return ((Char >= 'A') && (Char <= 'Z')) ? (CHAR8)(Char + ('a' - 'A')) : Char;
}

STATIC
BOOLEAN
IsAlpha (
  IN CHAR8  Char
  )
{
  return (ToLower (Char) >= 'a') && (ToLower (Char) <= 'z');
}

STATIC
CHAR8 *
Trim (
  IN CHAR8  *Text
  )
{
  CHAR8  *End;

  while (IsSpace (*Text)) {
    Text++;
  }

  End = Text + AsciiStrLen (Text);
  while ((End > Text) && IsSpace (End[-1])) {
    *--End = '\0';
  }

  return Text;
}

STATIC
CHAR8 *
NextLine (
  IN OUT CHAR8  **Cursor
  )
{
  CHAR8  *Line;
  CHAR8  *End;

  Line = *Cursor;
  if (*Line == '\0') {
    return NULL;
  }

  End = Line;
  while ((*End != '\0') && (*End != '\n')) {
    End++;
  }

  if (*End == '\n') {
    *End++ = '\0';
  }

  *Cursor = End;
  return Line;
}

STATIC
BOOLEAN
SplitLine (
  IN  CHAR8  *Line,
  OUT CHAR8  **Key,
  OUT CHAR8  **Value
  )
{
  Line = Trim (Line);
  if ((*Line == '\0') || (*Line == '#')) {
    return FALSE;
  }

  *Key = Line;
  while ((*Line != '\0') && !IsSpace (*Line)) {
    Line++;
  }

  if (*Line != '\0') {
    *Line++ = '\0';
  }

  *Value = Trim (Line);
  return TRUE;
}

STATIC
BOOLEAN
IsPrintable (
  IN CONST CHAR8  *Text
  )
{
  for ( ; *Text != '\0'; Text++) {
    if ((*Text < ' ') || (*Text > '~')) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
IsNo (
  IN CONST CHAR8  *Value
  )
{
  return (AsciiStriCmp (Value, "no") == 0) || (AsciiStriCmp (Value, "false") == 0) ||
         (AsciiStriCmp (Value, "off") == 0) || (AsciiStrCmp (Value, "0") == 0);
}

STATIC
BOOLEAN
CopyText (
  OUT CHAR8        *Destination,
  IN  UINTN        Size,
  IN  CONST CHAR8  *Source
  )
{
  if (!IsPrintable (Source) || (AsciiStrLen (Source) >= Size)) {
    return FALSE;
  }

  AsciiStrCpyS (Destination, Size, Source);
  return TRUE;
}

STATIC
BOOLEAN
CopyPath (
  OUT CHAR16       *Destination,
  IN  CONST CHAR8  *Source
  )
{
  UINTN  Index;

  if ((*Source == '\0') || !IsPrintable (Source)) {
    return FALSE;
  }

  Index = 0;
  if ((*Source != '/') && (*Source != '\\')) {
    Destination[Index++] = L'\\';
  }

  for ( ; *Source != '\0'; Source++) {
    if (Index == MAX_PATH - 1) {
      return FALSE;
    }

    Destination[Index++] = (*Source == '/') ? L'\\' : (CHAR16)*Source;
  }

  Destination[Index] = L'\0';
  return TRUE;
}

STATIC
BOOLEAN
AppendOptions (
  IN OUT CHAR8        *Options,
  IN     CONST CHAR8  *Value
  )
{
  UINTN  Length;

  Length = AsciiStrLen (Options);
  if (!IsPrintable (Value) || (Length + 1 + AsciiStrLen (Value) >= MAX_OPTIONS)) {
    return FALSE;
  }

  if ((Length > 0) && (*Value != '\0')) {
    Options[Length++] = ' ';
  }

  AsciiStrCpyS (Options + Length, MAX_OPTIONS - Length, Value);
  return TRUE;
}

STATIC
EFI_STATUS
ParseEntry (
  IN     CHAR8       *Text,
  IN OUT BOOT_ENTRY  *Entry
  )
{
  CHAR8    *Cursor;
  CHAR8    *Line;
  CHAR8    *Key;
  CHAR8    *Value;
  BOOLEAN  Valid;

  Entry->BaseCmdline = TRUE;
  Cursor             = Text;
  while ((Line = NextLine (&Cursor)) != NULL) {
    if (!SplitLine (Line, &Key, &Value)) {
      continue;
    }

    Valid = TRUE;
    if (AsciiStrCmp (Key, "title") == 0) {
      Valid = CopyText (Entry->Title, sizeof (Entry->Title), Value);
    } else if (AsciiStrCmp (Key, "version") == 0) {
      Valid = CopyText (Entry->Version, sizeof (Entry->Version), Value);
    } else if (AsciiStrCmp (Key, "sort-key") == 0) {
      Valid = CopyText (Entry->SortKey, sizeof (Entry->SortKey), Value);
    } else if (AsciiStrCmp (Key, "linux") == 0) {
      Valid = CopyPath (Entry->Linux, Value);
    } else if (AsciiStrCmp (Key, "initrd") == 0) {
      Valid = (Entry->InitrdCount < MAX_INITRDS) && CopyPath (Entry->Initrd[Entry->InitrdCount], Value);
      Entry->InitrdCount += Valid ? 1 : 0;
    } else if (AsciiStrCmp (Key, "devicetree") == 0) {
      Valid = CopyPath (Entry->Devicetree, Value);
    } else if (AsciiStrCmp (Key, "efi") == 0) {
      Valid = CopyPath (Entry->Efi, Value);
    } else if (AsciiStrCmp (Key, "options") == 0) {
      Valid = AppendOptions (Entry->Options, Value);
    } else if (AsciiStrCmp (Key, "linuxboot-base-cmdline") == 0) {
      Entry->BaseCmdline = !IsNo (Value);
    }

    if (!Valid) {
      Log ("linuxboot: entry %a: bad %a\n", Entry->Id, Key);
      return EFI_INVALID_PARAMETER;
    }
  }

  if ((Entry->Linux[0] == L'\0') == (Entry->Efi[0] == L'\0')) {
    Log ("linuxboot: entry %a: needs either linux or efi\n", Entry->Id);
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

STATIC
BOOLEAN
IsVersionChar (
  IN CHAR8  Char
  )
{
  return IsDigit (Char) || IsAlpha (Char) || (Char == '~') || (Char == '-') || (Char == '^') || (Char == '.');
}

STATIC
INTN
ComparePrefix (
  IN OUT CONST CHAR8  **Left,
  IN OUT CONST CHAR8  **Right,
  IN     CHAR8        Prefix
  )
{
  if ((**Left != Prefix) && (**Right != Prefix)) {
    return 0;
  }

  if (**Left != **Right) {
    return (**Left == Prefix) ? -1 : 1;
  }

  (*Left)++;
  (*Right)++;
  return 0;
}

STATIC
INTN
CompareVersions (
  IN CONST CHAR8  *Left,
  IN CONST CHAR8  *Right
  )
{
  CONST CHAR8  *LeftEnd;
  CONST CHAR8  *RightEnd;
  UINTN        Index;
  INTN         Order;

  for ( ; ; ) {
    while ((*Left != '\0') && !IsVersionChar (*Left)) {
      Left++;
    }

    while ((*Right != '\0') && !IsVersionChar (*Right)) {
      Right++;
    }

    Order = ComparePrefix (&Left, &Right, '~');
    if (Order != 0) {
      return Order;
    }

    if ((*Left == '\0') || (*Right == '\0')) {
      return (*Left == *Right) ? 0 : ((*Left == '\0') ? -1 : 1);
    }

    Order = ComparePrefix (&Left, &Right, '-');
    if (Order == 0) {
      Order = ComparePrefix (&Left, &Right, '^');
    }

    if (Order == 0) {
      Order = ComparePrefix (&Left, &Right, '.');
    }

    if (Order != 0) {
      return Order;
    }

    if (IsDigit (*Left) || IsDigit (*Right)) {
      if (!IsDigit (*Left) || !IsDigit (*Right)) {
        return IsDigit (*Left) ? 1 : -1;
      }

      while (*Left == '0') {
        Left++;
      }

      while (*Right == '0') {
        Right++;
      }

      for (LeftEnd = Left; IsDigit (*LeftEnd); LeftEnd++) {
      }

      for (RightEnd = Right; IsDigit (*RightEnd); RightEnd++) {
      }

      if ((LeftEnd - Left) != (RightEnd - Right)) {
        return ((LeftEnd - Left) < (RightEnd - Right)) ? -1 : 1;
      }
    } else {
      for (LeftEnd = Left; IsAlpha (*LeftEnd); LeftEnd++) {
      }

      for (RightEnd = Right; IsAlpha (*RightEnd); RightEnd++) {
      }
    }

    for (Index = 0; (Left + Index < LeftEnd) && (Right + Index < RightEnd); Index++) {
      if (Left[Index] != Right[Index]) {
        return ((UINT8)Left[Index] < (UINT8)Right[Index]) ? -1 : 1;
      }
    }

    if ((LeftEnd - Left) != (RightEnd - Right)) {
      return ((LeftEnd - Left) < (RightEnd - Right)) ? -1 : 1;
    }

    Left  = LeftEnd;
    Right = RightEnd;
  }
}

STATIC
INTN
CompareEntries (
  IN CONST BOOT_ENTRY  *Left,
  IN CONST BOOT_ENTRY  *Right
  )
{
  INTN  Order;

  if ((Left->SortKey[0] != '\0') || (Right->SortKey[0] != '\0')) {
    if (Left->SortKey[0] == '\0') {
      return 1;
    }

    if (Right->SortKey[0] == '\0') {
      return -1;
    }

    Order = AsciiStrCmp (Left->SortKey, Right->SortKey);
    if (Order != 0) {
      return Order;
    }
  }

  Order = CompareVersions (Right->Version, Left->Version);
  return (Order != 0) ? Order : CompareVersions (Right->Id, Left->Id);
}

STATIC
VOID
SortEntries (
  IN OUT BOOT_ENTRY  *Entries,
  IN     UINTN       Count
  )
{
  BOOT_ENTRY  Held;
  UINTN       Index;
  UINTN       Slot;

  for (Index = 1; Index < Count; Index++) {
    CopyMem (&Held, &Entries[Index], sizeof (Held));
    for (Slot = Index; (Slot > 0) && (CompareEntries (&Held, &Entries[Slot - 1]) < 0); Slot--) {
      CopyMem (&Entries[Slot], &Entries[Slot - 1], sizeof (Held));
    }

    CopyMem (&Entries[Slot], &Held, sizeof (Held));
  }
}

STATIC
BOOLEAN
MatchGlob (
  IN CONST CHAR8  *Pattern,
  IN CONST CHAR8  *Text
  )
{
  CONST CHAR8  *Star;
  CONST CHAR8  *Resume;

  Star   = NULL;
  Resume = NULL;
  while (*Text != '\0') {
    if (*Pattern == '*') {
      Star   = Pattern++;
      Resume = Text;
    } else if ((*Pattern == '?') || ((*Pattern != '\0') && (ToLower (*Pattern) == ToLower (*Text)))) {
      Pattern++;
      Text++;
    } else if (Star != NULL) {
      Pattern = Star + 1;
      Text    = ++Resume;
    } else {
      return FALSE;
    }
  }

  while (*Pattern == '*') {
    Pattern++;
  }

  return *Pattern == '\0';
}

STATIC
BOOT_ENTRY *
FindEntry (
  IN BOOT_ENTRY   *Entries,
  IN UINTN        Count,
  IN CONST CHAR8  *Pattern
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    if (MatchGlob (Pattern, Entries[Index].Id)) {
      return &Entries[Index];
    }
  }

  return NULL;
}

STATIC
VOID
LoadConfig (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT LOADER_CONFIG      *Config
  )
{
  CHAR8       *Text;
  UINTN       Size;
  CHAR8       *Cursor;
  CHAR8       *Line;
  CHAR8       *Key;
  CHAR8       *Value;
  EFI_STATUS  Status;

  ZeroMem (Config, sizeof (*Config));
  Status = ReadFile (Root, LOADER_CONF, (UINT8 **)&Text, &Size);
  if (EFI_ERROR (Status)) {
    if (Status != EFI_NOT_FOUND) {
      Log ("linuxboot: loader.conf: %r\n", Status);
    }

    return;
  }

  Cursor = Text;
  while ((Line = NextLine (&Cursor)) != NULL) {
    if (!SplitLine (Line, &Key, &Value)) {
      continue;
    }

    if (AsciiStrCmp (Key, "default") == 0) {
      if (!CopyText (Config->Default, sizeof (Config->Default), Value)) {
        Log ("linuxboot: loader.conf: bad default\n");
      }
    } else if (AsciiStrCmp (Key, "linuxboot-log") == 0) {
      Config->FileLog = !IsNo (Value);
    }
  }

  gBS->FreePool (Text);
}

STATIC
BOOLEAN
EntryName (
  IN  CONST CHAR16  *FileName,
  OUT CHAR8         *Id
  )
{
  UINTN  Length;
  UINTN  Suffix;
  UINTN  Index;

  Length = StrLen (FileName);
  Suffix = StrLen (ENTRY_SUFFIX);
  if ((Length <= Suffix) || (Length - Suffix >= MAX_ID)) {
    return FALSE;
  }

  for (Index = 0; Index < Suffix; Index++) {
    if ((FileName[Length - Suffix + Index] | 0x20) != ENTRY_SUFFIX[Index]) {
      return FALSE;
    }
  }

  for (Index = 0; Index < Length - Suffix; Index++) {
    if ((FileName[Index] <= L' ') || (FileName[Index] > L'~')) {
      return FALSE;
    }

    Id[Index] = (CHAR8)FileName[Index];
  }

  Id[Index] = '\0';
  return TRUE;
}

STATIC
VOID
LoadEntries (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT BOOT_ENTRY         *Entries,
  OUT UINTN              *Count
  )
{
  EFI_FILE_PROTOCOL  *Directory;
  EFI_FILE_INFO      *Info;
  BOOT_ENTRY         *Entry;
  CHAR8              Id[MAX_ID];
  CHAR16             Path[MAX_PATH];
  UINTN              Size;
  CHAR8              *Text;
  EFI_STATUS         Status;

  *Count = 0;
  Status = Root->Open (Root, &Directory, ENTRIES_DIR, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    if (Status != EFI_NOT_FOUND) {
      Log ("linuxboot: loader\\entries: %r\n", Status);
    }

    return;
  }

  Status = gBS->AllocatePool (EfiLoaderData, INFO_SIZE, (VOID **)&Info);
  if (EFI_ERROR (Status)) {
    Directory->Close (Directory);
    return;
  }

  for ( ; ; ) {
    Size = INFO_SIZE;
    if (EFI_ERROR (Directory->Read (Directory, &Size, Info)) || (Size == 0)) {
      break;
    }

    if (((Info->Attribute & EFI_FILE_DIRECTORY) != 0) || !EntryName (Info->FileName, Id)) {
      continue;
    }

    if (*Count == MAX_ENTRIES) {
      Log ("linuxboot: more than %u entries, the rest is ignored\n", MAX_ENTRIES);
      break;
    }

    Entry = &Entries[*Count];
    ZeroMem (Entry, sizeof (*Entry));
    AsciiStrCpyS (Entry->Id, sizeof (Entry->Id), Id);
    UnicodeSPrint (Path, sizeof (Path), L"%s\\%s", ENTRIES_DIR, Info->FileName);
    if (EFI_ERROR (ReadFile (Root, Path, (UINT8 **)&Text, &Size))) {
      Log ("linuxboot: entry %a: unreadable\n", Entry->Id);
      continue;
    }

    if (!EFI_ERROR (ParseEntry (Text, Entry))) {
      (*Count)++;
    }

    gBS->FreePool (Text);
  }

  gBS->FreePool (Info);
  Directory->Close (Directory);
  SortEntries (Entries, *Count);
}

STATIC
EFI_STATUS
ReadOneShot (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT CHAR8              *Value
  )
{
  EFI_FILE_PROTOCOL  *File;
  CHAR8              Text[MAX_ONESHOT];
  CHAR8              *Cursor;
  CHAR8              *Line;
  UINTN              Size;
  EFI_STATUS         Status;
  EFI_STATUS         Deleted;

  Value[0] = '\0';
  Status   = Root->Open (Root, &File, ONESHOT_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size   = sizeof (Text) - 1;
  Status = File->Read (File, &Size, Text);
  Text[EFI_ERROR (Status) ? 0 : Size] = '\0';
  Deleted                             = File->Delete (File);
  if (Deleted != EFI_SUCCESS) {
    Log ("linuxboot: one-shot not deleted (%r), ignored\n", Deleted);
    return EFI_ACCESS_DENIED;
  }

  Cursor = Text;
  Line   = NextLine (&Cursor);
  if (EFI_ERROR (Status) || (Line == NULL) || !CopyText (Value, MAX_ONESHOT, Trim (Line)) || (Value[0] == '\0')) {
    Value[0] = '\0';
    return EFI_ERROR (Status) ? Status : EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
WriteOneShot (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR8        *Value
  )
{
  EFI_FILE_PROTOCOL  *File;
  CHAR8              Text[MAX_ONESHOT];
  UINTN              Size;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, ONESHOT_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size   = AsciiSPrint (Text, sizeof (Text), "%a\n", Value);
  Status = File->Write (File, &Size, Text);
  if (!EFI_ERROR (Status)) {
    Status = File->Flush (File);
  }

  File->Close (File);
  return Status;
}

STATIC
EFI_STATUS
ReadInitrds (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  BOOT_ENTRY         *Entry,
  OUT UINT8              **Initrd,
  OUT UINTN              *InitrdSize
  )
{
  UINT8       *Parts[MAX_INITRDS];
  UINTN       Sizes[MAX_INITRDS];
  UINTN       Read;
  UINTN       Total;
  UINTN       Offset;
  UINTN       Index;
  EFI_STATUS  Status;

  *Initrd     = NULL;
  *InitrdSize = 0;
  Read        = 0;
  Total       = 0;
  Status      = EFI_SUCCESS;
  for (Index = 0; Index < Entry->InitrdCount; Index++) {
    Status = ReadFile (Root, Entry->Initrd[Index], &Parts[Index], &Sizes[Index]);
    if (EFI_ERROR (Status)) {
      Log ("linuxboot: entry %a: %s: %r\n", Entry->Id, Entry->Initrd[Index], Status);
      break;
    }

    Read++;
    Total += ALIGN_VALUE (Sizes[Index], 4);
  }

  if (!EFI_ERROR (Status) && (Read == 1)) {
    *Initrd     = Parts[0];
    *InitrdSize = Sizes[0];
    return EFI_SUCCESS;
  }

  if (!EFI_ERROR (Status) && (Read > 1)) {
    Status = gBS->AllocatePool (EfiLoaderData, Total, (VOID **)Initrd);
    if (!EFI_ERROR (Status)) {
      ZeroMem (*Initrd, Total);
      for (Offset = 0, Index = 0; Index < Read; Index++) {
        CopyMem (*Initrd + Offset, Parts[Index], Sizes[Index]);
        Offset += ALIGN_VALUE (Sizes[Index], 4);
      }

      *InitrdSize = Total;
    }
  }

  for (Index = 0; Index < Read; Index++) {
    gBS->FreePool (Parts[Index]);
  }

  return Status;
}

STATIC
EFI_STATUS
BuildCommandLine (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  BOOT_ENTRY         *Entry,
  OUT CHAR8              **CommandLine
  )
{
  CHAR8       *Base;
  UINTN       BaseLength;
  UINTN       Length;
  EFI_STATUS  Status;

  Base       = NULL;
  BaseLength = 0;
  if (Entry->BaseCmdline) {
    Status = ReadCommandLine (Root, BASE_CMDLINE, &Base, &BaseLength);
    if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
      return Status;
    }
  }

  Length = BaseLength + 1 + AsciiStrLen (Entry->Options);
  Status = (Length < MAX_COMMAND_LINE) ? gBS->AllocatePool (EfiLoaderData, Length + 1, (VOID **)CommandLine)
                                       : EFI_BAD_BUFFER_SIZE;
  if (!EFI_ERROR (Status)) {
    AsciiSPrint (
      *CommandLine,
      Length + 1,
      "%a%a%a",
      (Base != NULL) ? Base : "",
      ((BaseLength > 0) && (Entry->Options[0] != '\0')) ? " " : "",
      Entry->Options
      );
  }

  if (Base != NULL) {
    gBS->FreePool (Base);
  }

  return Status;
}

STATIC
KM_ROOT *
GetKmRoot (
  VOID
  )
{
  if (mKmRootStatus == EFI_NOT_STARTED) {
    mKmRootStatus = ReadVerifiedBootRoot (&mKmRoot);
  }

  return EFI_ERROR (mKmRootStatus) ? NULL : &mKmRoot;
}

STATIC
EFI_STATUS
StartLinuxEntry (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_FILE_PROTOCOL  *Root,
  IN BOOT_ENTRY         *Entry
  )
{
  UINT8       *Kernel;
  UINTN       KernelSize;
  UINTN       PackedSize;
  UINT8       *Initrd;
  UINTN       InitrdSize;
  UINT8       *Dtb;
  UINTN       DtbSize;
  CHAR16      *DtbName;
  CHAR8       *CommandLine;
  EFI_STATUS  Status;

  Status = ReadKernelImage (Root, Entry->Linux, &Kernel, &KernelSize, &PackedSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: entry %a: %s: %r\n", Entry->Id, Entry->Linux, Status);
    return Status;
  }

  DtbName = (Entry->Devicetree[0] != L'\0') ? Entry->Devicetree : BASE_DTB;
  Status  = ReadDtb (Root, DtbName, &Dtb, &DtbSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: entry %a: %s: %r\n", Entry->Id, DtbName, Status);
    goto FreeKernel;
  }

  Status = ReadInitrds (Root, Entry, &Initrd, &InitrdSize);
  if (EFI_ERROR (Status)) {
    goto FreeDtb;
  }

  Status = BuildCommandLine (Root, Entry, &CommandLine);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: entry %a: command line: %r\n", Entry->Id, Status);
    goto FreeInitrd;
  }

  Log (
    "linuxboot: entry %a: kernel 0x%lx bytes (packed 0x%lx), initrd 0x%lx, dtb 0x%lx, command line %lu characters\n",
    Entry->Id,
    KernelSize,
    PackedSize,
    InitrdSize,
    DtbSize,
    AsciiStrLen (CommandLine)
    );
  Status = BootLinux (ImageHandle, Kernel, KernelSize, Dtb, Initrd, InitrdSize, CommandLine, GetKmRoot ());
  gBS->FreePool (CommandLine);
FreeInitrd:
  if (Initrd != NULL) {
    gBS->FreePool (Initrd);
  }

FreeDtb:
  gBS->FreePool (Dtb);
FreeKernel:
  gBS->FreePool (Kernel);
  return Status;
}

STATIC
EFI_STATUS
StartEfiEntry (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_FILE_PROTOCOL  *Root,
  IN BOOT_ENTRY         *Entry
  )
{
  UINT8                      *Image;
  UINTN                      Size;
  EFI_HANDLE                 Child;
  EFI_LOADED_IMAGE_PROTOCOL  *Loaded;
  CHAR16                     *Options;
  UINTN                      Length;
  EFI_STATUS                 Status;

  Status = ReadFile (Root, Entry->Efi, &Image, &Size);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: entry %a: %s: %r\n", Entry->Id, Entry->Efi, Status);
    return Status;
  }

  Child  = NULL;
  Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Image, Size, &Child);
  gBS->FreePool (Image);
  if (EFI_ERROR (Status)) {
    if ((Status == EFI_SECURITY_VIOLATION) && (Child != NULL)) {
      gBS->UnloadImage (Child);
    }

    Log ("linuxboot: entry %a: LoadImage: %r\n", Entry->Id, Status);
    return Status;
  }

  Options = NULL;
  Length  = AsciiStrLen (Entry->Options);
  Status  = gBS->HandleProtocol (Child, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded);
  if (!EFI_ERROR (Status) && (Length > 0)) {
    Status = gBS->AllocatePool (EfiLoaderData, (Length + 1) * sizeof (CHAR16), (VOID **)&Options);
  }

  if (EFI_ERROR (Status)) {
    gBS->UnloadImage (Child);
    Log ("linuxboot: entry %a: loaded image: %r\n", Entry->Id, Status);
    return Status;
  }

  // LoadImage refuses a LINUXBOOT file path (Access Denied); unload frees FilePath
  Loaded->DeviceHandle = mLoaderDevice;
  Loaded->FilePath     = FileDevicePath (NULL, Entry->Efi);
  if (Options != NULL) {
    AsciiStrToUnicodeStrS (Entry->Options, Options, Length + 1);
    Loaded->LoadOptions     = Options;
    Loaded->LoadOptionsSize = (UINT32)((Length + 1) * sizeof (CHAR16));
  }

  Log ("linuxboot: entry %a: starting %s, %lu bytes\n", Entry->Id, Entry->Efi, Size);
  Status = gBS->StartImage (Child, NULL, NULL);
  Log ("linuxboot: entry %a: %s returned %r\n", Entry->Id, Entry->Efi, Status);
  if (Options != NULL) {
    gBS->FreePool (Options);
  }

  return Status;
}

STATIC
EFI_STATUS
StartEntry (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_FILE_PROTOCOL  *Root,
  IN BOOT_ENTRY         *Entry
  )
{
  Log ("linuxboot: booting %a (%a)\n", Entry->Id, (Entry->Title[0] != '\0') ? Entry->Title : "untitled");
  if (Entry->Efi[0] != L'\0') {
    return StartEfiEntry (ImageHandle, Root, Entry);
  }

  return StartLinuxEntry (ImageHandle, Root, Entry);
}

STATIC
EFI_STATUS
StartPlainFiles (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_FILE_PROTOCOL  *Root,
  IN BOOT_ENTRY         *Entry
  )
{
  ZeroMem (Entry, sizeof (*Entry));
  AsciiStrCpyS (Entry->Id, sizeof (Entry->Id), "plain");
  AsciiStrCpyS (Entry->Title, sizeof (Entry->Title), "LINUXBOOT files");
  StrCpyS (Entry->Linux, MAX_PATH, PLAIN_KERNEL);
  Entry->BaseCmdline = TRUE;
  if (HasFile (Root, PLAIN_INITRD)) {
    StrCpyS (Entry->Initrd[0], MAX_PATH, PLAIN_INITRD);
    Entry->InitrdCount = 1;
  }

  return HasFile (Root, PLAIN_KERNEL) ? StartEntry (ImageHandle, Root, Entry) : EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ChooseEntry (
  IN     BOOT_ENTRY  *Entries,
  IN     UINTN       Count,
  IN     BOOT_ENTRY  *Default OPTIONAL,
  IN OUT BOOT_ENTRY  **Choice
  )
{
  CHAR8        Labels[MAX_ENTRIES][MAX_MENU_LABEL];
  CONST CHAR8  *Items[MAX_ENTRIES + 1];
  BOOT_ENTRY   *Selected;
  UINTN        Index;
  UINTN        Chosen;
  EFI_STATUS   Status;

  for (Index = 0; Index < Count; Index++) {
    AsciiSPrint (
      Labels[Index],
      MAX_MENU_LABEL,
      (Entries[Index].Version[0] != '\0') ? "%a (%a)" : "%a",
      (Entries[Index].Title[0] != '\0') ? Entries[Index].Title : Entries[Index].Id,
      Entries[Index].Version
      );
    Items[Index] = Labels[Index];
  }

  Items[Count] = MENU_ANDROID;
  Selected     = (*Choice != NULL) ? *Choice : Default;
  Status       = RunMenu (Items, Count + 1, (Selected != NULL) ? (UINTN)(Selected - Entries) : 0, &Chosen);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: menu: %r\n", Status);
    return Status;
  }

  *Choice = (Chosen < Count) ? &Entries[Chosen] : NULL;
  Log ("linuxboot: menu: %a\n", (*Choice != NULL) ? (*Choice)->Id : "android, back to ABL");
  return EFI_SUCCESS;
}

EFI_STATUS
RunBootManager (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_FILE_PROTOCOL  *Root;
  LOADER_CONFIG      Config;
  BOOT_ENTRY         *Entries;
  BOOT_ENTRY         *OneShotEntry;
  BOOT_ENTRY         *DefaultEntry;
  BOOT_ENTRY         Plain;
  UINTN              Count;
  CHAR8              OneShot[MAX_ONESHOT];
  EFI_STATUS         OneShotStatus;
  BOOLEAN            MenuWanted;
  EFI_STATUS         Status;

  Status = OpenFileSystem (LOADER_PARTITION, LOADER_LABEL, &mLoaderDevice, &Root);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: LINUXBOOT partition: %r\n", Status);
    return Status;
  }

  LoadConfig (Root, &Config);
  if (Config.FileLog) {
    StartFileLog ();
  }

  Count  = 0;
  Status = gBS->AllocatePool (EfiLoaderData, MAX_ENTRIES * sizeof (BOOT_ENTRY), (VOID **)&Entries);
  if (EFI_ERROR (Status)) {
    Entries = NULL;
  } else {
    LoadEntries (Root, Entries, &Count);
  }

  MenuWanted    = MenuKeysHeld ();
  OneShotStatus = ReadOneShot (Root, OneShot);
  Log (
    "linuxboot: boot manager: %lu entries, default \"%a\", one-shot \"%a\" (%r), menu keys %u\n",
    Count,
    Config.Default,
    OneShot,
    OneShotStatus,
    MenuWanted
    );

  OneShotEntry = NULL;
  if (!EFI_ERROR (OneShotStatus)) {
    if (AsciiStrCmp (OneShot, ONESHOT_ANDROID) == 0) {
      Log ("linuxboot: one-shot android, back to ABL\n");
      Status = EFI_SUCCESS;
      goto Done;
    }

    if (AsciiStrCmp (OneShot, ONESHOT_MENU) == 0) {
      MenuWanted = TRUE;
    } else {
      OneShotEntry = FindEntry (Entries, Count, OneShot);
      if (OneShotEntry == NULL) {
        Log ("linuxboot: one-shot %a: no such entry\n", OneShot);
      }
    }
  }

  DefaultEntry = FindEntry (Entries, Count, (Config.Default[0] != '\0') ? Config.Default : "*");
  if ((DefaultEntry == NULL) && (Count > 0)) {
    Log ("linuxboot: default %a: no such entry, using %a\n", Config.Default, Entries[0].Id);
    DefaultEntry = &Entries[0];
  }

  if (MenuWanted && !EFI_ERROR (ChooseEntry (Entries, Count, DefaultEntry, &OneShotEntry)) && (OneShotEntry == NULL)) {
    Status = EFI_SUCCESS;
    goto Done;
  }

  if (OneShotEntry != NULL) {
    StartEntry (ImageHandle, Root, OneShotEntry);
  }

  if ((DefaultEntry != NULL) && (DefaultEntry != OneShotEntry)) {
    StartEntry (ImageHandle, Root, DefaultEntry);
  }

  StartPlainFiles (ImageHandle, Root, &Plain);
  if (RootOfTrustSent ()) {
    Log ("linuxboot: nothing booted, one-shot android for the next boot: %r\n", WriteOneShot (Root, ONESHOT_ANDROID));
  } else {
    Log ("linuxboot: nothing booted, back to ABL\n");
  }

  Status = EFI_NOT_FOUND;
Done:
  if (Entries != NULL) {
    gBS->FreePool (Entries);
  }

  Root->Close (Root);
  return Status;
}
