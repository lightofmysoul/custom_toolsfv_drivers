#include "XrBoot.h"

#define BOARD_DT_SIZE   256
#define REV25_REVISION  25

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
BOOLEAN
IsDeviceTree (
  IN CONST VOID  *Data,
  IN UINTN       Size
  )
{
  return (Size >= sizeof (FDT_HEADER)) && (FdtCheckHeader (Data) == 0) && (FdtTotalSize (Data) <= Size);
}

STATIC
EFI_STATUS
CopyHypervisorOverlays (
  OUT VOID   *Copies[MAX_HYP_OVERLAYS],
  OUT UINTN  *Count
  )
{
  HYP_OVERLAY  Overlays[MAX_HYP_OVERLAYS];
  UINTN        HypCount;
  UINTN        Index;
  EFI_STATUS   Status;

  *Count = 0;
  Status = GetHypervisorOverlays (Overlays, &HypCount);
  for (Index = 0; !EFI_ERROR (Status) && (Index < HypCount); Index++) {
    if (!IsDeviceTree (Overlays[Index].Data, Overlays[Index].Size)) {
      Log ("xrboot: hypervisor overlay %lu: no device tree in its 0x%lx bytes, skipped\n", Index, Overlays[Index].Size);
      continue;
    }

    Status = gBS->AllocatePool (EfiLoaderData, FdtTotalSize (Overlays[Index].Data), &Copies[*Count]);
    if (!EFI_ERROR (Status)) {
      CopyMem (Copies[*Count], Overlays[Index].Data, FdtTotalSize (Overlays[Index].Data));
      (*Count)++;
    }
  }

  if (EFI_ERROR (Status)) {
    FreeCopies (Copies, *Count);
    *Count = 0;
  }

  return Status;
}

STATIC
EFI_STATUS
AddHypervisorOverlays (
  IN  UINT8  *Dtb,
  OUT UINT8  **Merged,
  OUT UINTN  *Size
  )
{
  VOID        *Copies[MAX_HYP_OVERLAYS];
  UINTN       Count;
  EFI_STATUS  Status;

  Status = CopyHypervisorOverlays (Copies, &Count);
  if (!EFI_ERROR (Status)) {
    Status = ApplyOverlays (Dtb, (UINT8 **)Copies, Count, FALSE, Merged, Size);
    FreeCopies (Copies, Count);
  }

  Log ("xrboot: device tree: %lu hypervisor overlays: %r\n", Count, Status);
  return Status;
}

EFI_STATUS
LoadDeviceTree (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Path,
  IN  UINT8              **Overlays,
  IN  UINTN              OverlayCount,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  )
{
  UINT8       *Merged;
  UINTN       Size;
  EFI_STATUS  Status;

  Status = ReadDtb (Root, Path, Dtb, DtbSize);
  if (!EFI_ERROR (Status) && (OverlayCount > 0)) {
    Status = ApplyOverlays (*Dtb, Overlays, OverlayCount, TRUE, &Merged, &Size);
    Log ("xrboot: device tree: %lu overlays: %r\n", OverlayCount, Status);
    gBS->FreePool (*Dtb);
    if (!EFI_ERROR (Status)) {
      *Dtb     = Merged;
      *DtbSize = Size;
    }
  }

  if (!EFI_ERROR (Status) && IsDeviceTree (*Dtb, *DtbSize) && !EFI_ERROR (AddHypervisorOverlays (*Dtb, &Merged, &Size))) {
    gBS->FreePool (*Dtb);
    *Dtb     = Merged;
    *DtbSize = Size;
  }

  return Status;
}

EFI_STATUS
FixupDeviceTree (
  IN OUT VOID   *Fdt,
  IN OUT UINTN  *BufferSize
  )
{
  UINT8       *Merged;
  UINTN       Size;
  EFI_STATUS  Status;

  if (!IsDeviceTree (Fdt, *BufferSize)) {
    return EFI_INVALID_PARAMETER;
  }

  if (EFI_ERROR (AddHypervisorOverlays (Fdt, &Merged, &Size))) {
    return EFI_SUCCESS;
  }

  Status = EFI_SUCCESS;
  if (Size <= *BufferSize) {
    CopyMem (Fdt, Merged, Size);
  } else {
    Log ("xrboot: device tree: 0x%lx bytes do not fit 0x%lx\n", Size, *BufferSize);
    *BufferSize = Size;
    Status      = EFI_BUFFER_TOO_SMALL;
  }

  gBS->FreePool (Merged);
  return Status;
}

EFI_STATUS
CreateBoardDeviceTree (
  OUT UINT8  **Dtb,
  OUT UINTN  *DtbSize
  )
{
  UINT32       Revision;
  CONST CHAR8  *Compatible;
  EFI_STATUS   Status;

  Status = GetBoardRevision (&Revision);
  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePool (EfiLoaderData, BOARD_DT_SIZE, (VOID **)Dtb);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Compatible = (Revision >= REV25_REVISION) ? "samsung,xrvst2-rev25" : "samsung,xrvst2-rev22";
  if ((FdtCreateEmptyTree (*Dtb, BOARD_DT_SIZE) != 0) || (FdtSetPropString (*Dtb, 0, "compatible", Compatible) != 0)) {
    gBS->FreePool (*Dtb);
    return EFI_DEVICE_ERROR;
  }

  *DtbSize = FdtTotalSize (*Dtb);
  Log ("xrboot: board revision %u is %a\n", Revision, Compatible);
  return EFI_SUCCESS;
}
