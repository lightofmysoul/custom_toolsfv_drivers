#include "XrBoot.h"
#include <IndustryStandard/PeImage.h>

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

STATIC
VOID
LogVersion (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  EFI_IMAGE_DOS_HEADER       *Dos;
  EFI_IMAGE_NT_HEADERS64     *Pe;

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image))) {
    return;
  }

  Dos = Image->ImageBase;
  if (Dos->e_magic != EFI_IMAGE_DOS_SIGNATURE) {
    return;
  }

  // GenFw puts VERSION_STRING of XrBoot.inf into the PE header.
  Pe = (EFI_IMAGE_NT_HEADERS64 *)((UINT8 *)Dos + Dos->e_lfanew);
  Log ("xrboot: version %u.%u\n", Pe->OptionalHeader.MajorImageVersion, Pe->OptionalHeader.MinorImageVersion);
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
  LogVersion (ImageHandle);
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
