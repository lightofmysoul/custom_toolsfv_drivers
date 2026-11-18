#ifndef XR_BOOT_H_
#define XR_BOOT_H_

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Guid/EventGroup.h>
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadFile2.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define RAM_PARTITION_PROTOCOL_GUID \
  { 0x5172FFB5, 0x4253, 0x7D51, { 0xC6, 0x41, 0xA7, 0x01, 0xF9, 0x73, 0x10, 0x3C } }

#define QSEECOM_PROTOCOL_GUID \
  { 0xA74862CE, 0x680F, 0x4FE1, { 0xA3, 0x11, 0xDF, 0x41, 0xF4, 0x03, 0x03, 0x91 } }

#define VERIFIED_BOOT_PROTOCOL_GUID \
  { 0x8E5EFF91, 0x21B6, 0x47D3, { 0xAF, 0x2B, 0xC1, 0x5A, 0x01, 0xE0, 0x20, 0xEC } }

#define FDT_TABLE_GUID \
  { 0xB1B621D5, 0xF19C, 0x41A5, { 0x83, 0x0B, 0xD9, 0x15, 0x2C, 0x69, 0xAA, 0xE0 } }

#define LINUX_INITRD_MEDIA_GUID \
  { 0x5568E427, 0x68FC, 0x4F3D, { 0xAC, 0x74, 0xCA, 0x55, 0x52, 0x31, 0xCC, 0x68 } }

#define QCOM_TOKEN_SPACE_GUID \
  { 0x882F8C2B, 0x9646, 0x435F, { 0x8D, 0xE5, 0xF2, 0x08, 0xFF, 0x80, 0xC1, 0xBD } }

#define CHIP_INFO_PROTOCOL_GUID \
  { 0xB0760469, 0x970C, 0x487A, { 0xA4, 0xB5, 0x28, 0xDB, 0x7B, 0x45, 0xCE, 0xF1 } }

#define PLATFORM_INFO_PROTOCOL_GUID \
  { 0x157A5C45, 0x21B2, 0x43C5, { 0xBA, 0x7C, 0x82, 0x2F, 0xEE, 0x5F, 0xE5, 0x99 } }

#define SMEM_PROTOCOL_GUID \
  { 0xF4E5C7D0, 0xD239, 0x47CB, { 0xAA, 0xCD, 0x7F, 0x66, 0xEF, 0x76, 0x32, 0x38 } }

#define SCM_PROTOCOL_GUID \
  { 0x77ED108D, 0x8524, 0x4B8B, { 0x9D, 0x2E, 0x34, 0x98, 0x7A, 0xEC, 0xB9, 0xC1 } }

#define SEC_CCIC_PROTOCOL_GUID \
  { 0xBFAB1BE9, 0x653F, 0x4624, { 0xAE, 0x2D, 0x7B, 0x7F, 0x00, 0xCC, 0x91, 0xF3 } }

#define DDR_INFO_PROTOCOL_GUID \
  { 0x1A7C0EB8, 0x5646, 0x45F7, { 0xAB, 0x20, 0xEA, 0xE5, 0xDA, 0x46, 0x40, 0xA2 } }

#define FDT_MAGIC           0xD00DFEED
#define KM_DIGEST_SIZE      32
#define SHA256_DIGEST_SIZE  32
#define FONT_GLYPHS         95
#define FONT_WIDTH          8
#define FONT_HEIGHT         19
#define MAX_HYP_OVERLAYS    4

typedef struct {
  UINT32    SecurityPatch;
  UINT8     RotDigest[KM_DIGEST_SIZE];
  UINT8     KeyDigest[KM_DIGEST_SIZE];
  UINT8     Vbh[KM_DIGEST_SIZE];
  UINT32    OsVersion;
  UINT32    OsPatchLevel;
  UINT32    VendorPatchLevel;
} KM_ROOT;

typedef struct {
  UINT32    State[8];
  UINT64    Length;
  UINT8     Buffer[64];
  UINTN     Used;
} SHA256_CONTEXT;

typedef struct {
  UINT64    Base;
  UINT64    AvailableLength;
} RAM_PARTITION_ENTRY;

typedef struct {
  UINT32    ChipId;
  UINT32    ChipVersion;
  UINT32    PlatformType;
  UINT32    Revision;
} BOARD_INFO;

typedef struct {
  CONST VOID    *Data;
  UINTN         Size;
} HYP_OVERLAY;

typedef struct _QSEECOM_PROTOCOL QSEECOM_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *QSEECOM_START_APP)(
  IN  QSEECOM_PROTOCOL  *This,
  IN  CHAR8             *AppName,
  OUT UINT32            *AppId
  );

typedef
EFI_STATUS
(EFIAPI *QSEECOM_SEND_CMD)(
  IN  QSEECOM_PROTOCOL  *This,
  IN  UINT32            AppId,
  IN  UINT8             *Request,
  IN  UINT32            RequestSize,
  OUT UINT8             *Response,
  IN  UINT32            ResponseSize
  );

struct _QSEECOM_PROTOCOL {
  UINT64               Revision;
  QSEECOM_START_APP    StartApp;
  VOID                 *ShutdownApp;
  QSEECOM_SEND_CMD     SendCmd;
};

typedef struct _VERIFIED_BOOT_PROTOCOL VERIFIED_BOOT_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *VERIFIED_BOOT_SEND_MILESTONE)(
  IN VERIFIED_BOOT_PROTOCOL  *This
  );

typedef
EFI_STATUS
(EFIAPI *VERIFIED_BOOT_IS_KEYMASTER_ENABLED)(
  IN  VERIFIED_BOOT_PROTOCOL  *This,
  OUT BOOLEAN                 *Enabled
  );

struct _VERIFIED_BOOT_PROTOCOL {
  UINT64                                Revision;
  VOID                                  *RwDeviceState;
  VOID                                  *DeviceInit;
  VOID                                  *SendRot;
  VERIFIED_BOOT_SEND_MILESTONE          SendMilestone;
  VOID                                  *VerifyImage;
  VOID                                  *DeviceResetState;
  VOID                                  *IsDeviceSecure;
  VOID                                  *GetBootState;
  VOID                                  *GetCertFingerPrint;
  VERIFIED_BOOT_IS_KEYMASTER_ENABLED    IsKeymasterEnabled;
};

VOID
InitializeLog (
  VOID
  );

VOID
EFIAPI
Log (
  IN CONST CHAR8  *Format,
  ...
  );

VOID
StartFileLog (
  VOID
  );

VOID
StopFileLog (
  VOID
  );

VOID
LogMemoryMap (
  VOID
  );

EFI_STATUS
OpenHandleFileSystem (
  IN  EFI_HANDLE         Handle,
  IN  CONST CHAR16       *Label OPTIONAL,
  OUT EFI_FILE_PROTOCOL  **Root
  );

EFI_STATUS
OpenFileSystem (
  IN  CONST CHAR16       *Partition OPTIONAL,
  IN  CONST CHAR16       *Label OPTIONAL,
  OUT EFI_HANDLE         *Device OPTIONAL,
  OUT EFI_FILE_PROTOCOL  **Root
  );

#ifdef XRBOOT_USB

EFI_STATUS
OpenUsbFileSystem (
  IN  CONST CHAR16       *Label,
  OUT EFI_HANDLE         *Device,
  OUT EFI_FILE_PROTOCOL  **Root
  );

VOID
StopUsb (
  VOID
  );

#else

STATIC inline
EFI_STATUS
OpenUsbFileSystem (
  IN  CONST CHAR16       *Label,
  OUT EFI_HANDLE         *Device,
  OUT EFI_FILE_PROTOCOL  **Root
  )
{
  return EFI_UNSUPPORTED;
}

STATIC inline
VOID
StopUsb (
  VOID
  )
{
}

#endif

EFI_STATUS
ReadFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Buffer,
  OUT UINTN              *Size
  );

EFI_STATUS
Unpack (
  IN  CONST UINT8  *Data,
  IN  UINTN        Size,
  OUT UINT8        **Buffer,
  OUT UINT32       *UnpackedSize
  );

VOID
UpdateBootServicesCrc (
  VOID
  );

VOID
StartRamMemoryMap (
  IN RAM_PARTITION_ENTRY  *Partitions,
  IN UINT32               Count
  );

VOID
StopRamMemoryMap (
  VOID
  );

VOID
UninstallGop (
  VOID
  );

VOID
ReinstallGop (
  VOID
  );

EFI_STATUS
GetRamPartitions (
  OUT RAM_PARTITION_ENTRY  **Partitions,
  OUT UINT32               *Count
  );

UINT64
GetMilliseconds (
  VOID
  );

EFI_STATUS
GetBoardInfo (
  OUT BOARD_INFO  *Board
  );

EFI_STATUS
GetHypervisorOverlays (
  OUT HYP_OVERLAY  Overlays[MAX_HYP_OVERLAYS],
  OUT UINTN        *Count
  );

BOOLEAN
RootOfTrustSent (
  VOID
  );

EFI_STATUS
SetRootOfTrust (
  IN KM_ROOT  *Root
  );

VOID
Sha256Init (
  OUT SHA256_CONTEXT  *Context
  );

VOID
Sha256Update (
  IN OUT SHA256_CONTEXT  *Context,
  IN     CONST VOID      *Data,
  IN     UINTN           Size
  );

VOID
Sha256Final (
  IN OUT SHA256_CONTEXT  *Context,
  OUT    UINT8           Digest[SHA256_DIGEST_SIZE]
  );

EFI_STATUS
OpenPartition (
  IN  CONST CHAR16           *Label,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo
  );

EFI_STATUS
ReadVerifiedBootRoot (
  OUT KM_ROOT  *Root
  );

EFI_STATUS
ReadBootOsVersion (
  OUT UINT32  *OsVersion
  );

EFI_STATUS
ReadKernelImage (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Kernel,
  OUT UINTN              *KernelSize,
  OUT UINTN              *PackedSize
  );

EFI_STATUS
ReadDtb (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  );

EFI_STATUS
LoadDeviceTree (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Path,
  OUT UINT8              **Dtb,
  OUT UINTN              *DtbSize
  );

EFI_STATUS
FixupDeviceTree (
  IN OUT VOID   *Fdt,
  IN OUT UINTN  *BufferSize
  );

EFI_STATUS
CreateBoardDeviceTree (
  OUT UINT8  **Dtb,
  OUT UINTN  *DtbSize
  );

EFI_STATUS
CheckTree (
  IN UINT8  *Blob
  );

EFI_STATUS
ApplyOverlays (
  IN  UINT8    *Base,
  IN  UINT8    **Overlays,
  IN  UINTN    Count,
  IN  UINTN    ExtraSpace,
  IN  BOOLEAN  SkipUnresolved,
  OUT UINT8    **Fdt,
  OUT UINTN    *BufferSize
  );

EFI_STATUS
BootLinux (
  IN EFI_HANDLE                ImageHandle,
  IN UINT8                     *Kernel,
  IN UINTN                     KernelSize,
  IN EFI_DEVICE_PATH_PROTOCOL  *FilePath OPTIONAL,
  IN UINT8                     *Dtb,
  IN UINT8                     *Initrd OPTIONAL,
  IN UINTN                     InitrdSize,
  IN CHAR8                     *CommandLine OPTIONAL,
  IN KM_ROOT                   *KmRoot OPTIONAL
  );

BOOLEAN
QuotesClosed (
  IN CONST CHAR8  *Text
  );

EFI_STATUS
AddPanelOptions (
  IN OUT CHAR8  *CommandLine,
  IN     UINTN  Size
  );

EFI_STATUS
AddBoardOptions (
  IN OUT CHAR8  *CommandLine,
  IN     UINTN  Size
  );

EFI_STATUS
AddKeyMintOptions (
  IN OUT CHAR8          *CommandLine,
  IN     UINTN          Size,
  IN     CONST KM_ROOT  *Root OPTIONAL
  );

INT32
AddUhRegions (
  IN OUT VOID  *Fdt
  );

VOID
UpdateSplashRegion (
  IN OUT VOID  *Fdt
  );

VOID
AddDdrDeviceType (
  IN OUT VOID  *Fdt
  );

EFI_STATUS
RunBootManager (
  IN EFI_HANDLE  ImageHandle
  );

BOOLEAN
MenuKeysHeld (
  VOID
  );

EFI_STATUS
RunMenu (
  IN  CONST CHAR8  **Items,
  IN  UINTN        Count,
  IN  UINTN        Selected,
  IN  BOOLEAN      TimesOut,
  OUT UINTN        *Choice
  );

extern CONST UINT8  gFont[FONT_GLYPHS][FONT_HEIGHT];

#endif
