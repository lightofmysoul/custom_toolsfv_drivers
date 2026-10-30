#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DevicePathToText.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/HiiFont.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define CHAIN_PARTITION  L"pad"
#define CHAIN_LABEL      L"LINUXBOOT"
#define CHAIN_FILE       L"linuxboot.efi"
#define MAX_CHAIN_SIZE   SIZE_4MB

#define MAX_SURFACES   4
#define MAX_MODES      16
#define MAX_EVENTS     64
#define SAMPLE_GRID    64
#define LIT_LEVEL      0x20
#define MIN_SIDE       64
#define FRAMES         3
#define SHOW_MS        120000
#define RELEASE_MS     10000
#define POLL_US        10000
#define KEY_SAMPLES    5
#define KEY_SAMPLE_US  20000
#define KEY_VOLUP      BIT0
#define KEY_VOLDOWN    BIT1
#define KEY_POWER      BIT7

#define START_OFFSET  324
#define OFFSET_STEP   8
#define MAX_OFFSET    800
#define CENTER_DY     40
#define BOX_SIDE      1200
#define LINE          12

#define BOX_COLOR   0x0C0C0C
#define MARK_COLOR  0xB0B0B0

typedef
EFI_STATUS
(EFIAPI *QCOM_GOP_QUERY_SECONDARY_MODE)(
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  **Info,
  OUT UINT8                                 *Flags
  );

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL        Gop;
  QCOM_GOP_QUERY_SECONDARY_MODE       QuerySecondaryMode;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT    SecondaryBlt;
} QCOM_GRAPHICS_OUTPUT_PROTOCOL;

typedef struct {
  EFI_GRAPHICS_OUTPUT_PROTOCOL        *Gop;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT    Blt;
  UINTN                               Width;
  UINTN                               Height;
} SURFACE;

typedef struct {
  UINTN    X;
  UINTN    Y;
  UINTN    Width;
  UINTN    Height;
} AREA;

typedef struct {
  UINT64          Ms;
  UINTN           Offset;
  EFI_KEY_DATA    Key;
} KEY_EVENT;

STATIC EFI_GUID      mPartitionRecordGuid = PARTITION_RECORD_GUID;
STATIC CONST UINT32  mFrameColors[FRAMES] = { 0x808080, 0x900000, 0x009000 };
STATIC SURFACE       mSurfaces[MAX_SURFACES];
STATIC UINTN         mSurfaceCount;
STATIC UINTN         mOffset = START_OFFSET;
STATIC KEY_EVENT     mEvents[MAX_EVENTS];
STATIC UINTN         mEventCount;

STATIC
VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Line[192];

  if (gST->ConOut == NULL) {
    return;
  }

  VA_START (Marker, Format);
  UnicodeVSPrintAsciiFormat (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  gST->ConOut->OutputString (gST->ConOut, Line);
}

STATIC
UINT64
NowMs (
  VOID
  )
{
  UINT64  Count;
  UINT64  Frequency;

  __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (Count));
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (Frequency));
  return (Frequency >= 1000) ? Count / (Frequency / 1000) : 0;
}

STATIC
UINT8
Level (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Pixel
  )
{
  return (UINT8)MAX (Pixel->Red, MAX (Pixel->Green, Pixel->Blue));
}

STATIC
VOID
LogConsole (
  VOID
  )
{
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *Out;
  VOID                             *Interface;
  UINTN                            Columns;
  UINTN                            Rows;
  INT32                            Mode;

  Out = gST->ConOut;
  if ((Out != NULL) && (Out->Mode != NULL)) {
    Log (
      "gopprobe: ConOut mode %d of %d, GOP on its handle: %r\n",
      Out->Mode->Mode,
      Out->Mode->MaxMode,
      gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, &Interface)
      );
    for (Mode = 0; (Mode < Out->Mode->MaxMode) && (Mode < MAX_MODES); Mode++) {
      if (!EFI_ERROR (Out->QueryMode (Out, (UINTN)Mode, &Columns, &Rows))) {
        Log ("gopprobe: ConOut mode %d: %lu x %lu\n", Mode, (UINT64)Columns, (UINT64)Rows);
      }
    }
  }

  Log ("gopprobe: HII font: %r\n", gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL, &Interface));
}

STATIC
VOID
LogModes (
  IN UINTN                         Number,
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop
  )
{
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Other;
  EFI_PIXEL_BITMASK                     *Masks;
  UINTN                                 Size;
  UINT32                                Mode;

  Info = Gop->Mode->Info;
  Log (
    "gopprobe: gop %lu: mode %u of %u, %ux%u, format %u, %u pixels per line, frame buffer 0x%lx, 0x%lx bytes\n",
    (UINT64)Number,
    Gop->Mode->Mode,
    Gop->Mode->MaxMode,
    Info->HorizontalResolution,
    Info->VerticalResolution,
    (UINT32)Info->PixelFormat,
    Info->PixelsPerScanLine,
    Gop->Mode->FrameBufferBase,
    (UINT64)Gop->Mode->FrameBufferSize
    );
  if (Info->PixelFormat == PixelBitMask) {
    Masks = &Info->PixelInformation;
    Log (
      "gopprobe: gop %lu: masks red 0x%x, green 0x%x, blue 0x%x, reserved 0x%x\n",
      (UINT64)Number,
      Masks->RedMask,
      Masks->GreenMask,
      Masks->BlueMask,
      Masks->ReservedMask
      );
  }

  for (Mode = 0; (Mode < Gop->Mode->MaxMode) && (Mode < MAX_MODES); Mode++) {
    if (!EFI_ERROR (Gop->QueryMode (Gop, Mode, &Size, &Other))) {
      Log (
        "gopprobe: gop %lu: mode %u: %ux%u, format %u\n",
        (UINT64)Number,
        Mode,
        Other->HorizontalResolution,
        Other->VerticalResolution,
        (UINT32)Other->PixelFormat
        );
      gBS->FreePool (Other);
    }
  }
}

STATIC
VOID
SampleScreen (
  IN UINTN    Number,
  IN SURFACE  *Surface
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Line;
  UINTN                          Row;
  UINTN                          Column;
  UINTN                          X;
  UINTN                          Y;
  UINTN                          Lit;
  UINTN                          Left;
  UINTN                          Top;
  UINTN                          Right;
  UINTN                          Bottom;
  UINT8                          Pixel;
  UINT8                          Brightest;
  EFI_STATUS                     Status;

  if ((Surface->Width == 0) || (Surface->Height == 0) ||
      EFI_ERROR (gBS->AllocatePool (EfiLoaderData, Surface->Width * sizeof (*Line), (VOID **)&Line)))
  {
    return;
  }

  Lit       = 0;
  Left      = MAX_UINTN;
  Top       = MAX_UINTN;
  Right     = 0;
  Bottom    = 0;
  Brightest = 0;
  Status    = EFI_SUCCESS;
  for (Row = 0; (Row < SAMPLE_GRID) && !EFI_ERROR (Status); Row++) {
    Y      = (Row * 2 + 1) * Surface->Height / (SAMPLE_GRID * 2);
    Status = Surface->Blt (Surface->Gop, Line, EfiBltVideoToBltBuffer, 0, Y, 0, 0, Surface->Width, 1, 0);
    for (Column = 0; (Column < SAMPLE_GRID) && !EFI_ERROR (Status); Column++) {
      X     = (Column * 2 + 1) * Surface->Width / (SAMPLE_GRID * 2);
      Pixel = Level (&Line[X]);
      if (Pixel > Brightest) {
        Brightest = Pixel;
      }

      if (Pixel >= LIT_LEVEL) {
        Lit++;
        Left   = MIN (Left, X);
        Top    = MIN (Top, Y);
        Right  = MAX (Right, X);
        Bottom = MAX (Bottom, Y);
      }
    }
  }

  if (EFI_ERROR (Status)) {
    Log ("gopprobe: surface %lu: read back: %r\n", (UINT64)Number, Status);
  } else if (Lit == 0) {
    Log ("gopprobe: surface %lu: screen dark, brightest 0x%x\n", (UINT64)Number, Brightest);
  } else {
    Log (
      "gopprobe: surface %lu: %lu of %u samples lit, x %lu-%lu, y %lu-%lu, brightest 0x%x\n",
      (UINT64)Number,
      (UINT64)Lit,
      SAMPLE_GRID * SAMPLE_GRID,
      (UINT64)Left,
      (UINT64)Right,
      (UINT64)Top,
      (UINT64)Bottom,
      Brightest
      );
  }

  gBS->FreePool (Line);
}

STATIC
VOID
AddSurface (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop,
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT  Blt,
  IN UINTN                             Width,
  IN UINTN                             Height
  )
{
  SURFACE  *Surface;

  if (mSurfaceCount == MAX_SURFACES) {
    return;
  }

  Surface         = &mSurfaces[mSurfaceCount];
  Surface->Gop    = Gop;
  Surface->Blt    = Blt;
  Surface->Width  = Width;
  Surface->Height = Height;
  SampleScreen (mSurfaceCount, Surface);
  mSurfaceCount++;
}

STATIC
BOOLEAN
IsDisplayDxeGop (
  IN EFI_DEVICE_PATH_PROTOCOL  *Path
  )
{
  VENDOR_DEVICE_PATH  *Vendor;

  Vendor = (VENDOR_DEVICE_PATH *)Path;
  return (Path != NULL) && (Path->Type == HARDWARE_DEVICE_PATH) && (Path->SubType == HW_VENDOR_DP) &&
         (((UINTN)Path->Length[0] | ((UINTN)Path->Length[1] << 8)) >= sizeof (VENDOR_DEVICE_PATH)) &&
         CompareGuid (&Vendor->Guid, &gEfiGraphicsOutputProtocolGuid);
}

STATIC
VOID
AddSecondary (
  IN UINTN                          Number,
  IN QCOM_GRAPHICS_OUTPUT_PROTOCOL  *Qcom
  )
{
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINTN                                 Size;
  UINT8                                 Flags[4];
  EFI_STATUS                            Status;

  ZeroMem (Flags, sizeof (Flags));
  Info   = NULL;
  Status = Qcom->QuerySecondaryMode (&Qcom->Gop, 0, &Size, &Info, Flags);
  if (EFI_ERROR (Status) || (Info == NULL)) {
    Log ("gopprobe: gop %lu: secondary mode: %r\n", (UINT64)Number, Status);
    return;
  }

  Log (
    "gopprobe: gop %lu: secondary %ux%u, format %u, %u pixels per line, flags %02x %02x %02x %02x\n",
    (UINT64)Number,
    Info->HorizontalResolution,
    Info->VerticalResolution,
    (UINT32)Info->PixelFormat,
    Info->PixelsPerScanLine,
    Flags[0],
    Flags[1],
    Flags[2],
    Flags[3]
    );
  AddSurface (&Qcom->Gop, Qcom->SecondaryBlt, Info->HorizontalResolution, Info->VerticalResolution);
  gBS->FreePool (Info);
}

STATIC
VOID
FindGops (
  VOID
  )
{
  EFI_HANDLE                        *Handles;
  UINTN                             Count;
  UINTN                             Index;
  EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop;
  EFI_DEVICE_PATH_PROTOCOL          *Path;
  EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *ToText;
  CHAR16                            *Text;
  EFI_STATUS                        Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  Log ("gopprobe: GOP handles: %lu (%r)\n", EFI_ERROR (Status) ? 0 : (UINT64)Count, Status);
  if (EFI_ERROR (Status)) {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&ToText))) {
    ToText = NULL;
  }

  for (Index = 0; (Index < Count) && (mSurfaceCount < MAX_SURFACES); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) ||
        (Gop->Mode == NULL) || (Gop->Mode->Info == NULL))
    {
      continue;
    }

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, (VOID **)&Path))) {
      Path = NULL;
    }

    Text = ((ToText != NULL) && (Path != NULL)) ? ToText->ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
    Log (
      "gopprobe: gop %lu: handle %p%a, path %s\n",
      (UINT64)Index,
      Handles[Index],
      (Handles[Index] == gST->ConsoleOutHandle) ? " (ConOut)" : "",
      (Text != NULL) ? Text : L"none"
      );
    if (Text != NULL) {
      gBS->FreePool (Text);
    }

    LogModes (Index, Gop);
    AddSurface (Gop, Gop->Blt, Gop->Mode->Info->HorizontalResolution, Gop->Mode->Info->VerticalResolution);
    if (IsDisplayDxeGop (Path)) {
      AddSecondary (Index, (QCOM_GRAPHICS_OUTPUT_PROTOCOL *)Gop);
    }
  }

  gBS->FreePool (Handles);
}

STATIC
VOID
Fill (
  IN SURFACE  *Surface,
  IN UINT32   Color,
  IN UINTN    X,
  IN UINTN    Y,
  IN UINTN    Width,
  IN UINTN    Height
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Pixel;

  if ((X >= Surface->Width) || (Y >= Surface->Height)) {
    return;
  }

  Width  = MIN (Width, Surface->Width - X);
  Height = MIN (Height, Surface->Height - Y);
  if ((Width == 0) || (Height == 0)) {
    return;
  }

  Pixel.Blue     = (UINT8)Color;
  Pixel.Green    = (UINT8)(Color >> 8);
  Pixel.Red      = (UINT8)(Color >> 16);
  Pixel.Reserved = 0;
  Surface->Blt (Surface->Gop, &Pixel, EfiBltVideoFill, 0, 0, X, Y, Width, Height, 0);
}

STATIC
VOID
DrawFrame (
  IN SURFACE  *Surface,
  IN UINT32   Color,
  IN UINTN    X,
  IN UINTN    Y,
  IN UINTN    Width,
  IN UINTN    Height,
  IN UINTN    Thickness
  )
{
  if ((Width < Thickness * 2) || (Height < Thickness * 2)) {
    return;
  }

  Fill (Surface, Color, X, Y, Width, Thickness);
  Fill (Surface, Color, X, Y + Height - Thickness, Width, Thickness);
  Fill (Surface, Color, X, Y, Thickness, Height);
  Fill (Surface, Color, X + Width - Thickness, Y, Thickness, Height);
}

STATIC
VOID
GetBox (
  IN  SURFACE  *Surface,
  IN  UINTN    Number,
  OUT AREA     *Box
  )
{
  UINTN  CenterX;
  UINTN  CenterY;

  CenterX = Surface->Width / 2;
  if (mSurfaceCount > 1) {
    CenterX = (Number == 0) ? CenterX + mOffset : CenterX - MIN (mOffset, CenterX);
  }

  CenterY     = Surface->Height / 2 + CENTER_DY;
  Box->Width  = MIN (BOX_SIDE, Surface->Width);
  Box->Height = MIN (BOX_SIDE, Surface->Height);
  Box->X      = (CenterX > Box->Width / 2) ? CenterX - Box->Width / 2 : 0;
  Box->Y      = (CenterY > Box->Height / 2) ? CenterY - Box->Height / 2 : 0;
}

STATIC
VOID
DrawTarget (
  IN SURFACE  *Surface,
  IN UINTN    Number
  )
{
  AREA   Box;
  UINTN  Frame;
  UINTN  Inset;
  UINTN  CenterX;
  UINTN  CenterY;
  UINTN  Size;
  UINTN  Bar;
  UINTN  X;
  UINTN  Y;
  UINTN  Dot;

  if ((Surface->Width < MIN_SIDE) || (Surface->Height < MIN_SIDE)) {
    return;
  }

  GetBox (Surface, Number, &Box);
  Fill (Surface, 0, 0, 0, Surface->Width, Surface->Height);
  Fill (Surface, BOX_COLOR, Box.X, Box.Y, Box.Width, Box.Height);
  for (Frame = 0; Frame < FRAMES; Frame++) {
    Inset = Frame * Box.Width / 12;
    DrawFrame (
      Surface,
      mFrameColors[Frame],
      Box.X + Inset,
      Box.Y + Inset,
      Box.Width - Inset * 2,
      Box.Height - Inset * 2,
      LINE
      );
  }

  CenterX = Box.X + Box.Width / 2;
  CenterY = Box.Y + Box.Height / 2;
  Fill (Surface, MARK_COLOR, CenterX - Box.Width / 6, CenterY - LINE / 2, Box.Width / 3, LINE);
  Fill (Surface, MARK_COLOR, CenterX - LINE / 2, CenterY - Box.Height / 6, LINE, Box.Height / 3);

  Size = Box.Height / 8;
  Bar  = MAX (Size / 5, 2);
  X    = CenterX - Size * 3 / 10;
  Y    = Box.Y + Box.Height * 23 / 120;
  Fill (Surface, MARK_COLOR, X, Y, Bar, Size);
  Fill (Surface, MARK_COLOR, X, Y, Size * 3 / 5, Bar);
  Fill (Surface, MARK_COLOR, X, Y + Size * 2 / 5, Size / 2, Bar);
  for (Dot = 0; Dot <= Number; Dot++) {
    Fill (Surface, MARK_COLOR, X + Size * 4 / 5 + Dot * Bar * 2, Y, Bar, Bar);
  }
}

STATIC
VOID
DrawAll (
  VOID
  )
{
  UINTN  Number;

  for (Number = 0; Number < mSurfaceCount; Number++) {
    DrawTarget (&mSurfaces[Number], Number);
  }
}

STATIC
EFI_STATUS
ReadHeldKeys (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input,
  OUT UINT16                             *Keys
  )
{
  EFI_KEY_DATA  Key;
  UINTN         Sample;
  EFI_STATUS    Status;

  *Keys  = 0;
  Status = Input->Reset (Input, FALSE);
  for (Sample = 0; (Sample < KEY_SAMPLES) && !EFI_ERROR (Status); Sample++) {
    gBS->Stall (KEY_SAMPLE_US);
    ZeroMem (&Key, sizeof (Key));
    Status = Input->ReadKeyStrokeEx (Input, &Key);
    if (Status == EFI_NOT_READY) {
      Status = EFI_SUCCESS;
    } else if (!EFI_ERROR (Status)) {
      *Keys |= Key.Key.ScanCode;
      Status = Input->Reset (Input, FALSE);
    }
  }

  return Status;
}

STATIC
BOOLEAN
WaitForRelease (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input,
  OUT UINT64                             *Waited
  )
{
  UINT64  Start;
  UINT16  Keys;

  Start = NowMs ();
  do {
    if (EFI_ERROR (ReadHeldKeys (Input, &Keys))) {
      break;
    }

    if (Keys == 0) {
      *Waited = NowMs () - Start;
      return TRUE;
    }
  } while (NowMs () - Start < RELEASE_MS);

  *Waited = NowMs () - Start;
  return FALSE;
}

STATIC
CONST CHAR8 *
RunAlign (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input,
  OUT UINT64                             *Lasted
  )
{
  EFI_KEY_DATA  Key;
  UINT64        Start;
  EFI_STATUS    Status;

  Start = NowMs ();
  while (NowMs () - Start < SHOW_MS) {
    ZeroMem (&Key, sizeof (Key));
    Status = Input->ReadKeyStrokeEx (Input, &Key);
    if (Status == EFI_NOT_READY) {
      gBS->Stall (POLL_US);
      continue;
    }

    *Lasted = NowMs () - Start;
    if (EFI_ERROR (Status)) {
      Log ("gopprobe: ReadKeyStrokeEx: %r\n", Status);
      return "read error";
    }

    if ((Key.Key.ScanCode & KEY_POWER) == 0) {
      if (Key.Key.ScanCode == KEY_VOLUP) {
        mOffset = MIN (mOffset + OFFSET_STEP, MAX_OFFSET);
      } else if (Key.Key.ScanCode == KEY_VOLDOWN) {
        mOffset = (mOffset > OFFSET_STEP) ? mOffset - OFFSET_STEP : 0;
      }
    }

    if (mEventCount < MAX_EVENTS) {
      mEvents[mEventCount].Ms     = *Lasted;
      mEvents[mEventCount].Offset = mOffset;
      CopyMem (&mEvents[mEventCount].Key, &Key, sizeof (Key));
    }

    mEventCount++;
    if ((Key.Key.ScanCode & KEY_POWER) != 0) {
      return "Power";
    }

    DrawAll ();
  }

  *Lasted = NowMs () - Start;
  return "timeout";
}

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

STATIC
EFI_STATUS
OpenChainVolume (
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
        (StrnCmp (Entry->PartitionName, CHAIN_PARTITION, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem)) ||
        EFI_ERROR (FileSystem->OpenVolume (FileSystem, Root)))
    {
      *Root = NULL;
    } else if (!HasLabel (*Root, CHAIN_LABEL)) {
      (*Root)->Close (*Root);
      *Root = NULL;
    }
  }

  gBS->FreePool (Handles);
  return (*Root != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ReadChainFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  OUT VOID               **Buffer,
  OUT UINTN              *Size
  )
{
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  UINTN              Read;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, CHAIN_FILE, EFI_FILE_MODE_READ, 0);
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

  if (!EFI_ERROR (Status) && ((Info->FileSize == 0) || (Info->FileSize > MAX_CHAIN_SIZE))) {
    Status = EFI_BAD_BUFFER_SIZE;
  }

  if (!EFI_ERROR (Status)) {
    *Size  = (UINTN)Info->FileSize;
    Status = gBS->AllocatePool (EfiLoaderData, *Size, Buffer);
  }

  if (!EFI_ERROR (Status)) {
    Read   = *Size;
    Status = File->Read (File, &Read, *Buffer);
    if (!EFI_ERROR (Status) && (Read != *Size)) {
      Status = EFI_END_OF_FILE;
    }

    if (EFI_ERROR (Status)) {
      gBS->FreePool (*Buffer);
    }
  }

  if (Info != NULL) {
    gBS->FreePool (Info);
  }

  File->Close (File);
  return Status;
}

STATIC
EFI_STATUS
Chain (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_FILE_PROTOCOL  *Root;
  VOID               *Buffer;
  UINTN              Size;
  EFI_HANDLE         Child;
  EFI_STATUS         Status;

  Status = OpenChainVolume (&Root);
  if (!EFI_ERROR (Status)) {
    Status = ReadChainFile (Root, &Buffer, &Size);
    Root->Close (Root);
  }

  if (EFI_ERROR (Status)) {
    Log ("gopprobe: %s on %s: %r, not chained\n", CHAIN_FILE, CHAIN_LABEL, Status);
    return Status;
  }

  Child  = NULL;
  Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Buffer, Size, &Child);
  gBS->FreePool (Buffer);
  if (EFI_ERROR (Status)) {
    if ((Status == EFI_SECURITY_VIOLATION) && (Child != NULL)) {
      gBS->UnloadImage (Child);
    }

    Log ("gopprobe: LoadImage %s: %r\n", CHAIN_FILE, Status);
    return Status;
  }

  Log ("gopprobe: starting %s, %lu bytes\n", CHAIN_FILE, (UINT64)Size);
  Status = gBS->StartImage (Child, NULL, NULL);
  Log ("gopprobe: %s returned %r\n", CHAIN_FILE, Status);
  return Status;
}

EFI_STATUS
EFIAPI
GopProbeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input;
  EFI_KEY_DATA                       *Key;
  EFI_STATUS                         Status;
  CONST CHAR8                        *End;
  UINT16                             Keys;
  BOOLEAN                            StartReleased;
  BOOLEAN                            EndReleased;
  UINT64                             Start;
  UINT64                             Drawn;
  UINT64                             Held;
  UINT64                             Lasted;
  UINT64                             Waited;
  UINTN                              Index;

  Start = NowMs ();
  Log ("gopprobe: start at %lu ms\n", Start);
  LogConsole ();
  FindGops ();

  Keys   = 0;
  Status = gBS->OpenProtocol (
                  gST->ConsoleInHandle,
                  &gEfiSimpleTextInputExProtocolGuid,
                  (VOID **)&Input,
                  ImageHandle,
                  NULL,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    Input = NULL;
  } else {
    Status = ReadHeldKeys (Input, &Keys);
  }

  Log ("gopprobe: keys at start 0x%02x (%r)\n", Keys, Status);

  DrawAll ();

  Drawn         = NowMs ();
  End           = "no menu";
  StartReleased = TRUE;
  EndReleased   = TRUE;
  Held          = 0;
  Lasted        = 0;
  Waited        = 0;
  if ((Input != NULL) && !EFI_ERROR (Status) && (mSurfaceCount > 0)) {
    if (Keys != 0) {
      StartReleased = WaitForRelease (Input, &Held);
    }

    End         = RunAlign (Input, &Lasted);
    EndReleased = WaitForRelease (Input, &Waited);
    Input->Reset (Input, FALSE);
  }

  for (Index = 0; Index < mSurfaceCount; Index++) {
    Fill (&mSurfaces[Index], 0, 0, 0, mSurfaces[Index].Width, mSurfaces[Index].Height);
  }

  Log (
    "gopprobe: target on %lu surfaces at %lu ms, start keys %a after %lu ms\n",
    (UINT64)mSurfaceCount,
    Drawn,
    StartReleased ? "released" : "still held",
    Held
    );
  Log (
    "gopprobe: align: %a after %lu ms, offset %u -> %lu px, %lu key events\n",
    End,
    Lasted,
    START_OFFSET,
    (UINT64)mOffset,
    (UINT64)mEventCount
    );
  for (Index = 0; Index < MIN (mEventCount, MAX_EVENTS); Index++) {
    Key = &mEvents[Index].Key;
    Log (
      "gopprobe: key at +%lu ms: scan 0x%x, char 0x%x, shift 0x%x, toggle 0x%x, offset %lu\n",
      mEvents[Index].Ms,
      Key->Key.ScanCode,
      Key->Key.UnicodeChar,
      Key->KeyState.KeyShiftState,
      Key->KeyState.KeyToggleState,
      (UINT64)mEvents[Index].Offset
      );
  }

  Log ("gopprobe: end keys %a after %lu ms\n", EndReleased ? "released" : "still held", Waited);
  if (Input != NULL) {
    gBS->CloseProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, ImageHandle, NULL);
  }

  return Chain (ImageHandle);
}
