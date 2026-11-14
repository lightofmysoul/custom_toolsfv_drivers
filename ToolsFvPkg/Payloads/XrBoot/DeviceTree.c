#include "XrBoot.h"

#define DTB_SUFFIX      L".dtb"
#define DTBO_SUFFIX     L".dtbo"
#define MAX_DT_NAME     128
#define MAX_DT_PATH     256
#define DT_INFO_SIZE    (SIZE_OF_EFI_FILE_INFO + 512)
#define DT_EXTRA_SPACE  SIZE_64KB
#define CELL_SIZE       ((INT32)sizeof (UINT32))

typedef struct {
  UINT8     *Data;
  INT64     Match;
  CHAR16    Name[MAX_DT_NAME];
} DT_CHOICE;

STATIC
BOOLEAN
HasSuffix (
  IN CONST CHAR16  *Name,
  IN CONST CHAR16  *Suffix
  )
{
  UINTN  Length;
  UINTN  SuffixLength;
  UINTN  Index;

  Length       = StrLen (Name);
  SuffixLength = StrLen (Suffix);
  if (Length <= SuffixLength) {
    return FALSE;
  }

  for (Index = 0; Index < SuffixLength; Index++) {
    if ((Name[Length - SuffixLength + Index] | 0x20) != Suffix[Index]) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
INT64
SocMatch (
  IN CONST VOID        *Dtb,
  IN CONST BOARD_INFO  *Board
  )
{
  CONST UINT32  *Ids;
  INT32         Length;
  INT32         Index;
  INT64         Match;
  UINT64        Class;
  UINT32        Version;

  Ids = FdtGetProp (Dtb, 0, "qcom,msm-id", &Length);
  if ((Ids == NULL) || (Length <= 0) || (Length % (2 * CELL_SIZE) != 0)) {
    return -1;
  }

  Match = -1;
  for (Index = 0; Index < Length / CELL_SIZE; Index += 2) {
    if ((Fdt32ToCpu (Ids[Index]) & 0xFFFF) == (Board->ChipId & 0xFFFF)) {
      Version = Fdt32ToCpu (Ids[Index + 1]);
      Class   = (Version == Board->ChipVersion) ? 2 : ((Version < Board->ChipVersion) ? 1 : 0);
      Match   = MAX (Match, (INT64)((Class << 32) | Version));
    }
  }

  return Match;
}

STATIC
INT64
BoardMatch (
  IN CONST VOID        *Dtbo,
  IN CONST BOARD_INFO  *Board
  )
{
  CONST UINT32  *Ids;
  INT32         Length;
  UINT32        Revision;

  Ids = FdtGetProp (Dtbo, 0, "qcom,board-id", &Length);
  if ((Ids == NULL) || (Length <= 0) || (Length % (2 * CELL_SIZE) != 0) ||
      ((Fdt32ToCpu (Ids[0]) & 0xFF) != Board->PlatformType))
  {
    return -1;
  }

  Revision = Fdt32ToCpu (Ids[1]) & 0xFF;
  return (Revision <= Board->Revision) ? (INT64)Revision : -1;
}

STATIC
VOID
Consider (
  IN OUT DT_CHOICE     *Choice,
  IN     UINT8         *Data,
  IN     INT64         Match,
  IN     CONST CHAR16  *Name
  )
{
  if ((Match < 0) || (Match < Choice->Match) || ((Match == Choice->Match) && (StrCmp (Name, Choice->Name) > 0))) {
    gBS->FreePool (Data);
    return;
  }

  if (Choice->Data != NULL) {
    gBS->FreePool (Choice->Data);
  }

  Choice->Data  = Data;
  Choice->Match = Match;
  StrCpyS (Choice->Name, MAX_DT_NAME, Name);
}

STATIC
EFI_STATUS
ChooseFiles (
  IN     EFI_FILE_PROTOCOL  *Root,
  IN     EFI_FILE_PROTOCOL  *Directory,
  IN     CONST CHAR16       *Path,
  IN     EFI_FILE_INFO      *Info,
  IN     CONST BOARD_INFO   *Board,
  IN OUT DT_CHOICE          *Base,
  IN OUT DT_CHOICE          *Overlay,
  OUT    UINTN              *OverlayCount
  )
{
  CHAR16        FilePath[MAX_DT_PATH];
  CONST CHAR16  *Separator;
  BOOLEAN       IsOverlay;
  UINT8         *Data;
  UINTN         Size;
  EFI_STATUS    Status;

  *OverlayCount = 0;
  Separator     = ((Path[0] != L'\0') && (Path[StrLen (Path) - 1] == L'\\')) ? L"" : L"\\";
  for ( ; ; ) {
    Size   = DT_INFO_SIZE;
    Status = Directory->Read (Directory, &Size, Info);
    if (EFI_ERROR (Status) || (Size == 0)) {
      return Status;
    }

    IsOverlay = HasSuffix (Info->FileName, DTBO_SUFFIX);
    if (((Info->Attribute & EFI_FILE_DIRECTORY) != 0) || (!IsOverlay && !HasSuffix (Info->FileName, DTB_SUFFIX))) {
      continue;
    }

    Status = EFI_BAD_BUFFER_SIZE;
    if ((StrLen (Info->FileName) < MAX_DT_NAME) && (StrLen (Path) + 1 + StrLen (Info->FileName) < MAX_DT_PATH)) {
      UnicodeSPrint (FilePath, sizeof (FilePath), L"%s%s%s", Path, Separator, Info->FileName);
      Status = ReadFile (Root, FilePath, &Data, &Size);
    }

    if (!EFI_ERROR (Status) &&
        ((Size < sizeof (FDT_HEADER)) || (FdtCheckHeader (Data) != 0) || (FdtTotalSize (Data) > Size) || EFI_ERROR (CheckTree (Data))))
    {
      gBS->FreePool (Data);
      Status = EFI_COMPROMISED_DATA;
    }

    if (EFI_ERROR (Status)) {
      Log ("xrboot: %s%s%s: %r\n", Path, Separator, Info->FileName, Status);
      return Status;
    }

    if (IsOverlay) {
      (*OverlayCount)++;
      Consider (Overlay, Data, BoardMatch (Data, Board), Info->FileName);
    } else {
      Consider (Base, Data, SocMatch (Data, Board), Info->FileName);
    }
  }
}

STATIC
VOID
FreeCopies (
  IN VOID   **Copies,
  IN UINTN  Count
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    gBS->FreePool (Copies[Index]);
  }
}

STATIC
EFI_STATUS
AssembleDeviceTree (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  EFI_FILE_PROTOCOL  *Directory,
  IN  CONST CHAR16       *Path,
  IN  EFI_FILE_INFO      *Info,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  )
{
  BOARD_INFO   Board;
  DT_CHOICE    Base;
  DT_CHOICE    Overlay;
  UINTN        OverlayCount;
  HYP_OVERLAY  HypOverlays[MAX_HYP_OVERLAYS];
  VOID         *Copies[MAX_HYP_OVERLAYS];
  UINT8        *Overlays[MAX_HYP_OVERLAYS + 1];
  UINTN        HypCount;
  UINTN        CopyCount;
  UINTN        Count;
  UINTN        Size;
  UINTN        Index;
  UINT64       Start;
  CONST CHAR8  *Step;
  INT32        Error;
  EFI_STATUS   Status;

  Start  = GetMilliseconds ();
  Status = GetBoardInfo (&Board);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&Base, sizeof (Base));
  ZeroMem (&Overlay, sizeof (Overlay));
  Base.Match    = -1;
  Overlay.Match = -1;
  HypCount      = 0;
  CopyCount     = 0;
  Count         = 0;
  Status        = ChooseFiles (Root, Directory, Path, Info, &Board, &Base, &Overlay, &OverlayCount);
  if (!EFI_ERROR (Status) && ((Base.Data == NULL) || ((OverlayCount > 0) && (Overlay.Data == NULL)))) {
    Log ("xrboot: %s: %a matches this board\n", Path, (Base.Data == NULL) ? "no device tree" : "no overlay");
    Status = EFI_NOT_FOUND;
  }

  if (!EFI_ERROR (Status)) {
    Status = GetHypervisorOverlays (HypOverlays, &HypCount);
  }

  if (!EFI_ERROR (Status) && (Overlay.Data != NULL)) {
    Overlays[Count++] = Overlay.Data;
  }

  for (Index = 0; !EFI_ERROR (Status) && (Index < HypCount); Index++) {
    if ((HypOverlays[Index].Size < sizeof (FDT_HEADER)) || (FdtCheckHeader (HypOverlays[Index].Data) != 0) ||
        (FdtTotalSize (HypOverlays[Index].Data) > HypOverlays[Index].Size))
    {
      Log ("xrboot: hypervisor overlay %lu: no device tree in its 0x%lx bytes, skipped\n", Index, HypOverlays[Index].Size);
      continue;
    }

    Status = gBS->AllocatePool (EfiLoaderData, FdtTotalSize (HypOverlays[Index].Data), &Copies[CopyCount]);
    if (!EFI_ERROR (Status)) {
      CopyMem (Copies[CopyCount], HypOverlays[Index].Data, FdtTotalSize (HypOverlays[Index].Data));
      Overlays[Count++] = Copies[CopyCount++];
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = ApplyOverlays (Base.Data, Overlays, Count, DT_EXTRA_SPACE, Dtb, &Size);
  }

  if (!EFI_ERROR (Status)) {
    Step  = "base";
    Error = FdtOpenInto (*Dtb, *Dtb, (INT32)Size);
    if (Error == 0) {
      Step  = "uH regions";
      Error = AddUhRegions (*Dtb);
    }

    if (Error == 0) {
      UpdateSplashRegion (*Dtb);
      AddDdrDeviceType (*Dtb);
      Step  = "pack";
      Error = FdtPack (*Dtb);
    }

    if (Error != 0) {
      Log ("xrboot: %s: %a: %a\n", Path, Step, FdtStrerror (Error));
      gBS->FreePool (*Dtb);
      Status = EFI_COMPROMISED_DATA;
    } else {
      *DtbSize = FdtTotalSize (*Dtb);
    }
  }

  Log (
    "xrboot: %s: %s with %s and %lu hypervisor overlays, %lu ms: %r\n",
    Path,
    (Base.Data != NULL) ? Base.Name : L"-",
    (Overlay.Data != NULL) ? Overlay.Name : L"no overlay",
    CopyCount,
    GetMilliseconds () - Start,
    Status
    );
  FreeCopies (Copies, CopyCount);
  if (Base.Data != NULL) {
    gBS->FreePool (Base.Data);
  }

  if (Overlay.Data != NULL) {
    gBS->FreePool (Overlay.Data);
  }

  return Status;
}

EFI_STATUS
LoadDeviceTree (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Path,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  )
{
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              Size;
  BOOLEAN            IsDirectory;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  IsDirectory = FALSE;
  Status      = gBS->AllocatePool (EfiLoaderData, DT_INFO_SIZE, (VOID **)&Info);
  if (!EFI_ERROR (Status)) {
    Size   = DT_INFO_SIZE;
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, Info);
    if (!EFI_ERROR (Status) && ((Info->Attribute & EFI_FILE_DIRECTORY) != 0)) {
      IsDirectory = TRUE;
      Status      = AssembleDeviceTree (Root, File, Path, Info, Dtb, DtbSize);
    }

    gBS->FreePool (Info);
  }

  File->Close (File);
  if (!EFI_ERROR (Status) && !IsDirectory) {
    Status = ReadDtb (Root, Path, Dtb, DtbSize);
  }

  return Status;
}
