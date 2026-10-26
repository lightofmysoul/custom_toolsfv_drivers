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
  LINUX_BOOT_BUNDLE  *Bundle;
  UINT32             BundleSize;
  EFI_STATUS         Status;

  if (CurrentEl () != 1) {
    Log ("linuxboot: not at EL1, not booting\n");
    return EFI_UNSUPPORTED;
  }

  Status = LoadBundle (ImageHandle, &Bundle, &BundleSize);
  if (EFI_ERROR (Status)) {
    Log ("linuxboot: bundle: %r\n", Status);
    return Status;
  }

  if ((Bundle->Flags & BUNDLE_FLAG_LOG) != 0) {
    StartFileLog ();
  }

  if ((Bundle->Flags & BUNDLE_FLAG_EFI_STUB) != 0) {
    Status = BootEfiStub (ImageHandle, Bundle);
  } else {
    Status = BootAndroid (ImageHandle, Bundle);
  }

  StopFileLog ();
  gBS->FreePool (Bundle);
  return Status;
}
