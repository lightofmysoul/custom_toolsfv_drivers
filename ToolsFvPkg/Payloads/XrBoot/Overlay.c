#include "Overlay.h"

#define TAG_BEGIN_NODE  1
#define TAG_END_NODE    2
#define TAG_PROP        3
#define TAG_NOP         4
#define TAG_END         9
#define MAX_TREE_DEPTH  64
#define STRING_BUCKETS  4096
#define FDT_VERSION     17
#define FDT_LAST_COMP   16
#define MAX_PROP_NAME   64
#define CONTENT_PATH    "/__overlay__"
#define TARGET_FIXUP    ":target:0"

typedef struct DT_BUFFER  DT_BUFFER;

struct DT_BUFFER {
  DT_BUFFER    *Next;
};

typedef struct {
  DT_NODE      *Nodes;
  DT_PROP      *Props;
  DT_BUFFER    *Buffers;
  UINTN        NodeCount;
  UINTN        PropCount;
  UINTN        NodeLimit;
  UINTN        PropLimit;
} DT_ARENA;

typedef struct {
  CONST CHAR8    **Names;
  UINT32         *Offsets;
  UINT32         *Chain;
  UINT32         Buckets[STRING_BUCKETS];
  UINT32         Count;
  UINT32         Size;
} STRING_TABLE;

typedef struct {
  UINT32     Phandle;
  DT_NODE    *Node;
} PHANDLE_SLOT;

typedef struct {
  PHANDLE_SLOT    *Slots;
  UINTN           Mask;
} PHANDLE_TABLE;

STATIC
UINT32
ReadCell (
  IN CONST UINT8  *Data
  )
{
  return SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)Data));
}

STATIC
VOID
WriteCell (
  OUT UINT8   *Data,
  IN  UINT32  Value
  )
{
  WriteUnaligned32 ((UINT32 *)Data, SwapBytes32 (Value));
}

STATIC
VOID
AddProp (
  IN OUT DT_NODE  *Node,
  IN     DT_PROP  *Prop
  )
{
  Prop->Next      = NULL;
  *Node->LastProp = Prop;
  Node->LastProp  = &Prop->Next;
}

STATIC
VOID
AddChild (
  IN OUT DT_NODE  *Node,
  IN     DT_NODE  *Child
  )
{
  Child->Next      = NULL;
  Child->Parent    = Node;
  *Node->LastChild = Child;
  Node->LastChild  = &Child->Next;
}

STATIC
EFI_STATUS
ParseTree (
  IN     UINT8     *Blob,
  IN OUT DT_ARENA  *Arena,
  OUT    DT_NODE   **Root
  )
{
  UINT8        *Struct;
  CONST CHAR8  *Strings;
  UINT32       StructSize;
  UINT32       StringsSize;
  UINT32       Offset;
  UINT32       Length;
  UINT32       NameOffset;
  UINTN        NameLength;
  DT_NODE      *Stack[MAX_TREE_DEPTH];
  UINTN        Depth;
  UINTN        Roots;
  BOOLEAN      Counting;
  DT_NODE      *Node;
  DT_PROP      *Prop;

  if ((FdtCheckHeader (Blob) != 0) || (FdtVersion (Blob) < FDT_VERSION)) {
    return EFI_COMPROMISED_DATA;
  }

  Struct      = Blob + FdtOffsetDtStruct (Blob);
  StructSize  = FdtSizeDtStruct (Blob);
  Strings     = (CONST CHAR8 *)Blob + FdtOffsetDtStrings (Blob);
  StringsSize = FdtSizeDtStrings (Blob);
  Counting    = Arena->Nodes == NULL;
  *Root       = NULL;
  Depth       = 0;
  Roots       = 0;
  Offset      = 0;
  while (StructSize - Offset >= sizeof (UINT32)) {
    Offset += sizeof (UINT32);
    switch (ReadCell (Struct + Offset - sizeof (UINT32))) {
      case TAG_BEGIN_NODE:
        NameLength = AsciiStrnLenS ((CONST CHAR8 *)Struct + Offset, StructSize - Offset);
        if ((ALIGN_VALUE (NameLength + 1, sizeof (UINT32)) > StructSize - Offset) || (Depth == MAX_TREE_DEPTH) ||
            ((Depth == 0) && (Roots > 0)))
        {
          return EFI_COMPROMISED_DATA;
        }

        Node = NULL;
        if (!Counting) {
          if (Arena->NodeCount == Arena->NodeLimit) {
            return EFI_COMPROMISED_DATA;
          }

          Node = &Arena->Nodes[Arena->NodeCount];
          ZeroMem (Node, sizeof (*Node));
          Node->Name      = (CONST CHAR8 *)Struct + Offset;
          Node->LastProp  = &Node->Props;
          Node->LastChild = &Node->Children;
          if (Depth > 0) {
            AddChild (Stack[Depth - 1], Node);
          } else {
            *Root = Node;
          }
        }

        Arena->NodeCount++;
        Roots         += (Depth == 0) ? 1 : 0;
        Stack[Depth++] = Node;
        Offset        += (UINT32)ALIGN_VALUE (NameLength + 1, sizeof (UINT32));
        break;
      case TAG_END_NODE:
        if (Depth == 0) {
          return EFI_COMPROMISED_DATA;
        }

        Depth--;
        break;
      case TAG_PROP:
        if ((Depth == 0) || (StructSize - Offset < 2 * sizeof (UINT32))) {
          return EFI_COMPROMISED_DATA;
        }

        Length     = ReadCell (Struct + Offset);
        NameOffset = ReadCell (Struct + Offset + sizeof (UINT32));
        Offset    += 2 * sizeof (UINT32);
        if ((Length > StructSize - Offset) || (ALIGN_VALUE (Length, sizeof (UINT32)) > StructSize - Offset) ||
            (NameOffset >= StringsSize) ||
            (AsciiStrnLenS (Strings + NameOffset, StringsSize - NameOffset) == StringsSize - NameOffset))
        {
          return EFI_COMPROMISED_DATA;
        }

        if (!Counting) {
          if (Arena->PropCount == Arena->PropLimit) {
            return EFI_COMPROMISED_DATA;
          }

          Prop         = &Arena->Props[Arena->PropCount];
          Prop->Name   = Strings + NameOffset;
          Prop->Data   = Struct + Offset;
          Prop->Length = Length;
          AddProp (Stack[Depth - 1], Prop);
        }

        Arena->PropCount++;
        Offset += (UINT32)ALIGN_VALUE (Length, sizeof (UINT32));
        break;
      case TAG_NOP:
        break;
      case TAG_END:
        return ((Depth == 0) && (Roots == 1)) ? EFI_SUCCESS : EFI_COMPROMISED_DATA;
      default:
        return EFI_COMPROMISED_DATA;
    }
  }

  return EFI_COMPROMISED_DATA;
}

DT_PROP *
FindProp (
  IN DT_NODE      *Node,
  IN CONST CHAR8  *Name
  )
{
  DT_PROP  *Prop;

  for (Prop = (Node != NULL) ? Node->Props : NULL; Prop != NULL; Prop = Prop->Next) {
    if (AsciiStrCmp (Prop->Name, Name) == 0) {
      return Prop;
    }
  }

  return NULL;
}

STATIC
DT_NODE *
FindChild (
  IN DT_NODE      *Node,
  IN CONST CHAR8  *Name,
  IN UINTN        Length
  )
{
  DT_NODE  *Child;

  for (Child = (Node != NULL) ? Node->Children : NULL; Child != NULL; Child = Child->Next) {
    if ((AsciiStrnCmp (Child->Name, Name, Length) == 0) && (Child->Name[Length] == '\0')) {
      return Child;
    }
  }

  return NULL;
}

STATIC
DT_NODE *
FindRelative (
  IN DT_NODE      *Node,
  IN CONST CHAR8  *Path,
  IN UINTN        Length
  )
{
  UINTN  Start;
  UINTN  End;

  for (Start = 0; (Start < Length) && (Node != NULL); Start = End + 1) {
    for (End = Start; (End < Length) && (Path[End] != '/'); End++) {
    }

    if (End > Start) {
      Node = FindChild (Node, Path + Start, End - Start);
    }
  }

  return Node;
}

DT_NODE *
FindPath (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Path,
  IN UINTN        Length
  )
{
  DT_NODE  *Aliases;
  DT_PROP  *Alias;
  UINTN    NameLength;

  if ((Length > 0) && (Path[0] == '/')) {
    return FindRelative (Root, Path, Length);
  }

  for (NameLength = 0; (NameLength < Length) && (Path[NameLength] != '/'); NameLength++) {
  }

  Aliases = FindChild (Root, "aliases", 7);
  for (Alias = (Aliases != NULL) ? Aliases->Props : NULL; Alias != NULL; Alias = Alias->Next) {
    if ((AsciiStrnCmp (Alias->Name, Path, NameLength) == 0) && (Alias->Name[NameLength] == '\0')) {
      // libufdt walks the value with its NUL, so "/a/" finds nothing
      Root = FindRelative (Root, (CONST CHAR8 *)Alias->Data, Alias->Length);
      return FindRelative (Root, Path + NameLength, Length - NameLength);
    }
  }

  return NULL;
}

STATIC
UINTN
StringLength (
  IN DT_PROP  *Prop
  )
{
  return (Prop != NULL) ? AsciiStrnLenS ((CONST CHAR8 *)Prop->Data, Prop->Length) : 0;
}

STATIC
UINT32
GetPhandle (
  IN DT_NODE  *Node
  )
{
  DT_PROP  *Prop;

  Prop = FindProp (Node, "phandle");
  Prop = (Prop != NULL) ? Prop : FindProp (Node, "linux,phandle");
  return ((Prop != NULL) && (Prop->Length == sizeof (UINT32))) ? ReadCell (Prop->Data) : 0;
}

STATIC
UINT32
MaxPhandle (
  IN DT_NODE  *Node
  )
{
  DT_NODE  *Child;
  UINT32   Max;

  Max = GetPhandle (Node);
  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    Max = MAX (Max, MaxPhandle (Child));
  }

  return Max;
}

STATIC
PHANDLE_SLOT *
FindPhandle (
  IN PHANDLE_TABLE  *Table,
  IN UINT32         Phandle
  )
{
  UINT32  Hash;
  UINTN   Index;

  Hash  = (Phandle ^ (Phandle >> 16)) * 0x85EBCA6Bu;
  Hash  = (Hash ^ (Hash >> 13)) * 0xC2B2AE35u;
  Index = (Hash ^ (Hash >> 16)) & Table->Mask;
  while ((Table->Slots[Index].Phandle != 0) && (Table->Slots[Index].Phandle != Phandle)) {
    Index = (Index + 1) & Table->Mask;
  }

  return &Table->Slots[Index];
}

STATIC
VOID
MapPhandles (
  IN     DT_NODE        *Node,
  IN OUT PHANDLE_TABLE  *Table
  )
{
  DT_NODE       *Child;
  PHANDLE_SLOT  *Slot;
  UINT32        Phandle;

  Phandle = GetPhandle (Node);
  if (Phandle != 0) {
    Slot          = FindPhandle (Table, Phandle);
    Slot->Phandle = Phandle;
    Slot->Node    = Node;
  }

  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    MapPhandles (Child, Table);
  }
}

STATIC
VOID
AddToPhandles (
  IN DT_NODE  *Node,
  IN UINT32   Delta
  )
{
  DT_PROP  *Prop;
  DT_NODE  *Child;

  for (Prop = Node->Props; Prop != NULL; Prop = Prop->Next) {
    if ((Prop->Length == sizeof (UINT32)) && ((AsciiStrCmp (Prop->Name, "phandle") == 0) || (AsciiStrCmp (Prop->Name, "linux,phandle") == 0))) {
      WriteCell (Prop->Data, ReadCell (Prop->Data) + Delta);
    }
  }

  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    AddToPhandles (Child, Delta);
  }
}

STATIC
EFI_STATUS
FixLocalReferences (
  IN DT_NODE  *Node,
  IN DT_NODE  *Fixups,
  IN UINT32   Delta
  )
{
  DT_PROP     *Prop;
  DT_PROP     *Target;
  DT_NODE     *Child;
  UINT32      Index;
  UINT32      Offset;
  EFI_STATUS  Status;

  for (Prop = Fixups->Props; Prop != NULL; Prop = Prop->Next) {
    Target = FindProp (Node, Prop->Name);
    if ((Target == NULL) || (Prop->Length % sizeof (UINT32) != 0)) {
      return EFI_COMPROMISED_DATA;
    }

    for (Index = 0; Index < Prop->Length; Index += sizeof (UINT32)) {
      Offset = ReadCell (Prop->Data + Index);
      if ((Offset > Target->Length) || (Target->Length - Offset < sizeof (UINT32))) {
        return EFI_COMPROMISED_DATA;
      }

      WriteCell (Target->Data + Offset, ReadCell (Target->Data + Offset) + Delta);
    }
  }

  for (Child = Fixups->Children; Child != NULL; Child = Child->Next) {
    Status = FixLocalReferences (FindChild (Node, Child->Name, AsciiStrLen (Child->Name)), Child, Delta);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return (Node != NULL) ? EFI_SUCCESS : EFI_COMPROMISED_DATA;
}

STATIC
EFI_STATUS
FixReference (
  IN DT_NODE      *Overlay,
  IN CONST CHAR8  *Location,
  IN UINTN        Length,
  IN UINT32       Phandle
  )
{
  UINTN        PathEnd;
  UINTN        NameEnd;
  UINTN        Index;
  UINT32       Offset;
  CHAR8        Name[MAX_PROP_NAME];
  DT_PROP      *Prop;

  for (PathEnd = 0; (PathEnd < Length) && (Location[PathEnd] != ':'); PathEnd++) {
  }

  for (NameEnd = PathEnd + 1; (NameEnd < Length) && (Location[NameEnd] != ':'); NameEnd++) {
  }

  if ((NameEnd >= Length) || (NameEnd - PathEnd - 1 >= sizeof (Name)) || (NameEnd + 1 == Length)) {
    return EFI_COMPROMISED_DATA;
  }

  for (Offset = 0, Index = NameEnd + 1; Index < Length; Index++) {
    if ((Location[Index] < '0') || (Location[Index] > '9') || (Offset > MAX_UINT32 / 10 - 1)) {
      return EFI_COMPROMISED_DATA;
    }

    Offset = Offset * 10 + (Location[Index] - '0');
  }

  CopyMem (Name, Location + PathEnd + 1, NameEnd - PathEnd - 1);
  Name[NameEnd - PathEnd - 1] = '\0';
  Prop                        = FindProp (FindPath (Overlay, Location, PathEnd), Name);
  if ((Prop == NULL) || (Offset > Prop->Length) || (Prop->Length - Offset < sizeof (UINT32))) {
    return EFI_COMPROMISED_DATA;
  }

  WriteCell (Prop->Data + Offset, Phandle);
  return EFI_SUCCESS;
}

STATIC
VOID
RemoveChild (
  IN OUT DT_NODE  *Node,
  IN     DT_NODE  *Child
  )
{
  DT_NODE  **Link;

  for (Link = &Node->Children; *Link != Child; Link = &(*Link)->Next) {
  }

  *Link = Child->Next;
  if (Node->LastChild == &Child->Next) {
    Node->LastChild = Link;
  }
}

STATIC
DT_NODE *
FragmentOf (
  IN DT_NODE      *Overlay,
  IN CONST CHAR8  *Location,
  IN UINTN        Length
  )
{
  UINTN  End;

  for (End = 1; (End < Length) && (Location[End] != '/') && (Location[End] != ':'); End++) {
  }

  return ((Length > 1) && (Location[0] == '/')) ? FindChild (Overlay, Location + 1, End - 1) : NULL;
}

STATIC
UINT32
SymbolPhandle (
  IN DT_NODE  *Root,
  IN DT_NODE  *Symbols,
  IN DT_PROP  *Fixup
  )
{
  DT_PROP  *Path;

  Path = FindProp (Symbols, Fixup->Name);
  return (Path != NULL) ? GetPhandle (FindPath (Root, (CONST CHAR8 *)Path->Data, StringLength (Path))) : 0;
}

STATIC
EFI_STATUS
FixReferences (
  IN DT_NODE  *Root,
  IN DT_NODE  *Overlay,
  IN BOOLEAN  Strict,
  IN UINTN    Index
  )
{
  DT_NODE      *Symbols;
  DT_NODE      *Fixups;
  DT_NODE      *Fragment;
  DT_NODE      *Node;
  DT_PROP      *Fixup;
  CONST CHAR8  *Location;
  UINT32       Phandle;
  UINT32       Start;
  UINTN        Length;
  UINTN        NameLength;
  EFI_STATUS   Status;

  Symbols = FindChild (Root, "__symbols__", 11);
  Fixups  = FindChild (Overlay, "__fixups__", 10);
  for (Fixup = (Fixups != NULL) ? Fixups->Props : NULL; Fixup != NULL; Fixup = Fixup->Next) {
    if (SymbolPhandle (Root, Symbols, Fixup) != 0) {
      continue;
    }

    if (Strict) {
      Log ("xrboot: overlay %lu: no symbol %a\n", Index, Fixup->Name);
      return EFI_NOT_FOUND;
    }

    Node = HypervisorLabelNode (Root, Fixup->Name);
    for (Start = 0; Start < Fixup->Length; Start += (UINT32)Length + 1) {
      Location = (CONST CHAR8 *)Fixup->Data + Start;
      Length   = AsciiStrnLenS (Location, Fixup->Length - Start);
      Fragment = FragmentOf (Overlay, Location, Length);
      if (Fragment == NULL) {
        continue;
      }

      NameLength = AsciiStrLen (Fragment->Name);
      if ((Node != NULL) && (Length == NameLength + sizeof (TARGET_FIXUP)) &&
          (CompareMem (Location + NameLength + 1, TARGET_FIXUP, sizeof (TARGET_FIXUP) - 1) == 0))
      {
        Log ("xrboot: overlay %lu %a: no symbol %a, node %a used\n", Index, Fragment->Name, Fixup->Name, Node->Name);
        Fragment->Target = Node;
        continue;
      }

      Log ("xrboot: overlay %lu %a: no symbol %a, skipped\n", Index, Fragment->Name, Fixup->Name);
      RemoveChild (Overlay, Fragment);
    }
  }

  for (Fixup = (Fixups != NULL) ? Fixups->Props : NULL; Fixup != NULL; Fixup = Fixup->Next) {
    Phandle = SymbolPhandle (Root, Symbols, Fixup);
    for (Start = 0; (Phandle != 0) && (Start < Fixup->Length); Start += (UINT32)Length + 1) {
      Location = (CONST CHAR8 *)Fixup->Data + Start;
      Length   = AsciiStrnLenS (Location, Fixup->Length - Start);
      if (!Strict && (FragmentOf (Overlay, Location, Length) == NULL)) {
        continue;
      }

      Status = FixReference (Overlay, Location, Length, Phandle);
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }
  }

  return EFI_SUCCESS;
}

STATIC
VOID
MergeNode (
  IN OUT DT_NODE  *Target,
  IN     DT_NODE  *Source,
  IN     BOOLEAN  Replace
  )
{
  DT_PROP  *Prop;
  DT_PROP  *NextProp;
  DT_PROP  *Existing;
  DT_NODE  *Child;
  DT_NODE  *NextChild;
  DT_NODE  *Match;

  for (Prop = Source->Props; Prop != NULL; Prop = NextProp) {
    NextProp = Prop->Next;
    Existing = FindProp (Target, Prop->Name);
    if (Existing == NULL) {
      AddProp (Target, Prop);
    } else if (Replace) {
      Existing->Data   = Prop->Data;
      Existing->Length = Prop->Length;
    }
  }

  for (Child = Source->Children; Child != NULL; Child = NextChild) {
    NextChild = Child->Next;
    Match     = FindChild (Target, Child->Name, AsciiStrLen (Child->Name));
    if (Match != NULL) {
      MergeNode (Match, Child, Replace);
    } else {
      AddChild (Target, Child);
    }
  }
}

STATIC
VOID
ReplaceLocalReferences (
  IN DT_NODE  *Node,
  IN DT_NODE  *Fixups,
  IN UINT32   From,
  IN UINT32   To
  )
{
  DT_PROP  *Prop;
  DT_PROP  *Target;
  DT_NODE  *Child;
  UINT32   Index;
  UINT8    *Cell;

  for (Prop = Fixups->Props; Prop != NULL; Prop = Prop->Next) {
    Target = FindProp (Node, Prop->Name);
    for (Index = 0; (Target != NULL) && (Index < Prop->Length); Index += sizeof (UINT32)) {
      Cell = Target->Data + ReadCell (Prop->Data + Index);
      if (ReadCell (Cell) == From) {
        WriteCell (Cell, To);
      }
    }
  }

  for (Child = Fixups->Children; Child != NULL; Child = Child->Next) {
    ReplaceLocalReferences (FindChild (Node, Child->Name, AsciiStrLen (Child->Name)), Child, From, To);
  }
}

STATIC
BOOLEAN
KeepPhandles (
  IN DT_NODE  *Target,
  IN DT_NODE  *Source,
  IN DT_NODE  *Overlay
  )
{
  DT_NODE  *LocalFixups;
  DT_NODE  *Child;
  DT_NODE  *Match;
  DT_PROP  *Prop;
  UINT32   Kept;
  UINT32   Replaced;
  BOOLEAN  Changed;

  Kept     = GetPhandle (Target);
  Replaced = GetPhandle (Source);
  Changed  = (Kept != 0) && (Replaced != 0) && (Kept != Replaced);
  if (Changed) {
    for (Prop = Source->Props; Prop != NULL; Prop = Prop->Next) {
      if ((Prop->Length == sizeof (UINT32)) && ((AsciiStrCmp (Prop->Name, "phandle") == 0) || (AsciiStrCmp (Prop->Name, "linux,phandle") == 0))) {
        WriteCell (Prop->Data, Kept);
      }
    }

    LocalFixups = FindChild (Overlay, "__local_fixups__", 16);
    if (LocalFixups != NULL) {
      ReplaceLocalReferences (Overlay, LocalFixups, Replaced, Kept);
    }
  }

  for (Child = Source->Children; Child != NULL; Child = Child->Next) {
    Match = FindChild (Target, Child->Name, AsciiStrLen (Child->Name));
    if ((Match != NULL) && KeepPhandles (Match, Child, Overlay)) {
      Changed = TRUE;
    }
  }

  return Changed;
}

STATIC
DT_NODE *
FindTarget (
  IN  DT_NODE        *Root,
  IN  PHANDLE_TABLE  *Phandles,
  IN  DT_NODE        *Fragment,
  IN  BOOLEAN        Strict,
  OUT CONST CHAR8    **Name,
  OUT BOOLEAN        *Redirected
  )
{
  DT_PROP  *Prop;
  DT_NODE  *Target;

  *Name       = "target";
  *Redirected = FALSE;
  if (Fragment->Target != NULL) {
    return Fragment->Target;
  }

  Prop = FindProp (Fragment, "target");
  if (Prop != NULL) {
    return (Prop->Length == sizeof (UINT32)) ? FindPhandle (Phandles, ReadCell (Prop->Data))->Node : NULL;
  }

  Prop = FindProp (Fragment, "target-path");
  if ((Prop == NULL) || (StringLength (Prop) == Prop->Length)) {
    return NULL;
  }

  *Name  = (CONST CHAR8 *)Prop->Data;
  Target = FindPath (Root, *Name, StringLength (Prop));
  if ((Target == NULL) && !Strict) {
    Target      = HypervisorTargetNode (Root, *Name);
    *Redirected = Target != NULL;
  }

  return Target;
}

STATIC
UINTN
PathLength (
  IN DT_NODE  *Node
  )
{
  UINTN  Length;

  for (Length = 0; Node->Parent != NULL; Node = Node->Parent) {
    Length += AsciiStrLen (Node->Name) + 1;
  }

  return Length;
}

STATIC
VOID
WritePath (
  IN  DT_NODE  *Node,
  OUT CHAR8    *End
  )
{
  UINTN  Length;

  for ( ; Node->Parent != NULL; Node = Node->Parent) {
    Length = AsciiStrLen (Node->Name);
    End   -= Length + 1;
    End[0] = '/';
    CopyMem (End + 1, Node->Name, Length);
  }
}

STATIC
EFI_STATUS
SymbolTarget (
  IN  DT_NODE        *Root,
  IN  DT_NODE        *Overlay,
  IN  PHANDLE_TABLE  *Phandles,
  IN  DT_PROP        *Symbol,
  OUT DT_NODE        **Target,
  OUT CONST CHAR8    **Rest
  )
{
  CONST CHAR8  *Path;
  CONST CHAR8  *Name;
  DT_NODE      *Fragment;
  UINTN        Length;
  UINTN        End;
  BOOLEAN      Redirected;

  *Target = NULL;
  Path    = (CONST CHAR8 *)Symbol->Data;
  Length  = StringLength (Symbol);
  if ((Length + 1 != Symbol->Length) || (Path[0] != '/')) {
    return EFI_COMPROMISED_DATA;
  }

  for (End = 1; (End < Length) && (Path[End] != '/'); End++) {
  }

  *Rest = Path + End + sizeof (CONTENT_PATH) - 1;
  if ((Length - End < sizeof (CONTENT_PATH) - 1) || (CompareMem (Path + End, CONTENT_PATH, sizeof (CONTENT_PATH) - 1) != 0) ||
      ((**Rest != '/') && (**Rest != '\0')))
  {
    return EFI_SUCCESS;
  }

  Fragment = FindChild (Overlay, Path + 1, End - 1);
  if (FindChild (Fragment, "__overlay__", 11) == NULL) {
    return EFI_COMPROMISED_DATA;
  }

  *Target = FindTarget (Root, Phandles, Fragment, TRUE, &Name, &Redirected);
  return (*Target != NULL) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ExportSymbols (
  IN     DT_NODE        *Root,
  IN     DT_NODE        *Overlay,
  IN     PHANDLE_TABLE  *Phandles,
  IN OUT DT_ARENA       *Arena
  )
{
  DT_NODE      *Symbols;
  DT_NODE      *Exported;
  DT_NODE      *Target;
  DT_PROP      *Symbol;
  DT_PROP      *Next;
  DT_PROP      *Existing;
  DT_BUFFER    *Buffer;
  CONST CHAR8  *Rest;
  CHAR8        *Path;
  UINTN        Size;
  UINTN        Length;
  EFI_STATUS   Status;

  Symbols = FindChild (Overlay, "__symbols__", 11);
  Size    = 0;
  for (Symbol = (Symbols != NULL) ? Symbols->Props : NULL; Symbol != NULL; Symbol = Symbol->Next) {
    Status = SymbolTarget (Root, Overlay, Phandles, Symbol, &Target, &Rest);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Target != NULL) {
      Size += PathLength (Target) + AsciiStrLen (Rest) + 2;
    }
  }

  if (Size == 0) {
    return EFI_SUCCESS;
  }

  Status = gBS->AllocatePool (EfiLoaderData, sizeof (*Buffer) + Size, (VOID **)&Buffer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Buffer->Next      = Arena->Buffers;
  Arena->Buffers    = Buffer;
  Path              = (CHAR8 *)(Buffer + 1);
  Symbol            = Symbols->Props;
  Symbols->Props    = NULL;
  Symbols->LastProp = &Symbols->Props;
  Exported          = FindChild (Root, "__symbols__", 11);
  Exported          = (Exported != NULL) ? Exported : Symbols;
  for ( ; Symbol != NULL; Symbol = Next) {
    Next = Symbol->Next;
    SymbolTarget (Root, Overlay, Phandles, Symbol, &Target, &Rest);
    if (Target == NULL) {
      continue;
    }

    Length = PathLength (Target);
    WritePath (Target, Path + Length);
    CopyMem (Path + Length, Rest, AsciiStrLen (Rest) + 1);
    Length += AsciiStrLen (Rest) + 1;
    if (Length == 1) {
      Path[0] = '/';
      Path[1] = '\0';
      Length  = 2;
    }

    Existing = FindProp (Exported, Symbol->Name);
    if (Existing == NULL) {
      Existing = Symbol;
      AddProp (Exported, Symbol);
    }

    Existing->Data   = (UINT8 *)Path;
    Existing->Length = (UINT32)Length;
    Path            += Length;
  }

  if (Exported == Symbols) {
    AddChild (Root, Symbols);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ApplyFragments (
  IN     DT_NODE   *Root,
  IN     DT_NODE   *Overlay,
  IN OUT DT_ARENA  *Arena,
  IN     BOOLEAN   Strict,
  IN     UINTN     Index
  )
{
  PHANDLE_TABLE  Phandles;
  DT_NODE        *Fragment;
  DT_NODE        *Target;
  DT_NODE        *Content;
  CONST CHAR8    *Name;
  BOOLEAN        Redirected;
  BOOLEAN        Changed;
  UINTN          Size;
  EFI_STATUS     Status;

  for (Size = 2; Size < 2 * Arena->NodeLimit; Size *= 2) {
  }

  Status = gBS->AllocatePool (EfiLoaderData, Size * sizeof (*Phandles.Slots), (VOID **)&Phandles.Slots);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (Phandles.Slots, Size * sizeof (*Phandles.Slots));
  Phandles.Mask = Size - 1;
  MapPhandles (Root, &Phandles);
  do {
    Changed = FALSE;
    for (Fragment = Overlay->Children; Fragment != NULL; Fragment = Fragment->Next) {
      Content = FindChild (Fragment, "__overlay__", 11);
      Target  = (Content != NULL) ? FindTarget (Root, &Phandles, Fragment, Strict, &Name, &Redirected) : NULL;
      if ((Target != NULL) && KeepPhandles (Target, Content, Overlay)) {
        Changed = TRUE;
      }
    }
  } while (Changed);

  for (Fragment = Overlay->Children; (Fragment != NULL) && !EFI_ERROR (Status); Fragment = Fragment->Next) {
    Content = FindChild (Fragment, "__overlay__", 11);
    if (Content == NULL) {
      continue;
    }

    Target = FindTarget (Root, &Phandles, Fragment, Strict, &Name, &Redirected);
    if (Target == NULL) {
      Log ("xrboot: overlay %lu %a: no %a%a\n", Index, Fragment->Name, Name, Strict ? "" : ", skipped");
      Status = Strict ? EFI_NOT_FOUND : EFI_SUCCESS;
      continue;
    }

    if (Redirected) {
      Log ("xrboot: overlay %lu %a: no %a, node %a filled\n", Index, Fragment->Name, Name, Target->Name);
    }

    MergeNode (Target, Content, !Redirected);
    MapPhandles (Target, &Phandles);
  }

  if (!EFI_ERROR (Status) && Strict) {
    Status = ExportSymbols (Root, Overlay, &Phandles, Arena);
  }

  gBS->FreePool (Phandles.Slots);
  return Status;
}

STATIC
EFI_STATUS
ApplyOverlayTree (
  IN     DT_NODE   *Root,
  IN     DT_NODE   *Overlay,
  IN OUT DT_ARENA  *Arena,
  IN     BOOLEAN   Strict,
  IN     UINTN     Index
  )
{
  DT_NODE     *LocalFixups;
  UINT32      Delta;
  EFI_STATUS  Status;

  Delta = MaxPhandle (Root);
  if ((UINT64)Delta + MaxPhandle (Overlay) >= MAX_UINT32) {
    return EFI_COMPROMISED_DATA;
  }

  if (Delta != 0) {
    AddToPhandles (Overlay, Delta);
  }

  LocalFixups = FindChild (Overlay, "__local_fixups__", 16);
  Status      = (LocalFixups != NULL) ? FixLocalReferences (Overlay, LocalFixups, Delta) : EFI_SUCCESS;
  if (!EFI_ERROR (Status)) {
    Status = FixReferences (Root, Overlay, Strict, Index);
  }

  if (!EFI_ERROR (Status)) {
    Status = ApplyFragments (Root, Overlay, Arena, Strict, Index);
  }

  return Status;
}

STATIC
UINT32
AddString (
  IN OUT STRING_TABLE  *Table,
  IN     CONST CHAR8   *Name
  )
{
  UINT32       Hash;
  UINT32       Entry;
  CONST CHAR8  *Cursor;

  for (Hash = 2166136261u, Cursor = Name; *Cursor != '\0'; Cursor++) {
    Hash = (Hash ^ (UINT8)*Cursor) * 16777619u;
  }

  for (Entry = Table->Buckets[Hash % STRING_BUCKETS]; Entry != 0; Entry = Table->Chain[Entry - 1]) {
    if (AsciiStrCmp (Table->Names[Entry - 1], Name) == 0) {
      return Table->Offsets[Entry - 1];
    }
  }

  Table->Names[Table->Count]           = Name;
  Table->Offsets[Table->Count]         = Table->Size;
  Table->Chain[Table->Count]           = Table->Buckets[Hash % STRING_BUCKETS];
  Table->Buckets[Hash % STRING_BUCKETS] = ++Table->Count;
  Table->Size                         += (UINT32)AsciiStrLen (Name) + 1;
  return Table->Offsets[Table->Count - 1];
}

STATIC
UINTN
MeasureNode (
  IN     DT_NODE       *Node,
  IN OUT STRING_TABLE  *Table
  )
{
  DT_PROP  *Prop;
  DT_NODE  *Child;
  UINTN    Size;

  Size = 2 * sizeof (UINT32) + ALIGN_VALUE (AsciiStrLen (Node->Name) + 1, sizeof (UINT32));
  for (Prop = Node->Props; Prop != NULL; Prop = Prop->Next) {
    Prop->NameOffset = AddString (Table, Prop->Name);
    Size            += 3 * sizeof (UINT32) + ALIGN_VALUE (Prop->Length, sizeof (UINT32));
  }

  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    Size += MeasureNode (Child, Table);
  }

  return Size;
}

STATIC
UINT8 *
WriteNode (
  IN DT_NODE  *Node,
  IN UINT8    *Out
  )
{
  DT_PROP  *Prop;
  DT_NODE  *Child;
  UINTN    Length;

  WriteCell (Out, TAG_BEGIN_NODE);
  Length = AsciiStrLen (Node->Name) + 1;
  ZeroMem (Out + sizeof (UINT32), ALIGN_VALUE (Length, sizeof (UINT32)));
  CopyMem (Out + sizeof (UINT32), Node->Name, Length);
  Out += sizeof (UINT32) + ALIGN_VALUE (Length, sizeof (UINT32));
  for (Prop = Node->Props; Prop != NULL; Prop = Prop->Next) {
    WriteCell (Out, TAG_PROP);
    WriteCell (Out + sizeof (UINT32), Prop->Length);
    WriteCell (Out + 2 * sizeof (UINT32), Prop->NameOffset);
    ZeroMem (Out + 3 * sizeof (UINT32), ALIGN_VALUE (Prop->Length, sizeof (UINT32)));
    CopyMem (Out + 3 * sizeof (UINT32), Prop->Data, Prop->Length);
    Out += 3 * sizeof (UINT32) + ALIGN_VALUE (Prop->Length, sizeof (UINT32));
  }

  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    Out = WriteNode (Child, Out);
  }

  WriteCell (Out, TAG_END_NODE);
  return Out + sizeof (UINT32);
}

STATIC
EFI_STATUS
WriteTree (
  IN  CONST UINT8  *Base,
  IN  DT_NODE      *Root,
  IN  UINTN        PropCount,
  OUT UINT8        **Fdt,
  OUT UINTN        *BufferSize
  )
{
  STRING_TABLE             *Table;
  CONST FDT_RESERVE_ENTRY  *Reserved;
  UINTN                    ReservedSize;
  UINTN                    StructSize;
  UINTN                    Index;
  UINT8                    *Struct;
  FDT_HEADER               *Header;
  EFI_STATUS               Status;

  Reserved = (CONST FDT_RESERVE_ENTRY *)(Base + FdtOffsetMemRsvmap (Base));
  for (Index = 0; ; Index++) {
    if (FdtOffsetMemRsvmap (Base) + (Index + 1) * sizeof (*Reserved) > FdtTotalSize (Base)) {
      return EFI_COMPROMISED_DATA;
    }

    if ((ReadUnaligned64 (&Reserved[Index].Address) | ReadUnaligned64 (&Reserved[Index].Size)) == 0) {
      break;
    }
  }

  ReservedSize = (Index + 1) * sizeof (*Reserved);

  Status = gBS->AllocatePool (EfiLoaderData, sizeof (*Table), (VOID **)&Table);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (Table, sizeof (*Table));
  Status = gBS->AllocatePool (EfiLoaderData, PropCount * (sizeof (*Table->Names) + 2 * sizeof (UINT32)), (VOID **)&Table->Names);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (Table);
    return Status;
  }

  Table->Offsets = (UINT32 *)(Table->Names + PropCount);
  Table->Chain   = Table->Offsets + PropCount;
  StructSize     = MeasureNode (Root, Table) + sizeof (UINT32);
  *BufferSize    = sizeof (FDT_HEADER) + ReservedSize + StructSize + Table->Size;
  Status         = (*BufferSize < MAX_INT32) ? gBS->AllocatePool (EfiLoaderData, *BufferSize, (VOID **)Fdt) : EFI_BAD_BUFFER_SIZE;
  if (!EFI_ERROR (Status)) {
    Header = (FDT_HEADER *)*Fdt;
    Struct = *Fdt + sizeof (*Header) + ReservedSize;
    CopyMem (*Fdt + sizeof (*Header), Reserved, ReservedSize);
    WriteCell (WriteNode (Root, Struct), TAG_END);
    for (Index = 0; Index < Table->Count; Index++) {
      CopyMem (Struct + StructSize + Table->Offsets[Index], Table->Names[Index], AsciiStrLen (Table->Names[Index]) + 1);
    }

    Header->Magic           = CpuToFdt32 (FDT_MAGIC);
    Header->TotalSize       = CpuToFdt32 ((UINT32)*BufferSize);
    Header->OffsetDtStruct  = CpuToFdt32 ((UINT32)(sizeof (*Header) + ReservedSize));
    Header->OffsetDtStrings = CpuToFdt32 ((UINT32)(sizeof (*Header) + ReservedSize + StructSize));
    Header->OffsetMemRsvmap = CpuToFdt32 (sizeof (*Header));
    Header->Version         = CpuToFdt32 (FDT_VERSION);
    Header->LastCompVersion = CpuToFdt32 (FDT_LAST_COMP);
    Header->BootCpuidPhys   = CpuToFdt32 (FdtBootCpuidPhys (Base));
    Header->SizeDtStrings   = CpuToFdt32 (Table->Size);
    Header->SizeDtStruct    = CpuToFdt32 ((UINT32)StructSize);
  }

  gBS->FreePool (Table->Names);
  gBS->FreePool (Table);
  return Status;
}

EFI_STATUS
ApplyOverlays (
  IN  UINT8    *Base,
  IN  UINT8    **Overlays,
  IN  UINTN    Count,
  IN  BOOLEAN  Strict,
  OUT UINT8    **Fdt,
  OUT UINTN    *BufferSize
  )
{
  DT_ARENA    Arena;
  DT_NODE     *Root;
  DT_NODE     *Overlay;
  DT_BUFFER   *Buffer;
  UINTN       NodeCount;
  UINTN       PropCount;
  UINTN       Index;
  EFI_STATUS  Status;

  ZeroMem (&Arena, sizeof (Arena));
  Status = EFI_SUCCESS;
  for (Index = 0; !EFI_ERROR (Status) && (Index <= Count); Index++) {
    Status = ParseTree ((Index == 0) ? Base : Overlays[Index - 1], &Arena, &Root);
  }

  NodeCount = Arena.NodeCount;
  PropCount = Arena.PropCount;
  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePool (EfiLoaderData, NodeCount * sizeof (DT_NODE) + PropCount * sizeof (DT_PROP), (VOID **)&Arena.Nodes);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Arena.Props     = (DT_PROP *)(Arena.Nodes + NodeCount);
  Arena.NodeLimit = NodeCount;
  Arena.PropLimit = PropCount;
  Arena.NodeCount = 0;
  Arena.PropCount = 0;
  Status          = ParseTree (Base, &Arena, &Root);
  for (Index = 0; !EFI_ERROR (Status) && (Index < Count); Index++) {
    Status = ParseTree (Overlays[Index], &Arena, &Overlay);
    if (!EFI_ERROR (Status)) {
      Status = ApplyOverlayTree (Root, Overlay, &Arena, Strict, Index);
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = WriteTree (Base, Root, PropCount, Fdt, BufferSize);
  }

  while (Arena.Buffers != NULL) {
    Buffer        = Arena.Buffers;
    Arena.Buffers = Buffer->Next;
    gBS->FreePool (Buffer);
  }

  gBS->FreePool (Arena.Nodes);
  return Status;
}
