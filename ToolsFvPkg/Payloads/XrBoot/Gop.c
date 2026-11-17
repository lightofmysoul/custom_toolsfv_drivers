#include "XrBoot.h"

STATIC EFI_HANDLE  *mGopHandles;
STATIC VOID        **mGops;
STATIC UINTN       mGopCount;

VOID
UninstallGop (
  VOID
  )
{
  UINTN       Index;
  EFI_STATUS  Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid, NULL, &mGopCount, &mGopHandles);
  if (!EFI_ERROR (Status)) {
    Status = gBS->AllocatePool (EfiLoaderData, mGopCount * sizeof (*mGops), (VOID **)&mGops);
    if (EFI_ERROR (Status)) {
      gBS->FreePool (mGopHandles);
    }
  }

  if (EFI_ERROR (Status)) {
    mGopCount = 0;
    return;
  }

  for (Index = 0; Index < mGopCount; Index++) {
    Status = gBS->HandleProtocol (mGopHandles[Index], &gEfiGraphicsOutputProtocolGuid, &mGops[Index]);
    if (!EFI_ERROR (Status)) {
      Status = gBS->UninstallProtocolInterface (mGopHandles[Index], &gEfiGraphicsOutputProtocolGuid, mGops[Index]);
    }

    if (EFI_ERROR (Status)) {
      mGops[Index] = NULL;
    }

    Log ("xrboot: GOP %u uninstall: %r\n", (UINT32)Index, Status);
  }
}

VOID
ReinstallGop (
  VOID
  )
{
  UINTN       Index;
  EFI_STATUS  Status;

  if (mGopCount == 0) {
    return;
  }

  for (Index = 0; Index < mGopCount; Index++) {
    if (mGops[Index] != NULL) {
      Status = gBS->InstallProtocolInterface (
                      &mGopHandles[Index],
                      &gEfiGraphicsOutputProtocolGuid,
                      EFI_NATIVE_INTERFACE,
                      mGops[Index]
                      );
      Log ("xrboot: GOP %u reinstall: %r\n", (UINT32)Index, Status);
      if (!EFI_ERROR (Status)) {
        // the uninstall stopped GraphicsConsoleDxe on this handle
        Status = gBS->ConnectController (mGopHandles[Index], NULL, NULL, TRUE);
        Log ("xrboot: GOP %u reconnect: %r\n", (UINT32)Index, Status);
      }
    }
  }

  gBS->FreePool (mGops);
  gBS->FreePool (mGopHandles);
  mGopCount = 0;
}
