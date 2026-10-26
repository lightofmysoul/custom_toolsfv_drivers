#include <Uefi.h>
#include <Library/PrintLib.h>

STATIC
UINT64
TranslateForWrite (
  IN UINTN  Address
  )
{
  UINT64  Par;

  __asm__ volatile ("at s1e1w, %1\n\tisb\n\tmrs %0, par_el1" : "=r" (Par) : "r" (Address) : "memory");
  return Par;
}

EFI_STATUS
EFIAPI
CrashEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  CHAR16  Line[96];
  UINTN   Address;
  UINT64  Par;

  Address = 0;
  // hide the NULL from the optimizer
  __asm__ volatile ("" : "+r" (Address));
  Par = TranslateForWrite (Address);
  UnicodeSPrint (
    Line,
    sizeof (Line),
    L"crash payload: PAR_EL1 0x%lx for NULL, %s\n",
    Par,
    (Par & 1) != 0 ? L"writing to it" : L"mapped, not writing"
    );
  if (SystemTable->ConOut != NULL) {
    SystemTable->ConOut->OutputString (SystemTable->ConOut, Line);
  }

  if ((Par & 1) == 0) {
    return EFI_UNSUPPORTED;
  }

  *(volatile UINT32 *)Address = 0xDEAD;
  return EFI_ABORTED;
}
