#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DevicePathToText.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PciIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbIo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define QCOM_USB_CONFIG_PROTOCOL_GUID \
  { 0xE722B03F, 0xB250, 0x42CE, { 0x8E, 0xBD, 0x5B, 0xD5, 0x18, 0x12, 0xD0, 0x37 } }

#define QCOM_TLMM_PROTOCOL_GUID \
  { 0xAD9AEC18, 0x7BF0, 0x4809, { 0x9E, 0x96, 0x30, 0x12, 0x30, 0x9F, 0x3D, 0xF7 } }

#define QCOM_I2C_PROTOCOL_GUID \
  { 0xB27AE8B1, 0x3E10, 0x4D07, { 0xAB, 0x5C, 0xEB, 0x9A, 0x6D, 0xC6, 0xFA, 0x8F } }

#define LOG_FILE           L"\\usbprobe.log"
#define MAX_WAIT           120
#define DEFAULT_READ_MIB   64
#define READ_CHUNK         SIZE_1MB
#define ATTACH_TIMEOUT_MS  1000
#define ATTACH_SETTLE_MS   3000
#define ATTACH_POLL_US     10000
#define USB_TIMEOUT_MS     5000
#define USB_SETTLE_MS      1000
#define USB_POLL_US        20000
#define USB_HUB_CLASS      0x09
#define MAX_LISTED         32
#define DIR_BUFFER_SIZE    SIZE_1KB

#define USB_CORE          0
#define USB_HOST_MODE     1
#define USB_INVALID_MODE  0x10000

#define XHCI_BASE      0x0A600000
#define XHCI_PORTS     2
#define PORTSC_PP      BIT9
#define PORTSC_KEEP    0x4E00FFE9
#define PORT_POWER_US  20000

// S2MM006 of the USB-C port, as Ccic.efi reaches it
#define PDIC_I2C_INSTANCE     11
#define PDIC_I2C_ADDRESS      0x33
#define PDIC_I2C_KHZ          100
#define PDIC_I2C_STRETCH_US   500
#define PDIC_I2C_TIMEOUT_MS   500
#define PDIC_REG_HW_ID        0x00
#define PDIC_REG_FW_ID        0x01
#define PDIC_REG_CC_STATUS1   0x11
#define PDIC_REG_CC_STATUS2   0x12
#define PDIC_REG_PD_STATUS2   0x14
#define PDIC_REG_VBUS_STATUS  0x1C
#define PDIC_REG_CC_CTRL1     0x22
#define CC_STATUS1_ATTACH     BIT1
#define CC_STATUS2_VBUS_REQ   BIT2
#define CC_STATUS(Status1)  ((Status1) >> 4)
#define CC_PIN(Status2)     ((Status2) & 3)
#define CC_STATUS_SINK      1
#define CC_CTRL1_ROLE_MASK  0x0F
#define CC_CTRL1_DRP_TRY_SNK  (BIT1 | (3 << 2))

// S2MM006 port GPIOs (DT usbpd,otg_buck_en, otg_sw, vbus_discharging)
#define OTG_BUCK_EN_GPIO          108
#define OTG_SW_GPIO               107
#define VBUS_DISCHARGE_GPIO       174
#define OTG_STEP_US               1000
#define VBUS_DISCHARGE_US         120000
#define TLMM_INPUT_CONFIG(Gpio)   (0x20000000 | ((UINT32)(Gpio) << 4))
#define TLMM_OUTPUT_CONFIG(Gpio)  (TLMM_INPUT_CONFIG (Gpio) | BIT14)

// UsbConfigDxe of I610UEU2AZCI: its revision and RVAs
#define USB_CONFIG_REVISION   0x10005
#define USB_CONFIG_SIGNATURE  SIGNATURE_32 ('u', 's', 'b', 'c')
#define RVA_START_CONTROLLER  0x1538
#define RVA_CORES             0x14378
#define RVA_MAIN_DEV          0x14460
#define RVA_AUTO_ROLE         0x14844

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
  VOID                          *GetCoreBaseAddr;
  VOID                          *ConfigUsb;
  VOID                          *ResetUsb;
  VOID                          *Reserved20;
  VOID                          *GetSSUsbFnConfig;
  VOID                          *GetConnStatus;
  VOID                          *GetUsbHostConfig;
  VOID                          *IsHostSupported;
  VOID                          *Reserved48;
  QCOM_USB_CONFIG_CONTROLLER    StartController;
  QCOM_USB_CONFIG_CONTROLLER    StopController;
  VOID                          *EnterLpm;
  VOID                          *ExitLpm;
  VOID                          *ToggleControllerMode;
  VOID                          *GetCoreCount;
  VOID                          *GetSupportedMode;
  UINT32                        CoreNum;
  UINT32                        ModeType;
  BOOLEAN                       PortSimulated;
  VOID                          *GetVbusState;
  VOID                          *EnableVbus;
  VOID                          *PollSSPhyTraining;
  VOID                          *AdvanceSSCmplPattern;
};

typedef struct {
  UINT32    Field0;
  UINT32    ConnectState;
  UINT32    TypeC[6];
} USB_PORT;

typedef struct {
  UINT64                      Signature;
  EFI_HANDLE                  HostClientHandle;
  EFI_HANDLE                  PeripheralClientHandle;
  VOID                        *Core;
  USB_PORT                    *Port;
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
(EFIAPI *QCOM_TLMM_GPIO_IN)(
  IN  UINT32  Config,
  OUT UINT32  *Value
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
  QCOM_TLMM_GPIO_IN        GpioIn;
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
(EFIAPI *QCOM_I2C_READ)(
  IN  VOID              *Handle,
  IN  I2C_SLAVE_CONFIG  *Config,
  IN  UINT16            Offset,
  IN  UINT16            OffsetLength,
  OUT UINT8             *Buffer,
  IN  UINT16            Length,
  OUT UINT32            *Transferred,
  IN  UINT32            TimeoutMs
  );

typedef
UINT32
(EFIAPI *QCOM_I2C_WRITE)(
  IN  VOID              *Handle,
  IN  I2C_SLAVE_CONFIG  *Config,
  IN  UINT16            Offset,
  IN  UINT16            OffsetLength,
  IN  UINT8             *Buffer,
  IN  UINT16            Length,
  OUT UINT32            *Transferred,
  IN  UINT32            TimeoutMs
  );

typedef
UINT32
(EFIAPI *QCOM_I2C_CLOSE)(
  IN VOID  *Handle
  );

typedef struct {
  UINT64            Revision;
  QCOM_I2C_OPEN     Open;
  QCOM_I2C_READ     Read;
  QCOM_I2C_WRITE    Write;
  VOID              *Transfer;
  QCOM_I2C_CLOSE    Close;
} QCOM_I2C_PROTOCOL;

typedef enum {
  PartnerUnknown,
  PartnerNone,
  PartnerPowerSource,
  PartnerDevice
} PARTNER;

typedef struct {
  UINTN    Interfaces;
  UINTN    Hubs;
  UINTN    Storage;
  UINTN    Volumes;
} USB_SCAN;

STATIC EFI_GUID                          mUsbConfigGuid = QCOM_USB_CONFIG_PROTOCOL_GUID;
STATIC EFI_GUID                          mTlmmGuid      = QCOM_TLMM_PROTOCOL_GUID;
STATIC EFI_GUID                          mI2cGuid       = QCOM_I2C_PROTOCOL_GUID;
STATIC CONST CHAR8                       *mCcStatusNames[] = {
  "nothing", "sink", "source", "powered cable", "debug accessory", "audio accessory", "error", "disabled"
};
STATIC CONST CHAR8                       *mPartnerNames[] = {
  "unknown, S2MM006 does not answer", "nothing", "a power source", "a device requesting VBUS"
};
STATIC I2C_SLAVE_CONFIG                  mPdicConfig = { PDIC_I2C_KHZ, PDIC_I2C_ADDRESS, 0, PDIC_I2C_STRETCH_US, 0, 0 };
STATIC UINT64                            mStartMs;
STATIC EFI_FILE_PROTOCOL                 *mLogFile;
STATIC EFI_DEVICE_PATH_TO_TEXT_PROTOCOL  *mToText;
STATIC QCOM_USB_CONFIG_PROTOCOL          *mUsbConfig;
STATIC QCOM_TLMM_PROTOCOL                *mTlmm;
STATIC QCOM_I2C_PROTOCOL                 *mI2c;
STATIC VOID                              *mPdic;
STATIC USB_CONFIG_DEV                    *mCore;
STATIC BOOLEAN                           *mAutoRole;
STATIC BOOLEAN                           mUnlocked;
STATIC UINT32                            mSavedLockedMode;
STATIC BOOLEAN                           mVbusOn;
STATIC BOOLEAN                           mRoleChanged;
STATIC UINT8                             mSavedCcCtrl1;
STATIC BOOLEAN                           mNoHost;
STATIC BOOLEAN                           mForce;
STATIC BOOLEAN                           mKeep;
STATIC UINTN                             mWaitSeconds;
STATIC UINTN                             mReadMiB = DEFAULT_READ_MIB;

STATIC
UINT64
NowMs (
  VOID
  )
{
  UINT64  Count;
  UINT64  Frequency;

  __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (Count));
  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (Frequency));
  return (Frequency >= 1000) ? Count / (Frequency / 1000) : 0;
}

STATIC
VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR8    Line[512];
  CHAR16   Wide[512];
  UINTN    Size;

  Size = AsciiSPrint (Line, sizeof (Line), "%5lu ", NowMs () - mStartMs);
  VA_START (Marker, Format);
  Size += AsciiVSPrint (Line + Size, sizeof (Line) - Size, Format, Marker);
  VA_END (Marker);
  if (mLogFile != NULL) {
    mLogFile->Write (mLogFile, &Size, Line);
    mLogFile->Flush (mLogFile);
  }

  if ((gST->ConOut != NULL) && !EFI_ERROR (AsciiStrToUnicodeStrS (Line, Wide, ARRAY_SIZE (Wide)))) {
    gST->ConOut->OutputString (gST->ConOut, Wide);
  }
}

STATIC
VOID
OpenLog (
  IN EFI_LOADED_IMAGE_PROTOCOL  *Loaded
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;

  if (EFI_ERROR (gBS->HandleProtocol (Loaded->DeviceHandle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem)) ||
      EFI_ERROR (FileSystem->OpenVolume (FileSystem, &Root)))
  {
    return;
  }

  if (!EFI_ERROR (Root->Open (Root, &File, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0))) {
    File->Delete (File);
  }

  if (EFI_ERROR (Root->Open (Root, &mLogFile, LOG_FILE, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
    mLogFile = NULL;
  }

  Root->Close (Root);
}

STATIC
BOOLEAN
IsOption (
  IN CONST CHAR16  *Token,
  IN UINTN         Length,
  IN CONST CHAR16  *Name
  )
{
  return (Length == StrLen (Name)) && (StrnCmp (Token, Name, Length) == 0);
}

STATIC
BOOLEAN
IsValueOption (
  IN  CONST CHAR16  *Token,
  IN  UINTN         Length,
  IN  CONST CHAR16  *Name,
  OUT UINTN         *Value
  )
{
  UINTN  NameLength;

  NameLength = StrLen (Name);
  if ((Length <= NameLength) || (StrnCmp (Token, Name, NameLength) != 0)) {
    return FALSE;
  }

  *Value = StrDecimalToUintn (Token + NameLength);
  return TRUE;
}

STATIC
VOID
ParseOptions (
  IN EFI_LOADED_IMAGE_PROTOCOL  *Loaded
  )
{
  CHAR16  *Options;
  UINTN   Length;
  UINTN   Start;
  UINTN   End;

  if ((Loaded->LoadOptions == NULL) || (Loaded->LoadOptionsSize < sizeof (CHAR16))) {
    return;
  }

  Options = Loaded->LoadOptions;
  Length  = StrnLenS (Options, Loaded->LoadOptionsSize / sizeof (CHAR16));
  for (Start = 0; Start < Length; Start = End + 1) {
    for (End = Start; (End < Length) && (Options[End] != L' '); End++) {
    }

    if (IsOption (Options + Start, End - Start, L"nohost")) {
      mNoHost = TRUE;
    } else if (IsOption (Options + Start, End - Start, L"force")) {
      mForce = TRUE;
    } else if (IsOption (Options + Start, End - Start, L"keep")) {
      mKeep = TRUE;
    } else if (IsValueOption (Options + Start, End - Start, L"wait=", &mWaitSeconds)) {
      mWaitSeconds = MIN (mWaitSeconds, MAX_WAIT);
    } else {
      IsValueOption (Options + Start, End - Start, L"read=", &mReadMiB);
    }
  }
}

STATIC
VOID
FindUsbConfig (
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
  if (EFI_ERROR (Status)) {
    Log ("usbprobe: QcomUsbConfig: %r\n", Status);
    mUsbConfig = NULL;
    return;
  }

  Base = 0;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles))) {
    for (Index = 0; (Index < Count) && (Base == 0); Index++) {
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded)) &&
          ((UINTN)mUsbConfig >= (UINTN)Loaded->ImageBase) &&
          ((UINTN)mUsbConfig - (UINTN)Loaded->ImageBase < Loaded->ImageSize))
      {
        Base = (UINTN)Loaded->ImageBase;
      }
    }

    gBS->FreePool (Handles);
  }

  Log ("usbprobe: QcomUsbConfig %p, revision 0x%lx, UsbConfigDxe at 0x%lx\n", mUsbConfig, mUsbConfig->Revision, (UINT64)Base);
  if (Base == 0) {
    return;
  }

  Cores = (USB_CONFIG_DEV *)(Base + RVA_CORES);
  Main  = (USB_CONFIG_DEV *)(Base + RVA_MAIN_DEV);
  if ((mUsbConfig->Revision != USB_CONFIG_REVISION) ||
      ((UINTN)mUsbConfig->StartController != Base + RVA_START_CONTROLLER) ||
      (Cores->Signature != USB_CONFIG_SIGNATURE) || (Main->Signature != USB_CONFIG_SIGNATURE) ||
      ((mUsbConfig != &Main->UsbConfig) && (mUsbConfig != &Cores->UsbConfig)))
  {
    Log ("usbprobe: unknown UsbConfigDxe build, its core state stays untouched\n");
    return;
  }

  mCore     = Cores;
  mAutoRole = (BOOLEAN *)(Base + RVA_AUTO_ROLE);
}

STATIC
VOID
LogCore (
  IN CONST CHAR8  *When
  )
{
  if (mCore == NULL) {
    return;
  }

  Log (
    "usbprobe: %a: core mode 0x%x, locked %u (0x%x), auto role %u, simulated port %u, host handle %p, device handle %p\n",
    When,
    mCore->UsbConfig.ModeType,
    mCore->ModeLocked,
    mCore->LockedMode,
    *mAutoRole,
    mCore->UsbConfig.PortSimulated,
    mCore->HostClientHandle,
    mCore->PeripheralClientHandle
    );
}

STATIC
VOID
OpenPdic (
  VOID
  )
{
  UINT32  Status;

  if (EFI_ERROR (gBS->LocateProtocol (&mI2cGuid, NULL, (VOID **)&mI2c))) {
    Log ("usbprobe: no I2C protocol\n");
    mI2c = NULL;
    return;
  }

  Status = mI2c->Open (PDIC_I2C_INSTANCE, &mPdic);
  if (Status != 0) {
    Log ("usbprobe: I2C instance %u: error %u\n", PDIC_I2C_INSTANCE, Status);
    mPdic = NULL;
  }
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
  return (mPdic != NULL) &&
         (mI2c->Read (mPdic, &mPdicConfig, Register, sizeof (UINT16), Value, 1, &Transferred, PDIC_I2C_TIMEOUT_MS) == 0) &&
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
  return (mPdic != NULL) &&
         (mI2c->Write (mPdic, &mPdicConfig, Register, sizeof (UINT16), &Value, 1, &Transferred, PDIC_I2C_TIMEOUT_MS) == 0) &&
         (Transferred == 1);
}

STATIC
VOID
SetDualRole (
  VOID
  )
{
  UINT8  CcCtrl1;
  UINT8  NewCcCtrl1;

  if (!PdicRead (PDIC_REG_CC_CTRL1, &CcCtrl1)) {
    return;
  }

  NewCcCtrl1 = (CcCtrl1 & ~CC_CTRL1_ROLE_MASK) | CC_CTRL1_DRP_TRY_SNK;
  if (NewCcCtrl1 == CcCtrl1) {
    return;
  }

  mSavedCcCtrl1 = CcCtrl1;
  mRoleChanged  = PdicWrite (PDIC_REG_CC_CTRL1, NewCcCtrl1);
  PdicRead (PDIC_REG_CC_CTRL1, &NewCcCtrl1);
  Log ("usbprobe: S2MM006 CC_CTRL1 0x%02x -> 0x%02x (dual role, try sink): %u\n", CcCtrl1, NewCcCtrl1, mRoleChanged);
}

STATIC
VOID
RestoreRole (
  VOID
  )
{
  UINT8  CcCtrl1;

  if (!mRoleChanged) {
    return;
  }

  mRoleChanged = !PdicWrite (PDIC_REG_CC_CTRL1, mSavedCcCtrl1);
  PdicRead (PDIC_REG_CC_CTRL1, &CcCtrl1);
  Log ("usbprobe: S2MM006 CC_CTRL1 restored to 0x%02x\n", CcCtrl1);
}

STATIC
CONST CHAR8 *
CcStatusName (
  IN UINT8  Status1
  )
{
  return (CC_STATUS (Status1) < ARRAY_SIZE (mCcStatusNames)) ? mCcStatusNames[CC_STATUS (Status1)] : "unknown";
}

STATIC
VOID
LogPdic (
  IN CONST CHAR8  *When
  )
{
  UINT8  HwId;
  UINT8  FwId;
  UINT8  Status1;
  UINT8  Status2;
  UINT8  PdStatus2;
  UINT8  VbusStatus;
  UINT8  CcCtrl1;

  if (mPdic == NULL) {
    return;
  }

  if (!PdicRead (PDIC_REG_HW_ID, &HwId) || !PdicRead (PDIC_REG_FW_ID, &FwId) ||
      !PdicRead (PDIC_REG_CC_STATUS1, &Status1) || !PdicRead (PDIC_REG_CC_STATUS2, &Status2) ||
      !PdicRead (PDIC_REG_PD_STATUS2, &PdStatus2) || !PdicRead (PDIC_REG_VBUS_STATUS, &VbusStatus) ||
      !PdicRead (PDIC_REG_CC_CTRL1, &CcCtrl1))
  {
    Log ("usbprobe: %a: S2MM006 does not answer\n", When);
    return;
  }

  Log (
    "usbprobe: %a: S2MM006 hw 0x%02x fw 0x%02x: attached as %a (CC_STATUS1 0x%02x), CC pin %u, VBUS request %u (CC_STATUS2 0x%02x), PD_STATUS2 0x%02x, VBUS_STATUS 0x%02x, CC_CTRL1 0x%02x\n",
    When,
    HwId,
    FwId,
    ((Status1 & CC_STATUS1_ATTACH) != 0) ? CcStatusName (Status1) : "nothing",
    Status1,
    CC_PIN (Status2),
    (Status2 & CC_STATUS2_VBUS_REQ) != 0,
    Status2,
    PdStatus2,
    VbusStatus,
    CcCtrl1
    );
}

STATIC
PARTNER
ReadPartner (
  OUT UINT8  *Status1,
  OUT UINT8  *Status2
  )
{
  if (!PdicRead (PDIC_REG_CC_STATUS1, Status1) || !PdicRead (PDIC_REG_CC_STATUS2, Status2)) {
    return PartnerUnknown;
  }

  if (((*Status1 & CC_STATUS1_ATTACH) != 0) && (CC_STATUS (*Status1) == CC_STATUS_SINK)) {
    return PartnerPowerSource;
  }

  return ((*Status2 & CC_STATUS2_VBUS_REQ) != 0) ? PartnerDevice : PartnerNone;
}

STATIC
PARTNER
DetectPartner (
  VOID
  )
{
  PARTNER  Partner;
  UINT8    Status1;
  UINT8    Status2;
  UINTN    Last;
  UINT64   Start;
  UINT64   Timeout;

  Partner = ReadPartner (&Status1, &Status2);
  Start   = NowMs ();
  if (Partner == PartnerNone) {
    SetDualRole ();
    Start   = NowMs ();
    Timeout = ATTACH_TIMEOUT_MS + MultU64x32 (mWaitSeconds, 1000);
    Last    = MAX_UINTN;
    while ((Partner == PartnerNone) && (NowMs () - Start < Timeout)) {
      gBS->Stall (ATTACH_POLL_US);
      Partner = ReadPartner (&Status1, &Status2);
      if ((Status1 | (Status2 << 8)) != Last) {
        Last = Status1 | (Status2 << 8);
        Log ("usbprobe: CC_STATUS1 0x%02x, CC_STATUS2 0x%02x\n", Status1, Status2);
      }

      if ((Status1 & CC_STATUS1_ATTACH) != 0) {
        Timeout = MAX (Timeout, ATTACH_SETTLE_MS);
      }
    }
  }

  Log ("usbprobe: partner: %a, after %lu ms\n", mPartnerNames[Partner], NowMs () - Start);
  return Partner;
}

STATIC
UINT32
GpioLevel (
  IN UINT32  Gpio
  )
{
  UINT32  Value;

  Value = MAX_UINT32;
  if (EFI_ERROR (mTlmm->GpioIn (TLMM_INPUT_CONFIG (Gpio), &Value))) {
    return MAX_UINT32;
  }

  return Value;
}

STATIC
EFI_STATUS
SetGpio (
  IN UINT32  Gpio,
  IN UINT32  Value
  )
{
  EFI_STATUS  Status;

  Status = mTlmm->ConfigGpio (TLMM_OUTPUT_CONFIG (Gpio), 1);
  if (!EFI_ERROR (Status)) {
    Status = mTlmm->GpioOut (TLMM_OUTPUT_CONFIG (Gpio), Value);
  }

  Log ("usbprobe: GPIO %u = %u: %r\n", Gpio, Value, Status);
  return Status;
}

STATIC
VOID
LogOtgGpios (
  IN CONST CHAR8  *When
  )
{
  if (mTlmm == NULL) {
    return;
  }

  Log (
    "usbprobe: %a: GPIO buck %u, switch %u, discharge %u\n",
    When,
    GpioLevel (OTG_BUCK_EN_GPIO),
    GpioLevel (OTG_SW_GPIO),
    GpioLevel (VBUS_DISCHARGE_GPIO)
    );
}

STATIC
VOID
EnableOtgVbus (
  VOID
  )
{
  if (mTlmm == NULL) {
    Log ("usbprobe: no TLMM protocol, no VBUS\n");
    return;
  }

  mVbusOn = TRUE;
  if (!EFI_ERROR (SetGpio (VBUS_DISCHARGE_GPIO, 1)) && !EFI_ERROR (SetGpio (OTG_BUCK_EN_GPIO, 1))) {
    gBS->Stall (OTG_STEP_US);
    SetGpio (OTG_SW_GPIO, 1);
  }

  LogOtgGpios ("VBUS on");
}

STATIC
VOID
DisableOtgVbus (
  VOID
  )
{
  SetGpio (OTG_BUCK_EN_GPIO, 0);
  gBS->Stall (OTG_STEP_US);
  SetGpio (OTG_SW_GPIO, 0);
  gBS->Stall (OTG_STEP_US);
  SetGpio (VBUS_DISCHARGE_GPIO, 0);
  gBS->Stall (VBUS_DISCHARGE_US);
  SetGpio (VBUS_DISCHARGE_GPIO, 1);
  mVbusOn = FALSE;
  LogOtgGpios ("VBUS off");
}

STATIC
volatile UINT32 *
PortSc (
  IN UINTN  Port
  )
{
  UINTN  Operational;

  Operational = XHCI_BASE + (*(volatile UINT32 *)(UINTN)XHCI_BASE & 0xFF);
  return (volatile UINT32 *)(Operational + 0x400 + 0x10 * Port);
}

STATIC
BOOLEAN
IsHostRunning (
  VOID
  )
{
  return (mCore != NULL) && (mCore->UsbConfig.ModeType == USB_HOST_MODE);
}

STATIC
VOID
LogXhciRegisters (
  IN CONST CHAR8  *When
  )
{
  UINTN  Operational;

  if (!IsHostRunning ()) {
    return;
  }

  Operational = XHCI_BASE + (*(volatile UINT32 *)(UINTN)XHCI_BASE & 0xFF);
  Log (
    "usbprobe: %a: xHCI HCCPARAMS1 0x%08x, USBCMD 0x%08x, USBSTS 0x%08x, PORTSC 0x%08x 0x%08x\n",
    When,
    *(volatile UINT32 *)(UINTN)(XHCI_BASE + 0x10),
    *(volatile UINT32 *)Operational,
    *(volatile UINT32 *)(Operational + 4),
    *PortSc (0),
    *PortSc (1)
    );
}

STATIC
VOID
PowerXhciPorts (
  VOID
  )
{
  UINTN   Port;
  UINT32  Value;

  for (Port = 0; Port < XHCI_PORTS; Port++) {
    Value = *PortSc (Port);
    if ((Value & PORTSC_PP) == 0) {
      *PortSc (Port) = (Value & PORTSC_KEEP) | PORTSC_PP;
      Log ("usbprobe: port %lu powered: PORTSC 0x%08x -> 0x%08x\n", (UINT64)Port, Value, *PortSc (Port));
    }
  }

  gBS->Stall (PORT_POWER_US);
}

STATIC
BOOLEAN
IsUsbPath (
  IN EFI_DEVICE_PATH_PROTOCOL  *Path
  )
{
  for ( ; !IsDevicePathEnd (Path); Path = NextDevicePathNode (Path)) {
    if ((DevicePathType (Path) == MESSAGING_DEVICE_PATH) &&
        ((DevicePathSubType (Path) == MSG_USB_DP) || (DevicePathSubType (Path) == MSG_USB_CLASS_DP) ||
         (DevicePathSubType (Path) == MSG_USB_WWID_DP)))
    {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_DEVICE_PATH_PROTOCOL *
HandlePath (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Path))) {
    return NULL;
  }

  return Path;
}

STATIC
BOOLEAN
IsUsbHandle (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;

  Path = HandlePath (Handle);
  return (Path != NULL) && IsUsbPath (Path);
}

STATIC
VOID
LogPath (
  IN CONST CHAR8  *Prefix,
  IN EFI_HANDLE   Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;
  CHAR16                    *Text;

  Path = HandlePath (Handle);
  Text = ((mToText != NULL) && (Path != NULL)) ? mToText->ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
  Log ("usbprobe: %a %p %s\n", Prefix, Handle, (Text != NULL) ? Text : L"(no path)");
  if (Text != NULL) {
    gBS->FreePool (Text);
  }
}

STATIC
UINTN
CountHandles (
  IN EFI_GUID  *Protocol,
  IN BOOLEAN   UsbOnly
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;
  UINTN       Found;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles))) {
    return 0;
  }

  Found = 0;
  for (Index = 0; Index < Count; Index++) {
    if (!UsbOnly || IsUsbHandle (Handles[Index])) {
      Found++;
    }
  }

  gBS->FreePool (Handles);
  return Found;
}

STATIC
VOID
LogHostControllers (
  VOID
  )
{
  EFI_HANDLE            *Handles;
  UINTN                 Count;
  UINTN                 Index;
  EFI_USB2_HC_PROTOCOL  *Hc;
  EFI_USB_HC_STATE      State;
  EFI_USB_PORT_STATUS   PortStatus;
  UINT8                 MaxSpeed;
  UINT8                 Ports;
  UINT8                 Is64Bit;
  UINT8                 Port;
  EFI_STATUS            Status;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsb2HcProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiUsb2HcProtocolGuid, (VOID **)&Hc))) {
      continue;
    }

    LogPath ("host controller", Handles[Index]);
    Ports  = 0;
    Status = Hc->GetCapability (Hc, &MaxSpeed, &Ports, &Is64Bit);
    if (EFI_ERROR (Hc->GetState (Hc, &State))) {
      State = EfiUsbHcStateMaximum;
    }

    Log ("usbprobe:   capability %r: max speed %u, %u ports, state %u\n", Status, MaxSpeed, Ports, State);
    for (Port = 0; Port < Ports; Port++) {
      ZeroMem (&PortStatus, sizeof (PortStatus));
      Status = Hc->GetRootHubPortStatus (Hc, Port, &PortStatus);
      Log (
        "usbprobe:   port %u %r: status 0x%04x, change 0x%04x\n",
        Port,
        Status,
        PortStatus.PortStatus,
        PortStatus.PortChangeStatus
        );
    }
  }

  gBS->FreePool (Handles);
}

STATIC
VOID
LogUsbDevices (
  VOID
  )
{
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  EFI_USB_IO_PROTOCOL           *UsbIo;
  EFI_USB_DEVICE_DESCRIPTOR     Device;
  EFI_USB_INTERFACE_DESCRIPTOR  Interface;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo))) {
      continue;
    }

    LogPath ("usb device", Handles[Index]);
    ZeroMem (&Device, sizeof (Device));
    ZeroMem (&Interface, sizeof (Interface));
    UsbIo->UsbGetDeviceDescriptor (UsbIo, &Device);
    UsbIo->UsbGetInterfaceDescriptor (UsbIo, &Interface);
    Log (
      "usbprobe:   %04x:%04x, usb %x, device class %u, interface class %u/%u/%u\n",
      Device.IdVendor,
      Device.IdProduct,
      Device.BcdUSB,
      Device.DeviceClass,
      Interface.InterfaceClass,
      Interface.InterfaceSubClass,
      Interface.InterfaceProtocol
      );
  }

  gBS->FreePool (Handles);
}

STATIC
VOID
LogUsbDisks (
  VOID
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_BLOCK_IO_MEDIA     *Media;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (!IsUsbHandle (Handles[Index]) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)))
    {
      continue;
    }

    LogPath ("usb disk", Handles[Index]);
    Media = BlockIo->Media;
    Log (
      "usbprobe:   media %u, removable %u, present %u, partition %u, read-only %u, %u-byte blocks, last 0x%lx\n",
      Media->MediaId,
      Media->RemovableMedia,
      Media->MediaPresent,
      Media->LogicalPartition,
      Media->ReadOnly,
      Media->BlockSize,
      Media->LastBlock
      );
  }

  gBS->FreePool (Handles);
}

STATIC
VOID
ListVolume (
  IN EFI_HANDLE  Handle
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_SYSTEM_INFO             *FsInfo;
  EFI_FILE_INFO                    *Info;
  UINTN                            Size;
  UINTN                            Listed;
  EFI_STATUS                       Status;

  Status = gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem);
  if (!EFI_ERROR (Status)) {
    Status = FileSystem->OpenVolume (FileSystem, &Root);
  }

  if (EFI_ERROR (Status)) {
    Log ("usbprobe:   open volume: %r\n", Status);
    return;
  }

  if (!EFI_ERROR (gBS->AllocatePool (EfiLoaderData, DIR_BUFFER_SIZE, (VOID **)&Info))) {
    FsInfo = (EFI_FILE_SYSTEM_INFO *)Info;
    Size   = DIR_BUFFER_SIZE;
    Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &Size, FsInfo);
    if (EFI_ERROR (Status)) {
      Log ("usbprobe:   volume info: %r\n", Status);
    } else {
      Log (
        "usbprobe:   label \"%s\", %lu bytes, %lu free\n",
        FsInfo->VolumeLabel,
        FsInfo->VolumeSize,
        FsInfo->FreeSpace
        );
    }

    for (Listed = 0; Listed < MAX_LISTED; Listed++) {
      Size   = DIR_BUFFER_SIZE;
      Status = Root->Read (Root, &Size, Info);
      if (EFI_ERROR (Status) || (Size == 0)) {
        break;
      }

      Log (
        "usbprobe:   %s%a, %lu bytes\n",
        Info->FileName,
        ((Info->Attribute & EFI_FILE_DIRECTORY) != 0) ? "/" : "",
        Info->FileSize
        );
    }

    if (EFI_ERROR (Status)) {
      Log ("usbprobe:   read directory: %r\n", Status);
    }

    gBS->FreePool (Info);
  }

  Root->Close (Root);
}

STATIC
VOID
LogUsbVolumes (
  VOID
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if (IsUsbHandle (Handles[Index])) {
      LogPath ("usb volume", Handles[Index]);
      ListVolume (Handles[Index]);
    }
  }

  gBS->FreePool (Handles);
}

STATIC
VOID
LogState (
  IN CONST CHAR8  *When
  )
{
  LogCore (When);
  LogPdic (When);
  LogOtgGpios (When);
  LogXhciRegisters (When);
  Log (
    "usbprobe: %a: %lu UsbConfig, %lu PciIo, %lu USB2 HC, %lu USB devices, %lu block devices (%lu USB), %lu volumes (%lu USB)\n",
    When,
    (UINT64)CountHandles (&mUsbConfigGuid, FALSE),
    (UINT64)CountHandles (&gEfiPciIoProtocolGuid, FALSE),
    (UINT64)CountHandles (&gEfiUsb2HcProtocolGuid, FALSE),
    (UINT64)CountHandles (&gEfiUsbIoProtocolGuid, FALSE),
    (UINT64)CountHandles (&gEfiBlockIoProtocolGuid, FALSE),
    (UINT64)CountHandles (&gEfiBlockIoProtocolGuid, TRUE),
    (UINT64)CountHandles (&gEfiSimpleFileSystemProtocolGuid, FALSE),
    (UINT64)CountHandles (&gEfiSimpleFileSystemProtocolGuid, TRUE)
    );
  LogHostControllers ();
  LogUsbDevices ();
  LogUsbDisks ();
  LogUsbVolumes ();
}

STATIC
VOID
ConnectUsb (
  IN EFI_GUID  *Protocol
  )
{
  EFI_HANDLE  *Handles;
  UINTN       Count;
  UINTN       Index;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles))) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    if ((Protocol == &gEfiUsbIoProtocolGuid) || IsUsbHandle (Handles[Index])) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }
  }

  gBS->FreePool (Handles);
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

  ZeroMem (Scan, sizeof (*Scan));
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Count, &Handles))) {
    for (Index = 0; Index < Count; Index++) {
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiUsbIoProtocolGuid, (VOID **)&UsbIo)) ||
          EFI_ERROR (UsbIo->UsbGetInterfaceDescriptor (UsbIo, &Interface)))
      {
        continue;
      }

      Scan->Interfaces++;
      if (Interface.InterfaceClass == USB_HUB_CLASS) {
        Scan->Hubs++;
      } else if (Interface.InterfaceClass == USB_MASS_STORE_CLASS) {
        Scan->Storage++;
      }
    }

    gBS->FreePool (Handles);
  }

  Scan->Volumes = CountHandles (&gEfiSimpleFileSystemProtocolGuid, TRUE);
}

STATIC
VOID
WaitForUsbVolume (
  VOID
  )
{
  USB_SCAN  Scan;
  USB_SCAN  Last;
  UINT64    Start;
  UINT64    Changed;
  UINT64    Timeout;

  ZeroMem (&Last, sizeof (Last));
  Start   = NowMs ();
  Changed = Start;
  Timeout = USB_TIMEOUT_MS + MultU64x32 (mWaitSeconds, 1000);
  for ( ; ; ) {
    gBS->Stall (USB_POLL_US);
    ScanUsb (&Scan);
    if (CompareMem (&Scan, &Last, sizeof (Scan)) != 0) {
      Log (
        "usbprobe: %lu USB interfaces (%lu hubs, %lu storage), %lu USB volumes\n",
        (UINT64)Scan.Interfaces,
        (UINT64)Scan.Hubs,
        (UINT64)Scan.Storage,
        (UINT64)Scan.Volumes
        );
      ConnectUsb (&gEfiUsbIoProtocolGuid);
      ConnectUsb (&gEfiBlockIoProtocolGuid);
      Last    = Scan;
      Changed = NowMs ();
    }

    if (Scan.Volumes > 0) {
      return;
    }

    if ((Scan.Storage == 0) && (Scan.Interfaces > Scan.Hubs) && (NowMs () - Changed >= USB_SETTLE_MS)) {
      Log ("usbprobe: no USB storage\n");
      return;
    }

    if (NowMs () - Start >= Timeout) {
      Log ("usbprobe: no USB volume in %lu ms\n", Timeout);
      return;
    }
  }
}

STATIC
EFI_BLOCK_IO_PROTOCOL *
FindUsbDisk (
  VOID
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_BLOCK_IO_PROTOCOL  *Found;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  Found = NULL;
  for (Index = 0; (Index < Count) && (Found == NULL); Index++) {
    if (IsUsbHandle (Handles[Index]) &&
        !EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo)) &&
        !BlockIo->Media->LogicalPartition && BlockIo->Media->MediaPresent)
    {
      Found = BlockIo;
    }
  }

  gBS->FreePool (Handles);
  return Found;
}

STATIC
VOID
MeasureReadSpeed (
  VOID
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_BLOCK_IO_MEDIA     *Media;
  EFI_PHYSICAL_ADDRESS   Buffer;
  UINT64                 Bytes;
  UINT64                 Done;
  UINTN                  Chunk;
  UINT64                 Start;
  UINT64                 Elapsed;
  EFI_STATUS             Status;

  BlockIo = FindUsbDisk ();
  if ((mReadMiB == 0) || (BlockIo == NULL)) {
    return;
  }

  Media = BlockIo->Media;
  Bytes = MIN (MultU64x32 (mReadMiB, SIZE_1MB), MultU64x32 (Media->LastBlock + 1, Media->BlockSize));
  if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, EFI_SIZE_TO_PAGES (READ_CHUNK), &Buffer))) {
    return;
  }

  Done   = 0;
  Status = EFI_SUCCESS;
  Start  = NowMs ();
  while (Done < Bytes) {
    Chunk  = (UINTN)MIN (READ_CHUNK, Bytes - Done);
    Status = BlockIo->ReadBlocks (BlockIo, Media->MediaId, DivU64x32 (Done, Media->BlockSize), Chunk, (VOID *)(UINTN)Buffer);
    if (EFI_ERROR (Status)) {
      break;
    }

    Done += Chunk;
  }

  Elapsed = NowMs () - Start;
  gBS->FreePages (Buffer, EFI_SIZE_TO_PAGES (READ_CHUNK));
  Log (
    "usbprobe: read %lu KiB in %lu ms (%r): %lu KiB/s\n",
    Done / SIZE_1KB,
    Elapsed,
    Status,
    (Elapsed > 0) ? Done / SIZE_1KB * 1000 / Elapsed : 0
    );
}

STATIC
EFI_STATUS
StartHost (
  VOID
  )
{
  EFI_STATUS  Status;

  if ((mCore != NULL) && mCore->ModeLocked && (mCore->LockedMode != USB_HOST_MODE)) {
    mSavedLockedMode  = mCore->LockedMode;
    mCore->ModeLocked = FALSE;
    mUnlocked         = TRUE;
    Log ("usbprobe: core was locked to mode 0x%x, unlocked\n", mSavedLockedMode);
  }

  Status = mUsbConfig->StartController (mUsbConfig, USB_CORE, USB_HOST_MODE);
  Log ("usbprobe: start host controller: %r\n", Status);
  if (!EFI_ERROR (Status) && IsHostRunning ()) {
    PowerXhciPorts ();
  }

  return Status;
}

STATIC
VOID
StopHost (
  IN UINT32  OriginalMode
  )
{
  Log ("usbprobe: stop host controller: %r\n", mUsbConfig->StopController (mUsbConfig, USB_CORE, USB_HOST_MODE));
  if (mUnlocked) {
    mCore->LockedMode = mSavedLockedMode;
    mCore->ModeLocked = TRUE;
  }

  if ((OriginalMode != USB_INVALID_MODE) && (OriginalMode != USB_HOST_MODE)) {
    Log (
      "usbprobe: restart controller in mode 0x%x: %r\n",
      OriginalMode,
      mUsbConfig->StartController (mUsbConfig, USB_CORE, OriginalMode)
      );
  }
}

STATIC
VOID
ProbeUsbHost (
  VOID
  )
{
  UINT32  OriginalMode;

  OriginalMode = (mCore != NULL) ? mCore->UsbConfig.ModeType : USB_INVALID_MODE;
  EnableOtgVbus ();
  if (!EFI_ERROR (StartHost ())) {
    LogXhciRegisters ("started");
    WaitForUsbVolume ();
    MeasureReadSpeed ();
  }

  LogState ("after");
  if (mKeep) {
    return;
  }

  StopHost (OriginalMode);
  if (mVbusOn) {
    DisableOtgVbus ();
  }

  LogCore ("end");
}

EFI_STATUS
EFIAPI
UsbProbeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Loaded;
  PARTNER                    Partner;

  mStartMs = NowMs ();
  if (!EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded))) {
    OpenLog (Loaded);
    ParseOptions (Loaded);
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiDevicePathToTextProtocolGuid, NULL, (VOID **)&mToText))) {
    mToText = NULL;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&mTlmmGuid, NULL, (VOID **)&mTlmm))) {
    mTlmm = NULL;
  }

  Log (
    "usbprobe: %s 0x%x, wait %lu s, read %lu MiB, host %u, force %u, keep %u\n",
    gST->FirmwareVendor,
    gST->FirmwareRevision,
    (UINT64)mWaitSeconds,
    (UINT64)mReadMiB,
    !mNoHost,
    mForce,
    mKeep
    );
  FindUsbConfig ();
  OpenPdic ();
  LogState ("before");
  if (!mNoHost && (mUsbConfig != NULL)) {
    Partner = DetectPartner ();
    if ((Partner == PartnerDevice) || (mForce && (Partner == PartnerNone))) {
      ProbeUsbHost ();
    }

    if (!mKeep || !mVbusOn) {
      RestoreRole ();
    }

    LogPdic ("end");
  }

  if (mPdic != NULL) {
    mI2c->Close (mPdic);
  }

  Log ("usbprobe: done\n");
  if (mLogFile != NULL) {
    mLogFile->Close (mLogFile);
  }

  return EFI_SUCCESS;
}
