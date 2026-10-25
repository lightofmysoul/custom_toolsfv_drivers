#include <Uefi.h>
#include <Library/PrintLib.h>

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
  CHAR16  Line[160];

  if (SystemTable->ConOut == NULL) {
    return EFI_UNSUPPORTED;
  }

  UnicodeSPrint (
    Line,
    sizeof (Line),
    L"hello from payload: EL%lu, firmware %s 0x%08x, UEFI 0x%08x\n",
    CurrentEl (),
    SystemTable->FirmwareVendor != NULL ? SystemTable->FirmwareVendor : L"?",
    SystemTable->FirmwareRevision,
    SystemTable->Hdr.Revision
    );
  return SystemTable->ConOut->OutputString (SystemTable->ConOut, Line);
}
