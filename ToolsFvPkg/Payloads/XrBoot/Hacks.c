#include "XrBoot.h"

#define PANEL_VARIABLE     L"DisplayPanelConfiguration"
#define MAX_PANEL_TEXT     256
#define SPLASH_VARIABLE    L"DisplaySplashBufferInfo"
#define SPLASH_NODE        "/reserved-memory/splash_region"
#define UH_HEAP_BASE       0xB0200000
#define UH_HEAP_SIZE       0x40000
#define UH_GUEST_BASE      0xB1000000
#define UH_GUEST_SIZE      0x1E00000
#define PARAM_PARTITION    L"param"
#define SALES_CODE_REGION  SIZE_1MB
#define SALES_CODE_OFFSET  0x1D0
#define SALES_CODE_SIZE    4
#define MAX_BOARD_OPTION   64
#define DDR_DETAILS_SIZE   0xD8
#define DDR_INFO_MIN_MAJOR 5

typedef struct {
  UINT32    Version;
  UINT32    FrameAddress;
  UINT32    FrameSize;
} SPLASH_BUFFER_INFO;

typedef
EFI_STATUS
(EFIAPI *SEC_CCIC_CHECK_ACTIVE)(
  OUT INT32  *Active
  );

typedef struct {
  VOID                     *ReadAdc;
  VOID                     *OffloadSwitch;
  SEC_CCIC_CHECK_ACTIVE    CheckActive;
} SEC_CCIC_PROTOCOL;

typedef union {
  struct {
    UINT8    ManufacturerId;
    UINT8    DeviceType;
  }         Header;
  UINT64    Raw[DDR_DETAILS_SIZE / sizeof (UINT64)];
} DDR_DETAILS;

typedef struct _DDR_INFO_PROTOCOL DDR_INFO_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *DDR_INFO_GET_DETAILS)(
  IN  DDR_INFO_PROTOCOL  *This,
  OUT DDR_DETAILS        *Details
  );

struct _DDR_INFO_PROTOCOL {
  UINT64                  Revision;
  DDR_INFO_GET_DETAILS    GetDetails;
};

typedef struct {
  CONST CHAR8    *Text;
  UINTN          Length;
  CONST CHAR8    *Param;
  UINTN          ParamLength;
  BOOLEAN        HasValue;
} KERNEL_ARGUMENT;

STATIC EFI_GUID  mQcomTokenSpaceGuid = QCOM_TOKEN_SPACE_GUID;
STATIC EFI_GUID  mSecCcicGuid        = SEC_CCIC_PROTOCOL_GUID;
STATIC EFI_GUID  mDdrInfoGuid        = DDR_INFO_PROTOCOL_GUID;

STATIC
BOOLEAN
IsKernelSpace (
  IN CHAR8  Char
  )
{
  return (Char == ' ') || ((Char >= '\t') && (Char <= '\r')) || ((UINT8)Char == 0xA0);
}

STATIC
BOOLEAN
NextArgument (
  IN OUT CONST CHAR8      **Cursor,
  OUT    KERNEL_ARGUMENT  *Argument
  )
{
  CONST CHAR8  *Text;
  CONST CHAR8  *Param;
  UINTN        Length;
  UINTN        Equals;
  BOOLEAN      Quoted;
  BOOLEAN      InQuote;

  for (Text = *Cursor; IsKernelSpace (*Text); Text++) {
  }

  Quoted  = *Text == '"';
  Param   = Text + (Quoted ? 1 : 0);
  InQuote = Quoted;
  Equals  = 0;
  for (Length = 0; (Param[Length] != '\0') && (InQuote || !IsKernelSpace (Param[Length])); Length++) {
    if ((Equals == 0) && (Param[Length] == '=')) {
      Equals = Length;
    }

    if (Param[Length] == '"') {
      InQuote = !InQuote;
    }
  }

  Argument->Text        = Text;
  Argument->Length      = (UINTN)(Param + Length - Text);
  Argument->Param       = Param;
  Argument->ParamLength = (Equals != 0) ? Equals : Length - ((Quoted && (Length > 0) && (Param[Length - 1] == '"')) ? 1 : 0);
  Argument->HasValue    = Equals != 0;
  *Cursor               = Param + Length;
  return Argument->Length > 0;
}

STATIC
BOOLEAN
IsSeparator (
  IN CONST KERNEL_ARGUMENT  *Argument
  )
{
  return !Argument->HasValue && (Argument->ParamLength == 2) && (Argument->Param[0] == '-') && (Argument->Param[1] == '-');
}

STATIC
BOOLEAN
SameParam (
  IN CONST KERNEL_ARGUMENT  *First,
  IN CONST KERNEL_ARGUMENT  *Second
  )
{
  UINTN  Index;

  if (First->ParamLength != Second->ParamLength) {
    return FALSE;
  }

  for (Index = 0; Index < First->ParamLength; Index++) {
    if (((First->Param[Index] == '-') ? '_' : First->Param[Index]) != ((Second->Param[Index] == '-') ? '_' : Second->Param[Index])) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
AddOption (
  IN OUT CHAR8        *CommandLine,
  IN     UINTN        Size,
  IN     CONST CHAR8  *Option,
  IN OUT UINTN        *Added,
  IN OUT UINTN        *Kept
  )
{
  KERNEL_ARGUMENT  New;
  KERNEL_ARGUMENT  Argument;
  CONST CHAR8      *Cursor;
  UINTN            Used;
  UINTN            End;

  Cursor = Option;
  NextArgument (&Cursor, &New);
  Used   = AsciiStrLen (CommandLine);
  End    = Used;
  Cursor = CommandLine;
  while (NextArgument (&Cursor, &Argument)) {
    if (IsSeparator (&Argument)) {
      End = (UINTN)(Argument.Text - CommandLine);
      break;
    }

    if (SameParam (&Argument, &New)) {
      (*Kept)++;
      return TRUE;
    }
  }

  if (Used + ((Used > 0) ? 1 : 0) + New.Length >= Size) {
    return FALSE;
  }

  if (End < Used) {
    CopyMem (CommandLine + End + New.Length + 1, CommandLine + End, Used - End + 1);
    CopyMem (CommandLine + End, New.Text, New.Length);
    CommandLine[End + New.Length] = ' ';
  } else {
    if (Used > 0) {
      CommandLine[Used++] = ' ';
    }

    CopyMem (CommandLine + Used, New.Text, New.Length);
    CommandLine[Used + New.Length] = '\0';
  }

  (*Added)++;
  return TRUE;
}

BOOLEAN
QuotesClosed (
  IN CONST CHAR8  *Text
  )
{
  UINTN  Quotes;

  for (Quotes = 0; *Text != '\0'; Text++) {
    Quotes += (*Text == '"') ? 1 : 0;
  }

  return Quotes % 2 == 0;
}

EFI_STATUS
AddPanelOptions (
  IN OUT CHAR8  *CommandLine,
  IN     UINTN  Size
  )
{
  CHAR8            Text[MAX_PANEL_TEXT + 1];
  UINTN            TextSize;
  CONST CHAR8      *Cursor;
  KERNEL_ARGUMENT  Argument;
  UINTN            Added;
  UINTN            Kept;
  EFI_STATUS       Status;

  TextSize = MAX_PANEL_TEXT;
  Status   = gRT->GetVariable (PANEL_VARIABLE, &mQcomTokenSpaceGuid, NULL, &TextSize, Text);
  if (EFI_ERROR (Status)) {
    Log ("xrboot: %s: %r\n", PANEL_VARIABLE, Status);
    return EFI_SUCCESS;
  }

  Text[TextSize] = '\0';
  for (Cursor = Text; *Cursor != '\0'; Cursor++) {
    if ((*Cursor < ' ') || (*Cursor > '~')) {
      Log ("xrboot: %s: not printable, ignored\n", PANEL_VARIABLE);
      return EFI_SUCCESS;
    }
  }

  if (!QuotesClosed (Text)) {
    Log ("xrboot: %s: unterminated quote, ignored\n", PANEL_VARIABLE);
    return EFI_SUCCESS;
  }

  Added  = 0;
  Kept   = 0;
  Cursor = Text;
  while (NextArgument (&Cursor, &Argument)) {
    if (!AddOption (CommandLine, Size, Argument.Text, &Added, &Kept)) {
      Log ("xrboot: %s: no room for its options\n", PANEL_VARIABLE);
      return EFI_BUFFER_TOO_SMALL;
    }
  }

  Log ("xrboot: %s: %lu options added, %lu already in the entry\n", PANEL_VARIABLE, Added, Kept);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
GetPdicInfo (
  OUT INT32  *Active
  )
{
  SEC_CCIC_PROTOCOL  *Ccic;
  EFI_STATUS         Status;

  Status = gBS->LocateProtocol (&mSecCcicGuid, NULL, (VOID **)&Ccic);
  return EFI_ERROR (Status) ? Status : Ccic->CheckActive (Active);
}

STATIC
EFI_STATUS
ReadSalesCode (
  OUT CHAR8  Code[SALES_CODE_SIZE + 1]
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  UINT8                  *Block;
  UINT32                 BlockSize;
  UINTN                  Index;
  EFI_STATUS             Status;

  Status = OpenPartition (PARAM_PARTITION, &BlockIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize <= SALES_CODE_OFFSET + SALES_CODE_SIZE) || (SALES_CODE_REGION % BlockSize != 0) ||
      (BlockIo->Media->LastBlock + 1 < SALES_CODE_REGION / BlockSize))
  {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->AllocatePool (EfiLoaderData, BlockSize, (VOID **)&Block);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = BlockIo->ReadBlocks (
                      BlockIo,
                      BlockIo->Media->MediaId,
                      BlockIo->Media->LastBlock + 1 - SALES_CODE_REGION / BlockSize,
                      BlockSize,
                      Block
                      );
  ZeroMem (Code, SALES_CODE_SIZE + 1);
  if (!EFI_ERROR (Status)) {
    CopyMem (Code, Block + SALES_CODE_OFFSET, SALES_CODE_SIZE);
  }

  ZeroMem (Block, BlockSize);
  gBS->FreePool (Block);
  for (Index = 0; !EFI_ERROR (Status) && (Code[Index] != '\0'); Index++) {
    if (((Code[Index] < 'A') || (Code[Index] > 'Z')) && ((Code[Index] < '0') || (Code[Index] > '9'))) {
      Status = EFI_COMPROMISED_DATA;
    }
  }

  if (!EFI_ERROR (Status) && (Code[0] == '\0')) {
    Status = EFI_NOT_FOUND;
  }

  return Status;
}

EFI_STATUS
AddBoardOptions (
  IN OUT CHAR8  *CommandLine,
  IN     UINTN  Size
  )
{
  BOARD_INFO  Board;
  INT32       Active;
  CHAR8       SalesCode[SALES_CODE_SIZE + 1];
  CHAR8       Option[MAX_BOARD_OPTION];
  UINTN       Added;
  UINTN       Kept;
  BOOLEAN     Room;
  EFI_STATUS  BoardStatus;
  EFI_STATUS  CcicStatus;
  EFI_STATUS  SalesStatus;

  Added       = 0;
  Kept        = 0;
  Room        = TRUE;
  BoardStatus = GetBoardInfo (&Board);
  if (!EFI_ERROR (BoardStatus)) {
    AsciiSPrint (Option, sizeof (Option), "sec_qc_hw_param.revision=%u", Board.Revision);
    Room = AddOption (CommandLine, Size, Option, &Added, &Kept);
  }

  CcicStatus = GetPdicInfo (&Active);
  if (Room && !EFI_ERROR (CcicStatus)) {
    AsciiSPrint (Option, sizeof (Option), "common_muic.muic_param_pdic_info=%d", Active);
    Room = AddOption (CommandLine, Size, Option, &Added, &Kept);
  }

  SalesStatus = ReadSalesCode (SalesCode);
  if (Room && !EFI_ERROR (SalesStatus)) {
    AsciiSPrint (Option, sizeof (Option), "sec-battery.sales_code=%a", SalesCode);
    Room = AddOption (CommandLine, Size, Option, &Added, &Kept);
  }

  Log (
    "xrboot: board options: %lu added, %lu already in the entry%a (board %r, CCIC %r, sales code %r)\n",
    Added,
    Kept,
    Room ? "" : ", no room for the rest",
    BoardStatus,
    CcicStatus,
    SalesStatus
    );
  return Room ? EFI_SUCCESS : EFI_BUFFER_TOO_SMALL;
}

EFI_STATUS
AddKeyMintOptions (
  IN OUT CHAR8          *CommandLine,
  IN     UINTN          Size,
  IN     CONST KM_ROOT  *Root OPTIONAL
  )
{
  CHAR8  Option[MAX_BOARD_OPTION];
  UINTN  Added;
  UINTN  Kept;

  if ((Root == NULL) || (Root->OsVersion == 0) || (Root->OsPatchLevel == 0) || (Root->VendorPatchLevel == 0)) {
    Log ("xrboot: KeyMint levels: not in vbmeta\n");
    return EFI_SUCCESS;
  }

  Added = 0;
  Kept  = 0;
  AsciiSPrint (Option, sizeof (Option), "rd.galaxyxr.keymint=%u,%u,%u", Root->OsVersion, Root->OsPatchLevel, Root->VendorPatchLevel);
  if (!AddOption (CommandLine, Size, Option, &Added, &Kept)) {
    Log ("xrboot: KeyMint levels: no room\n");
    return EFI_BUFFER_TOO_SMALL;
  }

  Log ("xrboot: KeyMint levels: %a\n", (Added != 0) ? "added" : "already in the entry");
  return EFI_SUCCESS;
}

STATIC
INT32
AddReservedRegion (
  IN OUT VOID         *Fdt,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Base,
  IN     UINT64       Size
  )
{
  UINT64  Reg[2];
  INT32   Node;

  Node = FdtPathOffset (Fdt, "/reserved-memory");
  if (Node >= 0) {
    Node = FdtAddSubnode (Fdt, Node, Name);
  }

  if (Node == -FDT_ERR_EXISTS) {
    return 0;
  }

  if (Node < 0) {
    return Node;
  }

  Reg[0] = CpuToFdt64 (Base);
  Reg[1] = CpuToFdt64 (Size);
  return FdtSetProp (Fdt, Node, "reg", Reg, sizeof (Reg));
}

INT32
AddUhRegions (
  IN OUT VOID  *Fdt
  )
{
  INT32  Error;

  Error = AddReservedRegion (Fdt, "uh_heap_region", UH_HEAP_BASE, UH_HEAP_SIZE);
  return (Error != 0) ? Error : AddReservedRegion (Fdt, "uh_guest_region", UH_GUEST_BASE, UH_GUEST_SIZE);
}

VOID
UpdateSplashRegion (
  IN OUT VOID  *Fdt
  )
{
  SPLASH_BUFFER_INFO  Info;
  UINTN               Size;
  CONST UINT32        *Reg;
  UINT32              NewReg[4];
  INT32               Node;
  INT32               Length;
  INT32               Error;
  EFI_STATUS          Status;

  Size   = sizeof (Info);
  Status = gRT->GetVariable (SPLASH_VARIABLE, &mQcomTokenSpaceGuid, NULL, &Size, &Info);
  if (!EFI_ERROR (Status) && (Size != sizeof (Info))) {
    Status = EFI_BAD_BUFFER_SIZE;
  }

  Node = FdtPathOffset (Fdt, SPLASH_NODE);
  Reg  = (Node >= 0) ? FdtGetProp (Fdt, Node, "reg", &Length) : NULL;
  if (EFI_ERROR (Status) || (Reg == NULL) || (Length != sizeof (NewReg))) {
    Log ("xrboot: %s: %r, %a: %a\n", SPLASH_VARIABLE, Status, SPLASH_NODE, (Reg == NULL) ? "not found" : "found");
    return;
  }

  NewReg[0] = Reg[0];
  NewReg[1] = CpuToFdt32 (Info.FrameAddress);
  NewReg[2] = Reg[2];
  NewReg[3] = CpuToFdt32 (Info.FrameSize);
  Error     = FdtSetProp (Fdt, Node, "reg", NewReg, sizeof (NewReg));
  Log (
    "xrboot: splash region 0x%x, 0x%x bytes: %a\n",
    Info.FrameAddress,
    Info.FrameSize,
    (Error == 0) ? "set" : FdtStrerror (Error)
    );
}

VOID
AddDdrDeviceType (
  IN OUT VOID  *Fdt
  )
{
  DDR_INFO_PROTOCOL  *DdrInfo;
  DDR_DETAILS        Details;
  UINT32             DeviceType;
  INT32              Node;
  INT32              Error;
  EFI_STATUS         Status;

  Status = gBS->LocateProtocol (&mDdrInfoGuid, NULL, (VOID **)&DdrInfo);
  if (!EFI_ERROR (Status) && ((DdrInfo->Revision >> 16) < DDR_INFO_MIN_MAJOR)) {
    Status = EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    ZeroMem (&Details, sizeof (Details));
    Status = DdrInfo->GetDetails (DdrInfo, &Details);
  }

  if (EFI_ERROR (Status)) {
    Log ("xrboot: DDR details: %r, no ddr_device_type\n", Status);
    return;
  }

  DeviceType = CpuToFdt32 (Details.Header.DeviceType);
  Node       = FdtPathOffset (Fdt, "/memory");
  Error      = (Node >= 0) ? FdtSetProp (Fdt, Node, "ddr_device_type", &DeviceType, sizeof (DeviceType)) : Node;
  Log ("xrboot: DDR type %u: %a\n", Details.Header.DeviceType, (Error == 0) ? "set" : FdtStrerror (Error));
}
