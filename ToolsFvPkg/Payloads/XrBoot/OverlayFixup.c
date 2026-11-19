#include "Overlay.h"

#define TIMER_LABEL     "arch_timer"
#define TIMER_NODE      "arm,armv8-timer"
#define DOWNSTREAM_SCM  "/firmware/qcom_scm"
#define UPSTREAM_SCM    "/firmware/scm"

STATIC
DT_NODE *
FindCompatible (
  IN DT_NODE      *Node,
  IN CONST CHAR8  *Compatible
  )
{
  DT_PROP  *Prop;
  DT_NODE  *Child;
  DT_NODE  *Found;
  UINT32   Start;
  UINTN    Length;

  Prop = FindProp (Node, "compatible");
  for (Start = 0; (Prop != NULL) && (Start < Prop->Length); Start += (UINT32)Length + 1) {
    Length = AsciiStrnLenS ((CONST CHAR8 *)Prop->Data + Start, Prop->Length - Start);
    if ((Length == AsciiStrLen (Compatible)) && (CompareMem (Prop->Data + Start, Compatible, Length) == 0)) {
      return Node;
    }
  }

  for (Child = Node->Children; Child != NULL; Child = Child->Next) {
    Found = FindCompatible (Child, Compatible);
    if (Found != NULL) {
      return Found;
    }
  }

  return NULL;
}

DT_NODE *
HypervisorLabelNode (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Label
  )
{
  return (AsciiStrCmp (Label, TIMER_LABEL) == 0) ? FindCompatible (Root, TIMER_NODE) : NULL;
}

DT_NODE *
HypervisorTargetNode (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Path
  )
{
  return (AsciiStrCmp (Path, DOWNSTREAM_SCM) == 0) ? FindPath (Root, UPSTREAM_SCM, sizeof (UPSTREAM_SCM) - 1) : NULL;
}
