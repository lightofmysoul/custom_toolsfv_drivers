#ifndef LINUX_BOOT_H_
#define LINUX_BOOT_H_

#include <Uefi.h>
#include <Uefi/UefiGpt.h>
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <IndustryStandard/PeImage.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadFile2.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextInEx.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define PARTITION_RECORD_GUID \
  { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } }

#define QCOM_TOKEN_SPACE_GUID \
  { 0x882F8C2B, 0x9646, 0x435F, { 0x8D, 0xE5, 0xF2, 0x08, 0xFF, 0x80, 0xC1, 0xBD } }

#define RAM_PARTITION_PROTOCOL_GUID \
  { 0x5172FFB5, 0x4253, 0x7D51, { 0xC6, 0x41, 0xA7, 0x01, 0xF9, 0x73, 0x10, 0x3C } }

#define QCOM_SCM_PROTOCOL_GUID \
  { 0x77ED108D, 0x8524, 0x4B8B, { 0x9D, 0x2E, 0x34, 0x98, 0x7A, 0xEC, 0xB9, 0xC1 } }

#define NORMAL_BOOTING_EVENT_GUID \
  { 0x7AB77467, 0x16CC, 0x4B13, { 0xA9, 0x83, 0x38, 0xD1, 0xE3, 0x07, 0x2D, 0xA1 } }

#define QSEECOM_PROTOCOL_GUID \
  { 0xA74862CE, 0x680F, 0x4FE1, { 0xA3, 0x11, 0xDF, 0x41, 0xF4, 0x03, 0x03, 0x91 } }

#define VERIFIED_BOOT_PROTOCOL_GUID \
  { 0x8E5EFF91, 0x21B6, 0x47D3, { 0xAF, 0x2B, 0xC1, 0x5A, 0x01, 0xE0, 0x20, 0xEC } }

#define FDT_TABLE_GUID \
  { 0xB1B621D5, 0xF19C, 0x41A5, { 0x83, 0x0B, 0xD9, 0x15, 0x2C, 0x69, 0xAA, 0xE0 } }

#define LINUX_INITRD_MEDIA_GUID \
  { 0x5568E427, 0x68FC, 0x4F3D, { 0xAC, 0x74, 0xCA, 0x55, 0x52, 0x31, 0xCC, 0x68 } }

#define FDT_MAGIC             0xD00DFEED
#define BUNDLE_FLAG_EFI_STUB  BIT0
#define BUNDLE_FLAG_LOG       BIT1
#define KM_DIGEST_SIZE        32
#define SHA256_DIGEST_SIZE    32
#define FONT_GLYPHS           95
#define FONT_WIDTH            8
#define FONT_HEIGHT           19
#define SCM_RESULTS           4
#define HYP_GET_BOOT_INFO     0x02000609
#define HYP_RTIC_NOTIFY       0x02001901
#define HYP_RTIC_ARGS         0x43
#define HYP_DISABLE_UART      0x86000000

typedef struct {
  UINT32    Magic;
  UINT32    Version;
  UINT32    Flags;
  UINT32    DtbOffset;
  UINT32    DtbSize;
  UINT32    InitrdOffset;
  UINT32    InitrdSize;
  UINT32    InitrdStartValue;
  UINT32    InitrdEndValue;
  UINT32    UhGuestRegValue;
  UINT32    VendorRamdiskSize;
  UINT32    VendorRamdiskCrc32;
  UINT32    KmSecurityPatch;
  UINT8     KmRotDigest[KM_DIGEST_SIZE];
  UINT8     KmKeyDigest[KM_DIGEST_SIZE];
  UINT8     KmVbh[KM_DIGEST_SIZE];
} LINUX_BOOT_BUNDLE;

typedef struct {
  UINT32    SecurityPatch;
  UINT8     RotDigest[KM_DIGEST_SIZE];
  UINT8     KeyDigest[KM_DIGEST_SIZE];
  UINT8     Vbh[KM_DIGEST_SIZE];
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

typedef struct _QCOM_SCM_PROTOCOL QCOM_SCM_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *QCOM_SCM_SIP_SYS_CALL)(
  IN  QCOM_SCM_PROTOCOL  *This,
  IN  UINT32             SmcId,
  IN  UINT32             ParamId,
  IN  UINT64             *Parameters,
  OUT UINT64             *Results
  );

struct _QCOM_SCM_PROTOCOL {
  UINT64                   Revision;
  VOID                     *ScmSysCall;
  VOID                     *ScmFastCall2;
  VOID                     *ScmGetVersion;
  VOID                     *ScmRegisterCallback;
  VOID                     *ScmSendCommand;
  VOID                     *ScmExitBootServicesHandler;
  QCOM_SCM_SIP_SYS_CALL    ScmSipSysCall;
};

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
OpenFileSystem (
  IN  CONST CHAR16       *Partition,
  IN  CONST CHAR16       *Label OPTIONAL,
  OUT EFI_HANDLE         *Device OPTIONAL,
  OUT EFI_FILE_PROTOCOL  **Root
  );

EFI_STATUS
ReadFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT UINT8              **Buffer,
  OUT UINTN              *Size
  );

BOOLEAN
HasFile (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CHAR16             *Name
  );

EFI_STATUS
Unpack (
  IN  CONST UINT8  *Data,
  IN  UINTN        Size,
  OUT UINT8        **Buffer,
  OUT UINT32       *UnpackedSize
  );

EFI_STATUS
LoadBundle (
  IN  EFI_HANDLE         ImageHandle,
  OUT LINUX_BOOT_BUNDLE  **Bundle,
  OUT UINT32             *BundleSize
  );

VOID
BundleKmRoot (
  IN  LINUX_BOOT_BUNDLE  *Bundle,
  OUT KM_ROOT            *Root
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

UINT64
CallSmc (
  IN UINT64  Function,
  IN UINT64  Arg1,
  IN UINT64  Arg2,
  IN UINT64  Arg3
  );

EFI_STATUS
CallHyp (
  IN  QCOM_SCM_PROTOCOL  *Scm,
  IN  UINT32             SmcId,
  IN  UINT32             ParamId,
  IN  UINT64             Arg0,
  OUT UINT64             *Results
  );

EFI_STATUS
GetRamPartitions (
  OUT RAM_PARTITION_ENTRY  **Partitions,
  OUT UINT32               *Count
  );

VOID
StartUh (
  IN  RAM_PARTITION_ENTRY  *Partitions,
  IN  UINT32               Count,
  OUT UINT64               *GuestBase,
  OUT UINT64               *GuestSize
  );

EFI_STATUS
SetKeymasterRoot (
  IN QSEECOM_PROTOCOL        *Qseecom,
  IN VERIFIED_BOOT_PROTOCOL  *VerifiedBoot,
  IN KM_ROOT                 *Root,
  IN UINT32                  OsVersion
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

VOID
WriteKaslrInfo (
  VOID
  );

EFI_STATUS
SignalNormalBooting (
  VOID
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
ReadCommandLine (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Name,
  OUT CHAR8              **Text,
  OUT UINTN              *Length
  );

EFI_STATUS
BootLinux (
  IN EFI_HANDLE  ImageHandle,
  IN UINT8       *Kernel,
  IN UINTN       KernelSize,
  IN UINT8       *Dtb,
  IN UINT8       *Initrd OPTIONAL,
  IN UINTN       InitrdSize,
  IN CHAR8       *CommandLine OPTIONAL,
  IN KM_ROOT     *KmRoot OPTIONAL
  );

EFI_STATUS
BootEfiStub (
  IN EFI_HANDLE         ImageHandle,
  IN LINUX_BOOT_BUNDLE  *Bundle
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
  OUT UINTN        *Choice
  );

EFI_STATUS
BootAndroid (
  IN EFI_HANDLE         ImageHandle,
  IN LINUX_BOOT_BUNDLE  *Bundle
  );

extern CONST UINT8  gFont[FONT_GLYPHS][FONT_HEIGHT];

#endif
