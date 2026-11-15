#include "XrBoot.h"

STATIC
UINT64
CurrentEl (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (Value));
  return (Value >> 2) & 3;
}

EFI_STATUS
EFIAPI
XrBootEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  InitializeLog ();
  if (CurrentEl () != 1) {
    Log ("xrboot: not at EL1, not booting\n");
    return EFI_UNSUPPORTED;
  }

  Status = RunBootManager (ImageHandle);
  if (RootOfTrustSent ()) {
    Log ("xrboot: root of trust sent, ABL can't set it again, resetting\n");
    StopFileLog ();
    gRT->ResetSystem (EfiResetCold, Status, 0, NULL);
    CpuDeadLoop ();
  }

  StopFileLog ();
  return Status;
}
