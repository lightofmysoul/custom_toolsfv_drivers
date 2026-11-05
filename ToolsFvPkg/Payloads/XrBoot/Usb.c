#include "XrBoot.h"

#ifdef XRBOOT_USB

#include <Protocol/UsbIo.h>

#define QCOM_USB_CONFIG_PROTOCOL_GUID \
  { 0xE722B03F, 0xB250, 0x42CE, { 0x8E, 0xBD, 0x5B, 0xD5, 0x18, 0x12, 0xD0, 0x37 } }

#define QCOM_TLMM_PROTOCOL_GUID \
  { 0xAD9AEC18, 0x7BF0, 0x4809, { 0x9E, 0x96, 0x30, 0x12, 0x30, 0x9F, 0x3D, 0xF7 } }

#define QCOM_I2C_PROTOCOL_GUID \
  { 0xB27AE8B1, 0x3E10, 0x4D07, { 0xAB, 0x5C, 0xEB, 0x9A, 0x6D, 0xC6, 0xFA, 0x8F } }

#define ATTACH_TIMEOUT_MS  1000
#define ATTACH_SETTLE_MS   3000
#define ATTACH_POLL_US     10000
#define ENUM_TIMEOUT_MS    2000
#define ENUM_DEADLINE_MS   5000
#define ENUM_SETTLE_MS     300
#define HUB_SETTLE_MS      1000
#define ENUM_POLL_US       20000
#define WATCH_PERIOD       (100 * 10000)
#define WATCH_FAILURES     3
#define USB_HUB_CLASS      0x09

#define USB_CORE          0
#define USB_HOST_MODE     1
#define USB_DEVICE_MODE   4
#define USB_INVALID_MODE  0x10000

// S2MM006 of the USB-C port, as Ccic.efi reaches it
#define PDIC_I2C_INSTANCE     11
#define PDIC_I2C_ADDRESS      0x33
#define PDIC_I2C_KHZ          100
#define PDIC_I2C_STRETCH_US   500
#define PDIC_I2C_TIMEOUT_MS   500
#define PDIC_CC_STATUS1       0x11
#define PDIC_CC_STATUS2       0x12
#define PDIC_CC_CTRL1         0x22
#define CC_STATUS1_ATTACH     BIT1
#define CC_STATUS2_VBUS_REQ   BIT2
#define CC_STATUS(Status1)    ((Status1) >> 4)
#define CC_STATUS_SINK        1
#define CC_CTRL1_ROLE_MASK    0x0F
#define CC_CTRL1_DRP_TRY_SNK  (BIT1 | (3 << 2))

// its GPIOs: DT usbpd,otg_buck_en, otg_sw and vbus_discharging
#define OTG_BUCK_EN_GPIO     108
#define OTG_SW_GPIO          107
#define VBUS_DISCHARGE_GPIO  174
#define OTG_STEP_US          1000
#define VBUS_DISCHARGE_US    120000
#define TLMM_OUTPUT(Gpio)    (0x20000000 | BIT14 | ((UINT32)(Gpio) << 4))

// UsbConfigDxe of I610UEU2AZCI: its revision and RVAs
#define USB_CONFIG_REVISION   0x10005
#define USB_CONFIG_SIGNATURE  SIGNATURE_32 ('u', 's', 'b', 'c')
#define RVA_START_CONTROLLER  0x1538
#define RVA_CORES             0x14378
#define RVA_MAIN_DEV          0x14460

typedef enum {
  PartnerUnknown,
  PartnerNone,
  PartnerPowerSource,
  PartnerDevice
} USB_PARTNER;

typedef struct _QCOM_USB_CONFIG_PROTOCOL QCOM_USB_CONFIG_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *QCOM_USB_CONFIG_CONTROLLER)(
  IN QCOM_USB_CONFIG_PROTOCOL  *This,
  IN UINT32                    CoreNum,
  IN UINT32                    Mode
  );

struct _QCOM_USB_CONFIG_PROTOCOL {
  UINT64                        Revision;
  VOID                          *Reserved08[9];
  QCOM_USB_CONFIG_CONTROLLER    StartController;
  QCOM_USB_CONFIG_CONTROLLER    StopController;
  VOID                          *Reserved60[5];
  UINT32                        CoreNum;
  UINT32                        ModeType;
  BOOLEAN                       PortSimulated;
  VOID                          *Reserved98[4];
};

typedef struct {
  UINT64                      Signature;
  EFI_HANDLE                  HostClientHandle;
  EFI_HANDLE                  PeripheralClientHandle;
  VOID                        *Core;
  VOID                        *Port;
  QCOM_USB_CONFIG_PROTOCOL    UsbConfig;
  BOOLEAN                     ModeLocked;
  UINT32                      LockedMode;
} USB_CONFIG_DEV;

STATIC_ASSERT (sizeof (QCOM_USB_CONFIG_PROTOCOL) == 0xB8, "QcomUsbConfig protocol size");
STATIC_ASSERT (sizeof (USB_CONFIG_DEV) == 0xE8, "UsbConfigDxe core record size");

typedef
EFI_STATUS
(EFIAPI *QCOM_TLMM_CONFIG_GPIO)(
  IN UINT32  Config,
  IN UINT32  Enable
  );

typedef
EFI_STATUS
(EFIAPI *QCOM_TLMM_GPIO_OUT)(
  IN UINT32  Config,
  IN UINT32  Value
  );

typedef struct {
  UINT64                   Revision;
  QCOM_TLMM_CONFIG_GPIO    ConfigGpio;
  VOID                     *ConfigGpioGroup;
  VOID                     *GpioIn;
  QCOM_TLMM_GPIO_OUT       GpioOut;
} QCOM_TLMM_PROTOCOL;

typedef struct {
  UINT32    BusFrequencyKhz;
  UINT32    SlaveAddress;
  UINT32    SlaveAddressType;
  UINT32    SlaveMaxClockStretchUs;
  UINT32    CoreConfiguration1;
  UINT32    CoreConfiguration2;
} I2C_SLAVE_CONFIG;

typedef
UINT32
(EFIAPI *QCOM_I2C_OPEN)(
  IN  UINT32  Instance,
  OUT VOID    **Handle
  );

typedef
UINT32
(EFIAPI *QCOM_I2C_READ_WRITE)(
  IN     VOID              *Handle,
  IN     I2C_SLAVE_CONFIG  *Config,
  IN     UINT16            Offset,
  IN     UINT16            OffsetLength,
  IN OUT UINT8             *Buffer,
  IN     UINT16            Length,
  OUT    UINT32            *Transferred,
  IN     UINT32            TimeoutMs
  );

typedef
UINT32
(EFIAPI *QCOM_I2C_CLOSE)(
  IN VOID  *Handle
  );

typedef struct {
  UINT64                 Revision;
  QCOM_I2C_OPEN          Open;
  QCOM_I2C_READ_WRITE    Read;
  QCOM_I2C_READ_WRITE    Write;
  VOID                   *Transfer;
  QCOM_I2C_CLOSE         Close;
} QCOM_I2C_PROTOCOL;

typedef struct {
  UINTN    Interfaces;
  UINTN    Hubs;
  UINTN    Storage;
  UINTN    Disks;
  UINTN    Volumes;
} USB_SCAN;

STATIC EFI_GUID                  mUsbConfigGuid = QCOM_USB_CONFIG_PROTOCOL_GUID;
STATIC EFI_GUID                  mTlmmGuid      = QCOM_TLMM_PROTOCOL_GUID;
STATIC EFI_GUID                  mI2cGuid       = QCOM_I2C_PROTOCOL_GUID;
STATIC CONST CHAR8               *mPartnerNames[] = {
  "S2MM006 does not answer", "nothing attached", "a power source attached", "a device attached"
};
STATIC I2C_SLAVE_CONFIG          mPdicConfig = { PDIC_I2C_KHZ, PDIC_I2C_ADDRESS, 0, PDIC_I2C_STRETCH_US, 0, 0 };
STATIC QCOM_USB_CONFIG_PROTOCOL  *mUsbConfig;
STATIC USB_CONFIG_DEV            *mCore;
STATIC QCOM_TLMM_PROTOCOL        *mTlmm;
STATIC QCOM_I2C_PROTOCOL         *mI2c;
STATIC VOID                      *mPdic;
STATIC EFI_EVENT                 mWatchEvent;
STATIC UINTN                     mWatchFailures;
STATIC UINT8                     mSavedCcCtrl1;
STATIC BOOLEAN                   mRoleChanged;
STATIC BOOLEAN                   mVbusOn;
STATIC BOOLEAN                   mHostTried;
STATIC BOOLEAN                   mUnlocked;
STATIC UINT32                    mSavedLockedMode;
STATIC UINT32                    mOriginalMode;

STATIC
EFI_STATUS
FindUsbCore (
  VOID
  )
{
  EFI_HANDLE                 *Handles;
  UINTN                      Count;
  UINTN                      Index;
  EFI_LOADED_IMAGE_PROTOCOL  *Loaded;
  UINTN                      Base;
  USB_CONFIG_DEV             *Cores;
  USB_CONFIG_DEV             *Main;
  EFI_STATUS                 Status;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, (VOID **)&mUsbConfig);
  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  Base = 0;
  for (Index = 0; (Index < Count) && (Base == 0); Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded)) &&
        ((UINTN)mUsbConfig >= (UINTN)Loaded->ImageBase) &&
        ((UINTN)mUsbConfig - (UINTN)Loaded->ImageBase < Loaded->ImageSize))
    {
      Base = (UINTN)Loaded->ImageBase;
    }
  }

  gBS->FreePool (Handles);
  Cores = (USB_CONFIG_DEV *)(Base + RVA_CORES);
  Main  = (USB_CONFIG_DEV *)(Base + RVA_MAIN_DEV);
  if ((Base == 0) || (mUsbConfig->Revision != USB_CONFIG_REVISION) ||
      ((UINTN)mUsbConfig->StartController != Base + RVA_START_CONTROLLER) ||
      (Cores->Signature != USB_CONFIG_SIGNATURE) || (Main->Signature != USB_CONFIG_SIGNATURE) ||
      ((mUsbConfig != &Main->UsbConfig) && (mUsbConfig != &Cores->UsbConfig)))
  {
    return EFI_INCOMPATIBLE_VERSION;
  }

  mCore = Cores;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
OpenPort (
  VOID
  )
{
  EFI_STATUS  Status;

  Status = FindUsbCore ();
  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mTlmmGuid, NULL, (VOID **)&mTlmm);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mI2cGuid, NULL, (VOID **)&mI2c);
  }

  if (!EFI_ERROR (Status) && (mI2c->Open (PDIC_I2C_INSTANCE, &mPdic) != 0)) {
    mPdic  = NULL;
    Status = EFI_DEVICE_ERROR;
  }

  return Status;
}

STATIC
BOOLEAN
PdicRead (
  IN  UINT16  Register,
  OUT UINT8   *Value
  )
{
  UINT32  Transferred;

  *Value      = 0;
  Transferred = 0;
  return (mI2c->Read (mPdic, &mPdicConfig, Register, sizeof (UINT16), Value, 1, &Transferred, PDIC_I2C_TIMEOUT_MS) == 0) &&
         (Transferred == 1);
}

STATIC
BOOLEAN
PdicWrite (
  IN UINT16  Register,
  IN UINT8   Value
  )
{
  UINT32  Transferred;

  Transferred = 0;
  return (mI2c->Write (mPdic, &mPdicConfig, Register, sizeof (UINT16), &Value, 1, &Transferred, PDIC_I2C_TIMEOUT_MS) == 0) &&
         (Transferred == 1);
}

STATIC
USB_PARTNER
ReadPartner (
  OUT UINT8  *Status1
  )
{
  UINT8  Status2;

  if (!PdicRead (PDIC_CC_STATUS1, Status1) || !PdicRead (PDIC_CC_STATUS2, &Status2)) {
    return PartnerUnknown;
  }

  if (((*Status1 & CC_STATUS1_ATTACH) != 0) && (CC_STATUS (*Status1) == CC_STATUS_SINK)) {
    return PartnerPowerSource;
  }

  return ((Status2 & CC_STATUS2_VBUS_REQ) != 0) ? PartnerDevice : PartnerNone;
}

// UEFI leaves the role as it was, often sink-only: blind to devices
STATIC
VOID
SetDualRole (
  VOID
  )
{
  UINT8  CcCtrl1;

  if (PdicRead (PDIC_CC_CTRL1, &CcCtrl1) && ((CcCtrl1 & CC_CTRL1_ROLE_MASK) != CC_CTRL1_DRP_TRY_SNK)) {
    mSavedCcCtrl1 = CcCtrl1;
    mRoleChanged  = PdicWrite (PDIC_CC_CTRL1, (CcCtrl1 & ~CC_CTRL1_ROLE_MASK) | CC_CTRL1_DRP_TRY_SNK);
  }
}

STATIC
VOID
RestoreRole (
  VOID
  )
{
  if (mRoleChanged) {
    mRoleChanged = !PdicWrite (PDIC_CC_CTRL1, mSavedCcCtrl1);
  }
}

STATIC
USB_PARTNER
DetectPartner (
  VOID
  )
{
  USB_PARTNER  Partner;
  UINT8        Status1;
  UINT64       Start;
  UINT64       Timeout;

  Partner = ReadPartner (&Status1);
  if (Partner != PartnerNone) {
    return Partner;
  }

  SetDualRole ();
  Start   = GetMilliseconds ();
  Timeout = ATTACH_TIMEOUT_MS;
  while ((Partner == PartnerNone) && (GetMilliseconds () - Start < Timeout)) {
    gBS->Stall (ATTACH_POLL_US);
    Partner = ReadPartner (&Status1);
    if ((Status1 & CC_STATUS1_ATTACH) != 0) {
      Timeout = ATTACH_SETTLE_MS;
    }
  }

  return Partner;
}

STATIC
VOID
SetGpio (
  IN UINT32  Gpio,
  IN UINT32  Value
  )
{
  if (!EFI_ERROR (mTlmm->ConfigGpio (TLMM_OUTPUT (Gpio), 1))) {
    mTlmm->GpioOut (TLMM_OUTPUT (Gpio), Value);
  }
}

// the order of the Linux driver (pdic_policy vbus_turn_on_ctrl)
STATIC
VOID
EnableVbus (
  VOID
  )
{
  mVbusOn = TRUE;
  SetGpio (VBUS_DISCHARGE_GPIO, 1);
  SetGpio (OTG_BUCK_EN_GPIO, 1);
  gBS->Stall (OTG_STEP_US);
  SetGpio (OTG_SW_GPIO, 1);
}

// discharging fights a power source, Linux does it only as source
STATIC
VOID
DisableVbus (
  IN BOOLEAN  Discharge
  )
{
  SetGpio (OTG_BUCK_EN_GPIO, 0);
  gBS->Stall (OTG_STEP_US);
  SetGpio (OTG_SW_GPIO, 0);
  if (Discharge) {
    gBS->Stall (OTG_STEP_US);
    SetGpio (VBUS_DISCHARGE_GPIO, 0);
    gBS->Stall (VBUS_DISCHARGE_US);
    SetGpio (VBUS_DISCHARGE_GPIO, 1);
  }

  mVbusOn = FALSE;
}

// the firmware simulates the port, nothing else turns VBUS off;
// one-shot: a read can block 410 ms, longer than the period
STATIC
VOID
EFIAPI
WatchPartner (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  USB_PARTNER  Partner;
  UINT8        Status1;

  if (!mVbusOn) {
    return;
  }

  Partner        = ReadPartner (&Status1);
  mWatchFailures = (Partner == PartnerUnknown) ? mWatchFailures + 1 : 0;
  if ((Partner == PartnerNone) || (Partner == PartnerPowerSource) || (mWatchFailures == WATCH_FAILURES)) {
    DisableVbus (Partner == PartnerNone);
    Log ("xrboot: usb: %a, VBUS off\n", mPartnerNames[Partner]);
    return;
  }

  gBS->SetTimer (Event, TimerRelative, WATCH_PERIOD);
}

STATIC
EFI_STATUS
StartWatch (
  VOID
  )
{
  EFI_STATUS  Status;

  mWatchFailures = 0;
  Status         = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, WatchPartner, NULL, &mWatchEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mWatchEvent, TimerRelative, WATCH_PERIOD);
  }

  return Status;
}

// UsbConfigDxe locks the core to device mode for its simulated port
STATIC
EFI_STATUS
StartHost (
  VOID
  )
{
  mOriginalMode = mCore->UsbConfig.ModeType;
  if (mCore->ModeLocked && (mCore->LockedMode != USB_HOST_MODE)) {
    mSavedLockedMode  = mCore->LockedMode;
    mCore->ModeLocked = FALSE;
    mUnlocked         = TRUE;
  }

  mHostTried = TRUE;
  return mUsbConfig->StartController (mUsbConfig, USB_CORE, USB_HOST_MODE);
}

// a StartController that failed to install its handle leaves ModeType
// set; stopping that mode hits a fatal firmware assert
STATIC
VOID
DropIncompleteMode (
  VOID
  )
{
  if (((mCore->UsbConfig.ModeType == USB_HOST_MODE) && (mCore->HostClientHandle == NULL)) ||
      ((mCore->UsbConfig.ModeType == USB_DEVICE_MODE) && (mCore->PeripheralClientHandle == NULL)))
  {
    mCore->UsbConfig.ModeType = USB_INVALID_MODE;
  }
}

// a failed StartController may have stopped the old mode already
STATIC
VOID
StopHost (
  VOID
  )
{
  EFI_STATUS  Status;

  if (!mHostTried) {
    return;
  }

  DropIncompleteMode ();
  Status = EFI_SUCCESS;
  if ((mOriginalMode != USB_HOST_MODE) && (mCore->UsbConfig.ModeType == USB_HOST_MODE)) {
    Status = mUsbConfig->StopController (mUsbConfig, USB_CORE, USB_HOST_MODE);
  }

  if (mUnlocked) {
    mCore->LockedMode = mSavedLockedMode;
    mCore->ModeLocked = TRUE;
    mUnlocked         = FALSE;
  }

  if (!EFI_ERROR (Status) && (mOriginalMode != USB_INVALID_MODE) && (mOriginalMode != USB_HOST_MODE)) {
    Status = mUsbConfig->StartController (mUsbConfig, USB_CORE, mOriginalMode);
  }

  if (EFI_ERROR (Status)) {
    Log ("xrboot: usb: controller not restored to mode 0x%x: %r\n", mOriginalMode, Status);
    return;
  }

  mHostTried = FALSE;
}

// on unplug, a TPL_CALLBACK timer frees UsbIo and device paths
STATIC
BOOLEAN
IsUsbHandle (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;
  EFI_TPL                   OldTpl;
  BOOLEAN                   Usb;

  Usb    = FALSE;
  OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
  if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Path))) {
    for ( ; !Usb && !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
      Usb = (DevicePathType (Path) == MESSAGING_DEVICE_PATH) &&
            ((DevicePathSubType (Path) == MSG_USB_DP) || (DevicePathSubType (Path) == MSG_USB_CLASS_DP) ||
             (DevicePathSubType (Path) == MSG_USB_WWID_DP));
    }
  }

  gBS->RestoreTPL (OldTpl);
  return Usb;
}

STATIC
UINTN
CountUsbHandles (
  IN EFI_GUID  *Protocol
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;
  UINTN       Found;

  Found = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles))) {
    for (Index = 0; Index < Count; Index++) {
      Found += IsUsbHandle (Handles[Index]) ? 1 : 0;
    }

    gBS->FreePool (Handles);
  }

  return Found;
}

STATIC
VOID
ScanUsb (
  OUT USB_SCAN  *Scan
  )
{
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  EFI_USB_IO_PROTOCOL           *UsbIo;
  EFI_USB_INTERFACE_DESCRIPTOR  Interface;
  EFI_TPL                       OldTpl;

  ZeroMem (Scan, sizeof (*Scan));
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles))) {
    OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
    for (Index = 0; Index < Count; Index++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo)) ||
          EFI_ERROR (UsbIo->UsbGetInterfaceDescriptor (UsbIo, &Interface)))
      {
        continue;
      }

      Scan->Interfaces++;
      Scan->Hubs    += (Interface.InterfaceClass == USB_HUB_CLASS) ? 1 : 0;
      Scan->Storage += (Interface.InterfaceClass == USB_MASS_STORE_CLASS) ? 1 : 0;
    }

    gBS->RestoreTPL (OldTpl);
    gBS->FreePool (Handles);
  }

  Scan->Disks   = CountUsbHandles (&gEfiBlockIoProtocolGuid);
  Scan->Volumes = CountUsbHandles (&gEfiSimpleFileSystemProtocolGuid);
}

STATIC
VOID
ConnectUsb (
  VOID
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles))) {
    for (Index = 0; Index < Count; Index++) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }

    gBS->FreePool (Handles);
  }
}

STATIC
EFI_STATUS
OpenUsbVolume (
  IN  CONST CHAR16       *Label,
  OUT EFI_HANDLE         *Device,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;
  EFI_TPL     OldTpl;
  EFI_STATUS  Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EFI_NOT_FOUND;
  for (Index = 0; (Index < Count) && (Status == EFI_NOT_FOUND); Index++) {
    OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
    if (IsUsbHandle (Handles[Index]) && !EFI_ERROR (OpenHandleFileSystem (Handles[Index], Label, Root))) {
      *Device = Handles[Index];
      Status  = EFI_SUCCESS;
    }

    gBS->RestoreTPL (OldTpl);
  }

  gBS->FreePool (Handles);
  return Status;
}

// the firmware adds a device's interfaces, disks and volumes at once
STATIC
EFI_STATUS
WaitForVolume (
  IN  CONST CHAR16       *Label,
  OUT EFI_HANDLE         *Device,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  USB_SCAN  Scan;
  USB_SCAN  Last;
  UINT64    Start;
  UINT64    Changed;
  UINT64    Now;

  ZeroMem (&Last, sizeof (Last));
  Start   = GetMilliseconds ();
  Changed = Start;
  for ( ; ; ) {
    gBS->Stall (ENUM_POLL_US);
    ScanUsb (&Scan);
    if (CompareMem (&Scan, &Last, sizeof (Scan)) != 0) {
      ConnectUsb ();
      ScanUsb (&Scan);
      Log (
        "xrboot: usb: %lu interfaces (%lu hubs, %lu storage), %lu disks, %lu volumes\n",
        (UINT64)Scan.Interfaces,
        (UINT64)Scan.Hubs,
        (UINT64)Scan.Storage,
        (UINT64)Scan.Disks,
        (UINT64)Scan.Volumes
        );
      if ((Scan.Volumes > 0) && !EFI_ERROR (OpenUsbVolume (Label, Device, Root))) {
        return EFI_SUCCESS;
      }

      CopyMem (&Last, &Scan, sizeof (Scan));
      Changed = GetMilliseconds ();
    }

    Now = GetMilliseconds ();
    if (Now - Start >= ENUM_DEADLINE_MS) {
      return EFI_TIMEOUT;
    }

    if ((Scan.Interfaces == 0) && (Now - Start >= ENUM_TIMEOUT_MS)) {
      return EFI_NOT_FOUND;
    }

    if ((Scan.Interfaces > 0) && (Now - Changed >= ((Scan.Hubs > 0) ? HUB_SETTLE_MS : ENUM_SETTLE_MS))) {
      return EFI_NOT_FOUND;
    }
  }
}

EFI_STATUS
OpenUsbFileSystem (
  IN  CONST CHAR16       *Label,
  OUT EFI_HANDLE         *Device,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  UINT64       Start;
  USB_PARTNER  Partner;
  EFI_STATUS   Status;

  Start  = GetMilliseconds ();
  Status = OpenPort ();
  if (EFI_ERROR (Status)) {
    Log ("xrboot: usb: %r\n", Status);
    StopUsb ();
    return Status;
  }

  Partner = DetectPartner ();
  Log ("xrboot: usb: %a after %lu ms\n", mPartnerNames[Partner], GetMilliseconds () - Start);
  Status = EFI_NOT_FOUND;
  if (Partner == PartnerDevice) {
    EnableVbus ();
    Status = StartWatch ();
    if (!EFI_ERROR (Status)) {
      Status = StartHost ();
    }

    if (!EFI_ERROR (Status)) {
      Status = WaitForVolume (Label, Device, Root);
    }

    Log ("xrboot: usb: %s volume: %r after %lu ms\n", Label, Status, GetMilliseconds () - Start);
  }

  if (EFI_ERROR (Status)) {
    StopUsb ();
  }

  return Status;
}

VOID
StopUsb (
  VOID
  )
{
  USB_PARTNER  Partner;
  UINT8        Status1;

  if (mWatchEvent != NULL) {
    gBS->CloseEvent (mWatchEvent);
    mWatchEvent = NULL;
  }

  if (mCore != NULL) {
    StopHost ();
  }

  if (mVbusOn) {
    Partner = ReadPartner (&Status1);
    DisableVbus ((Partner == PartnerDevice) || (Partner == PartnerNone));
  }

  if (mPdic != NULL) {
    RestoreRole ();
    mI2c->Close (mPdic);
    mPdic = NULL;
  }
}

#endif
