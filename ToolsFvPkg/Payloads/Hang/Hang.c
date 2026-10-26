#include <Uefi.h>

EFI_STATUS
EFIAPI
HangEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  if (SystemTable->ConOut != NULL) {
    SystemTable->ConOut->OutputString (SystemTable->ConOut, L"hang payload: looping forever\r\n");
  }

  for ( ; ; ) {
    __asm__ volatile ("" ::: "memory");
  }
}
