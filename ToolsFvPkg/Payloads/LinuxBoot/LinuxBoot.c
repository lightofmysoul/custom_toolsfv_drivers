#include "LinuxBoot.h"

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
LinuxBootEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  if (CurrentEl () != 1) {
    Log ("linuxboot: not at EL1, not booting\n");
    return EFI_UNSUPPORTED;
  }

  Status = RunBootManager (ImageHandle);
  if (RootOfTrustSent ()) {
    Log ("linuxboot: root of trust sent, ABL can't set it again, resetting\n");
    StopFileLog ();
    gRT->ResetSystem (EfiResetCold, Status, 0, NULL);
    CpuDeadLoop ();
  }

  StopFileLog ();
  return Status;
}
