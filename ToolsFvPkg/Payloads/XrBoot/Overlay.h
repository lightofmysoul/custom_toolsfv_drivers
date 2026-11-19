#ifndef OVERLAY_H_
#define OVERLAY_H_

#include "XrBoot.h"

typedef struct DT_PROP  DT_PROP;
typedef struct DT_NODE  DT_NODE;

struct DT_PROP {
  CONST CHAR8    *Name;
  UINT8          *Data;
  UINT32         Length;
  UINT32         NameOffset;
  DT_PROP        *Next;
};

struct DT_NODE {
  CONST CHAR8    *Name;
  DT_PROP        *Props;
  DT_PROP        **LastProp;
  DT_NODE        *Children;
  DT_NODE        **LastChild;
  DT_NODE        *Next;
  DT_NODE        *Parent;
  DT_NODE        *Target;
};

DT_PROP *
FindProp (
  IN DT_NODE      *Node,
  IN CONST CHAR8  *Name
  );

DT_NODE *
FindPath (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Path,
  IN UINTN        Length
  );

DT_NODE *
HypervisorLabelNode (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Label
  );

DT_NODE *
HypervisorTargetNode (
  IN DT_NODE      *Root,
  IN CONST CHAR8  *Path
  );

#endif
