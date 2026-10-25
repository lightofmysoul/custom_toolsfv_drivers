#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

STATIC CHAR16  mExitText[256];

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
HelloEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  ConOutStatus;

  ConOutStatus = EFI_NOT_READY;
  if (SystemTable->ConOut != NULL) {
    ConOutStatus = SystemTable->ConOut->OutputString (SystemTable->ConOut, L"toolsfv hello payload: ConOut\r\n");
  }

  UnicodeSPrint (
    mExitText,
    sizeof (mExitText),
    L"hello from payload: EL%lu, firmware %s 0x%08x, UEFI 0x%08x, ConOut %r",
    CurrentEl (),
    SystemTable->FirmwareVendor != NULL ? SystemTable->FirmwareVendor : L"?",
    SystemTable->FirmwareRevision,
    SystemTable->Hdr.Revision,
    ConOutStatus
    );
  // CoreExit copies ExitData before the image is unloaded, a pool buffer would leak
  return gBS->Exit (ImageHandle, EFI_SUCCESS, StrSize (mExitText), mExitText);
}
