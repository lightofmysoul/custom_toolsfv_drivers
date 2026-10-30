#include "LinuxBoot.h"

#define KEY_VOLUP        BIT0
#define KEY_VOLDOWN      BIT1
#define KEY_POWER        BIT7
#define MENU_KEYS        (KEY_VOLDOWN | KEY_POWER)
#define KEY_SAMPLES      5
#define KEY_SAMPLE_US    20000
#define RELEASE_POLLS    100
#define POLL_US          10000
#define TIMEOUT_POLLS    6000
#define BLANK_POLLS      12000
#define MAX_SURFACES     2
#define NOSE_OFFSET      324
#define CENTER_DY        40
#define REGION_SIDE      1200
#define SCALE            4
#define CELL_WIDTH       (FONT_WIDTH * SCALE)
#define CELL_HEIGHT      (FONT_HEIGHT * SCALE)
#define HEADER_ROWS      2
#define FOOTER_ROWS      2
#define TITLE_COLOR      0xFFFFFF
#define TEXT_COLOR       0xA0A0A0
#define SELECTED_COLOR   0xC0C0C0
#define HINT_COLOR       0x606060
#define MENU_TITLE       "LinuxBoot"
#define MENU_HINT        "VolUp/VolDown: move, Power: boot"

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
  UINTN                               X;
  UINTN                               Y;
} SURFACE;

typedef struct {
  SURFACE                          Surfaces[MAX_SURFACES];
  UINTN                            SurfaceCount;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL    *Buffer;
  UINTN                            Width;
  UINTN                            Height;
  UINTN                            Columns;
  UINTN                            Rows;
} SCREEN;

STATIC
EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *
GetInput (
  VOID
  )
{
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input;

  if ((gST->ConsoleInHandle == NULL) ||
      EFI_ERROR (gBS->HandleProtocol (gST->ConsoleInHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID **)&Input)))
  {
    return NULL;
  }

  return Input;
}

STATIC
UINT16
ReadHeldKeys (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input
  )
{
  EFI_KEY_DATA  Key;
  UINT16        Keys;
  UINTN         Sample;

  Keys = 0;
  Input->Reset (Input, FALSE);
  for (Sample = 0; Sample < KEY_SAMPLES; Sample++) {
    gBS->Stall (KEY_SAMPLE_US);
    ZeroMem (&Key, sizeof (Key));
    if (!EFI_ERROR (Input->ReadKeyStrokeEx (Input, &Key))) {
      Keys |= Key.Key.ScanCode;
      Input->Reset (Input, FALSE);
    }
  }

  return Keys;
}

STATIC
VOID
WaitForRelease (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input
  )
{
  UINTN  Poll;

  for (Poll = 0; (Poll < RELEASE_POLLS) && (ReadHeldKeys (Input) != 0); Poll++) {
  }

  Input->Reset (Input, FALSE);
}

BOOLEAN
MenuKeysHeld (
  VOID
  )
{
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input;

  Input = GetInput ();
  return (Input != NULL) && (ReadHeldKeys (Input) == MENU_KEYS);
}

STATIC
EFI_GRAPHICS_OUTPUT_BLT_PIXEL
ToPixel (
  IN UINT32  Color
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Pixel;

  Pixel.Blue     = (UINT8)Color;
  Pixel.Green    = (UINT8)(Color >> 8);
  Pixel.Red      = (UINT8)(Color >> 16);
  Pixel.Reserved = 0;
  return Pixel;
}

STATIC
BOOLEAN
IsDisplayDxeGop (
  IN EFI_HANDLE  Handle
  )
{
  VENDOR_DEVICE_PATH  *Vendor;

  return !EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Vendor)) &&
         (Vendor->Header.Type == HARDWARE_DEVICE_PATH) && (Vendor->Header.SubType == HW_VENDOR_DP) &&
         (DevicePathNodeLength (&Vendor->Header) >= sizeof (VENDOR_DEVICE_PATH)) &&
         CompareGuid (&Vendor->Guid, &gEfiGraphicsOutputProtocolGuid);
}

STATIC
VOID
AddSurface (
  IN OUT SCREEN                            *Screen,
  IN     EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop,
  IN     EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT  Blt,
  IN     UINTN                             Width,
  IN     UINTN                             Height
  )
{
  SURFACE  *Surface;

  Surface         = &Screen->Surfaces[Screen->SurfaceCount++];
  Surface->Gop    = Gop;
  Surface->Blt    = Blt;
  Surface->Width  = Width;
  Surface->Height = Height;
}

STATIC
EFI_STATUS
FindSurfaces (
  OUT SCREEN  *Screen
  )
{
  EFI_HANDLE                            *Handles;
  UINTN                                 Count;
  UINTN                                 Index;
  EFI_GRAPHICS_OUTPUT_PROTOCOL          *Gop;
  QCOM_GRAPHICS_OUTPUT_PROTOCOL         *Qcom;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION  *Info;
  UINTN                                 Size;
  UINT8                                 Flags[4];
  EFI_STATUS                            Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; (Index < Count) && (Screen->SurfaceCount == 0); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) ||
        (Gop->Mode == NULL) || (Gop->Mode->Info == NULL))
    {
      continue;
    }

    AddSurface (Screen, Gop, Gop->Blt, Gop->Mode->Info->HorizontalResolution, Gop->Mode->Info->VerticalResolution);
    if (IsDisplayDxeGop (Handles[Index])) {
      Qcom = (QCOM_GRAPHICS_OUTPUT_PROTOCOL *)Gop;
      Info = NULL;
      ZeroMem (Flags, sizeof (Flags));
      if (!EFI_ERROR (Qcom->QuerySecondaryMode (Gop, 0, &Size, &Info, Flags)) && (Info != NULL)) {
        AddSurface (Screen, Gop, Qcom->SecondaryBlt, Info->HorizontalResolution, Info->VerticalResolution);
        gBS->FreePool (Info);
      }
    }
  }

  gBS->FreePool (Handles);
  return (Screen->SurfaceCount > 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
VOID
PlaceRegion (
  IN OUT SCREEN  *Screen
  )
{
  SURFACE  *Surface;
  UINTN    Index;
  UINTN    CenterX;
  UINTN    CenterY;

  Screen->Width  = REGION_SIDE;
  Screen->Height = REGION_SIDE;
  for (Index = 0; Index < Screen->SurfaceCount; Index++) {
    Screen->Width  = MIN (Screen->Width, Screen->Surfaces[Index].Width);
    Screen->Height = MIN (Screen->Height, Screen->Surfaces[Index].Height);
  }

  Screen->Columns = Screen->Width / CELL_WIDTH;
  Screen->Rows    = Screen->Height / CELL_HEIGHT;
  Screen->Height  = Screen->Rows * CELL_HEIGHT;
  for (Index = 0; Index < Screen->SurfaceCount; Index++) {
    Surface = &Screen->Surfaces[Index];
    CenterX = Surface->Width / 2;
    if (Screen->SurfaceCount > 1) {
      CenterX = (Index == 0) ? CenterX + NOSE_OFFSET : CenterX - MIN (NOSE_OFFSET, CenterX);
    }

    CenterY    = Surface->Height / 2 + CENTER_DY;
    Surface->X = MIN ((CenterX > Screen->Width / 2) ? CenterX - Screen->Width / 2 : 0, Surface->Width - Screen->Width);
    Surface->Y = MIN ((CenterY > Screen->Height / 2) ? CenterY - Screen->Height / 2 : 0, Surface->Height - Screen->Height);
  }
}

STATIC
VOID
ClearSurfaces (
  IN SCREEN  *Screen
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Black;
  SURFACE                        *Surface;
  UINTN                          Index;

  Black = ToPixel (0);
  for (Index = 0; Index < Screen->SurfaceCount; Index++) {
    Surface = &Screen->Surfaces[Index];
    Surface->Blt (Surface->Gop, &Black, EfiBltVideoFill, 0, 0, 0, 0, Surface->Width, Surface->Height, 0);
  }
}

STATIC
VOID
DrawRow (
  IN SCREEN       *Screen,
  IN UINTN        Row,
  IN CONST CHAR8  *Text,
  IN UINT32       Foreground,
  IN UINT32       Background
  )
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Fore;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Back;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Line;
  CONST UINT8                    *Glyph;
  UINTN                          Column;
  UINTN                          X;
  UINTN                          Y;

  Fore = ToPixel (Foreground);
  Back = ToPixel (Background);
  for (Y = 0; Y < CELL_HEIGHT; Y++) {
    Line = Screen->Buffer + (Row * CELL_HEIGHT + Y) * Screen->Width;
    for (X = 0; X < Screen->Width; X++) {
      Line[X] = Back;
    }

    for (Column = 0; (Column + 2 < Screen->Columns) && (Text[Column] != '\0'); Column++) {
      Glyph = gFont[((Text[Column] >= ' ') && (Text[Column] <= '~')) ? Text[Column] - ' ' : '?' - ' '];
      for (X = 0; X < CELL_WIDTH; X++) {
        if ((Glyph[Y / SCALE] & (0x80 >> (X / SCALE))) != 0) {
          Line[(Column + 1) * CELL_WIDTH + X] = Fore;
        }
      }
    }
  }
}

STATIC
VOID
DrawMenu (
  IN SCREEN       *Screen,
  IN CONST CHAR8  **Items,
  IN UINTN        Count,
  IN UINTN        Selected,
  IN UINTN        First
  )
{
  SURFACE  *Surface;
  UINTN    Visible;
  UINTN    Row;
  UINTN    Index;

  Visible = Screen->Rows - HEADER_ROWS - FOOTER_ROWS;
  for (Row = 0; Row < Screen->Rows; Row++) {
    Index = First + Row - HEADER_ROWS;
    if (Row == 0) {
      DrawRow (Screen, Row, MENU_TITLE, TITLE_COLOR, 0);
    } else if (Row == Screen->Rows - 1) {
      DrawRow (Screen, Row, MENU_HINT, HINT_COLOR, 0);
    } else if ((Row < HEADER_ROWS) || (Row >= HEADER_ROWS + Visible) || (Index >= Count)) {
      DrawRow (Screen, Row, "", 0, 0);
    } else if (Index == Selected) {
      DrawRow (Screen, Row, Items[Index], 0, SELECTED_COLOR);
    } else {
      DrawRow (Screen, Row, Items[Index], TEXT_COLOR, 0);
    }
  }

  for (Index = 0; Index < Screen->SurfaceCount; Index++) {
    Surface = &Screen->Surfaces[Index];
    Surface->Blt (
               Surface->Gop,
               Screen->Buffer,
               EfiBltBufferToVideo,
               0,
               0,
               Surface->X,
               Surface->Y,
               Screen->Width,
               Screen->Height,
               0
               );
  }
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
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *Input;
  SCREEN                             Screen;
  EFI_KEY_DATA                       Key;
  UINTN                              Visible;
  UINTN                              First;
  UINTN                              Idle;
  BOOLEAN                            Blank;
  EFI_STATUS                         Status;

  Input = GetInput ();
  if ((Input == NULL) || (Count == 0)) {
    return EFI_UNSUPPORTED;
  }

  ZeroMem (&Screen, sizeof (Screen));
  Status = FindSurfaces (&Screen);
  if (!EFI_ERROR (Status)) {
    PlaceRegion (&Screen);
    Status = (Screen.Rows > HEADER_ROWS + FOOTER_ROWS) ? EFI_SUCCESS : EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePool (EfiLoaderData, Screen.Width * Screen.Height * sizeof (*Screen.Buffer), (VOID **)&Screen.Buffer);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Visible  = Screen.Rows - HEADER_ROWS - FOOTER_ROWS;
  Selected = MIN (Selected, Count - 1);
  First    = (Selected >= Visible) ? Selected - Visible + 1 : 0;
  ClearSurfaces (&Screen);
  DrawMenu (&Screen, Items, Count, Selected, First);
  WaitForRelease (Input);

  Idle   = 0;
  Blank  = FALSE;
  Status = EFI_TIMEOUT;
  while (!TimesOut || (Idle < TIMEOUT_POLLS)) {
    ZeroMem (&Key, sizeof (Key));
    if (EFI_ERROR (Input->ReadKeyStrokeEx (Input, &Key))) {
      gBS->Stall (POLL_US);
      if (++Idle == BLANK_POLLS) {
        ClearSurfaces (&Screen);
        Blank = TRUE;
      }

      continue;
    }

    TimesOut = FALSE;
    Idle     = 0;
    if (Blank) {
      Blank = FALSE;
    } else if ((Key.Key.ScanCode & KEY_POWER) != 0) {
      *Choice = Selected;
      Status  = EFI_SUCCESS;
      break;
    } else if (Key.Key.ScanCode == KEY_VOLUP) {
      Selected = (Selected + Count - 1) % Count;
    } else if (Key.Key.ScanCode == KEY_VOLDOWN) {
      Selected = (Selected + 1) % Count;
    }

    if (Selected < First) {
      First = Selected;
    } else if (Selected >= First + Visible) {
      First = Selected - Visible + 1;
    }

    DrawMenu (&Screen, Items, Count, Selected, First);
  }

  ClearSurfaces (&Screen);
  gBS->FreePool (Screen.Buffer);
  WaitForRelease (Input);
  return Status;
}
