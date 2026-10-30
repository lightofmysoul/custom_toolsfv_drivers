#include "LinuxBoot.h"

#define UH_APP               0xC300C000
#define UH_INIT              0
#define UH_ADD_RAM           2
#define UH_GUEST_REGION      4
#define UH_GUEST_BASE        0xB1000000
#define SEC_KASLR_INFO       0xB01FF000
#define SEC_KASLR_MAGIC      0xCDEFCDEF
#define SCM_PARAMETERS       10
#define KM_APP               "keymaster"
#define KM_GET_VERSION       0x200
#define KM_SET_ROT           0x201
#define KM_SET_BOOT_STATE    0x208
#define KM_SET_VBH           0x211
#define KM_GET_DATE_SUPPORT  0x215
#define KM_GREEN             0

typedef struct _RAM_PARTITION_PROTOCOL RAM_PARTITION_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *RAM_PARTITION_GET)(
  IN     RAM_PARTITION_PROTOCOL  *This,
  OUT    RAM_PARTITION_ENTRY     *Partitions,
  IN OUT UINT32                  *Count
  );

struct _RAM_PARTITION_PROTOCOL {
  UINT64               Revision;
  VOID                 *GetRamPartitionVersion;
  VOID                 *GetHighestBankBit;
  RAM_PARTITION_GET    GetRamPartitions;
};

typedef struct {
  UINT32    CmdId;
  UINT32    RotOffset;
  UINT32    RotSize;
  UINT8     RotDigest[KM_DIGEST_SIZE];
} KM_SET_ROT_REQUEST;

typedef struct {
  UINT32    CmdId;
  UINT32    Version;
  UINT32    Offset;
  UINT32    Size;
  UINT32    IsUnlocked;
  UINT8     PublicKey[KM_DIGEST_SIZE];
  UINT32    Color;
  UINT32    SystemVersion;
  UINT32    SystemSecurityLevel;
} KM_SET_BOOT_STATE_REQUEST;

typedef struct {
  UINT32    CmdId;
  UINT8     Vbh[KM_DIGEST_SIZE];
} KM_SET_VBH_REQUEST;

typedef struct {
  UINT32    Status;
  UINT32    Major;
  UINT32    Minor;
  UINT32    AppMajor;
  UINT32    AppMinor;
} KM_VERSION_RESPONSE;

STATIC EFI_GUID  mRamPartitionGuid  = RAM_PARTITION_PROTOCOL_GUID;
STATIC EFI_GUID  mNormalBootingGuid = NORMAL_BOOTING_EVENT_GUID;
STATIC EFI_GUID  mQseecomGuid       = QSEECOM_PROTOCOL_GUID;
STATIC EFI_GUID  mVerifiedBootGuid  = VERIFIED_BOOT_PROTOCOL_GUID;

STATIC EFI_STATUS  mRootOfTrustStatus = EFI_NOT_STARTED;
STATIC BOOLEAN     mRootOfTrustSent;

UINT64
CallSmc (
  IN UINT64  Function,
  IN UINT64  Arg1,
  IN UINT64  Arg2,
  IN UINT64  Arg3
  )
{
  register UINT64  X0 __asm__ ("x0") = Function;
  register UINT64  X1 __asm__ ("x1") = Arg1;
  register UINT64  X2 __asm__ ("x2") = Arg2;
  register UINT64  X3 __asm__ ("x3") = Arg3;
  register UINT64  X4 __asm__ ("x4") = 0;
  register UINT64  X5 __asm__ ("x5") = 0;

  __asm__ volatile (
    "dsb sy\n"
    "smc #0\n"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3), "+r" (X4), "+r" (X5)
    :
    : "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );
  return X0;
}

EFI_STATUS
CallHyp (
  IN  QCOM_SCM_PROTOCOL  *Scm,
  IN  UINT32             SmcId,
  IN  UINT32             ParamId,
  IN  UINT64             Arg0,
  OUT UINT64             *Results
  )
{
  UINT64  Parameters[SCM_PARAMETERS];

  ZeroMem (Parameters, sizeof (Parameters));
  ZeroMem (Results, SCM_RESULTS * sizeof (*Results));
  Parameters[0] = Arg0;
  return Scm->ScmSipSysCall (Scm, SmcId, ParamId, Parameters, Results);
}

EFI_STATUS
GetRamPartitions (
  OUT RAM_PARTITION_ENTRY  **Partitions,
  OUT UINT32               *Count
  )
{
  RAM_PARTITION_PROTOCOL  *RamPartition;
  EFI_STATUS              Status;

  Status = gBS->LocateProtocol (&mRamPartitionGuid, NULL, (VOID **)&RamPartition);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Count = 0;
  Status = RamPartition->GetRamPartitions (RamPartition, NULL, Count);
  if ((Status != EFI_BUFFER_TOO_SMALL) || (*Count == 0)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  Status = gBS->AllocatePool (EfiLoaderData, *Count * sizeof (**Partitions), (VOID **)Partitions);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = RamPartition->GetRamPartitions (RamPartition, *Partitions, Count);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (*Partitions);
  }

  return Status;
}

VOID
StartUh (
  IN  RAM_PARTITION_ENTRY  *Partitions,
  IN  UINT32               Count,
  OUT UINT64               *GuestBase,
  OUT UINT64               *GuestSize
  )
{
  UINT32  Index;
  UINT64  Init;
  UINT64  AddRam;
  UINT64  Guest;

  Init   = CallSmc (UH_APP, UH_INIT, 0, 0);
  AddRam = 0;
  for (Index = 0; Index < Count; Index++) {
    AddRam |= CallSmc (UH_APP, UH_ADD_RAM, Partitions[Index].Base, Partitions[Index].AvailableLength);
  }

  *GuestBase = UH_GUEST_BASE;
  *GuestSize = 0;
  Guest      = CallSmc (UH_APP, UH_GUEST_REGION, (UINT64)(UINTN)GuestBase, (UINT64)(UINTN)GuestSize);
  Log (
    "linuxboot: uH init 0x%lx, %u RAM partitions 0x%lx, guest region 0x%lx: 0x%lx+0x%lx\n",
    Init,
    Count,
    AddRam,
    Guest,
    *GuestBase,
    *GuestSize
    );
}

STATIC
UINT32
KeymasterCommand (
  IN QSEECOM_PROTOCOL  *Qseecom,
  IN UINT32            AppId,
  IN VOID              *Request,
  IN UINT32            RequestSize
  )
{
  UINT32      Response;
  EFI_STATUS  Status;

  Response = MAX_UINT32;
  Status   = Qseecom->SendCmd (Qseecom, AppId, Request, RequestSize, (UINT8 *)&Response, sizeof (Response));
  return EFI_ERROR (Status) ? MAX_UINT32 : Response;
}

EFI_STATUS
SetKeymasterRoot (
  IN QSEECOM_PROTOCOL        *Qseecom,
  IN VERIFIED_BOOT_PROTOCOL  *VerifiedBoot,
  IN KM_ROOT                 *Root,
  IN UINT32                  OsVersion
  )
{
  BOOLEAN                    Enabled;
  UINT32                     AppId;
  UINT32                     Command;
  KM_VERSION_RESPONSE        Version;
  KM_SET_ROT_REQUEST         Rot;
  KM_SET_BOOT_STATE_REQUEST  BootState;
  KM_SET_VBH_REQUEST         Vbh;
  BOOLEAN                    DateSupported;
  UINT32                     SystemVersion;
  UINT32                     PatchLevel;
  UINT32                     RotStatus;
  UINT32                     BootStateStatus;
  UINT32                     VbhStatus;
  EFI_STATUS                 Status;

  ZeroMem (&Version, sizeof (Version));
  AppId   = 0;
  Enabled = FALSE;
  Status  = VerifiedBoot->IsKeymasterEnabled (VerifiedBoot, &Enabled);
  if (!EFI_ERROR (Status) && Enabled) {
    Status = Qseecom->StartApp (Qseecom, KM_APP, &AppId);
  }

  if (!EFI_ERROR (Status) && Enabled) {
    Command = KM_GET_VERSION;
    Status  = Qseecom->SendCmd (Qseecom, AppId, (UINT8 *)&Command, sizeof (Command), (UINT8 *)&Version, sizeof (Version));
  }

  if (EFI_ERROR (Status) || !Enabled || (Version.Status != 0) || (Version.Major <= 1)) {
    Log ("linuxboot: keymaster enabled %u: %r, version status 0x%x major %u\n", Enabled, Status, Version.Status, Version.Major);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    return Enabled ? EFI_UNSUPPORTED : EFI_SUCCESS;
  }

  Command       = KM_GET_DATE_SUPPORT;
  DateSupported = KeymasterCommand (Qseecom, AppId, &Command, sizeof (Command)) == 0;

  Rot.CmdId     = KM_SET_ROT;
  Rot.RotOffset = OFFSET_OF (KM_SET_ROT_REQUEST, RotDigest);
  Rot.RotSize   = KM_DIGEST_SIZE;
  CopyMem (Rot.RotDigest, Root->RotDigest, KM_DIGEST_SIZE);
  mRootOfTrustSent = TRUE;
  RotStatus        = KeymasterCommand (Qseecom, AppId, &Rot, sizeof (Rot));

  BootState.CmdId               = KM_SET_BOOT_STATE;
  BootState.Version             = 0;
  BootState.Offset              = OFFSET_OF (KM_SET_BOOT_STATE_REQUEST, IsUnlocked);
  BootState.Size                = sizeof (BootState) - OFFSET_OF (KM_SET_BOOT_STATE_REQUEST, IsUnlocked);
  BootState.IsUnlocked          = 0;
  BootState.Color               = KM_GREEN;
  SystemVersion                 = OsVersion >> 11;
  PatchLevel                    = (DateSupported && (Root->SecurityPatch != 0)) ? Root->SecurityPatch : OsVersion & 0x7FF;
  BootState.SystemVersion       = SystemVersion;
  BootState.SystemSecurityLevel = PatchLevel;
  CopyMem (BootState.PublicKey, Root->KeyDigest, KM_DIGEST_SIZE);
  BootStateStatus = RotStatus == 0 ? KeymasterCommand (Qseecom, AppId, &BootState, sizeof (BootState)) : MAX_UINT32;

  Vbh.CmdId = KM_SET_VBH;
  CopyMem (Vbh.Vbh, Root->Vbh, KM_DIGEST_SIZE);
  VbhStatus = BootStateStatus == 0 ? KeymasterCommand (Qseecom, AppId, &Vbh, sizeof (Vbh)) : MAX_UINT32;

  Log (
    "linuxboot: keymaster %u.%u app %u.%u, date %u, version 0x%x patch 0x%x, rot 0x%x boot state 0x%x vbh 0x%x\n",
    Version.Major,
    Version.Minor,
    Version.AppMajor,
    Version.AppMinor,
    DateSupported,
    SystemVersion,
    PatchLevel,
    RotStatus,
    BootStateStatus,
    VbhStatus
    );
  if (VbhStatus != 0) {
    return EFI_DEVICE_ERROR;
  }

  Status = VerifiedBoot->SendMilestone (VerifiedBoot);
  Log ("linuxboot: keymaster milestone: %r\n", Status);
  return Status;
}

BOOLEAN
RootOfTrustSent (
  VOID
  )
{
  return mRootOfTrustSent;
}

EFI_STATUS
SetRootOfTrust (
  IN KM_ROOT  *Root
  )
{
  QSEECOM_PROTOCOL        *Qseecom;
  VERIFIED_BOOT_PROTOCOL  *VerifiedBoot;
  UINT32                  OsVersion;
  EFI_STATUS              Status;

  if (mRootOfTrustStatus != EFI_NOT_STARTED) {
    return mRootOfTrustStatus;
  }

  Status = ReadBootOsVersion (&OsVersion);
  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mQseecomGuid, NULL, (VOID **)&Qseecom);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->LocateProtocol (&mVerifiedBootGuid, NULL, (VOID **)&VerifiedBoot);
  }

  if (!EFI_ERROR (Status)) {
    Status = SetKeymasterRoot (Qseecom, VerifiedBoot, Root, OsVersion);
  }

  mRootOfTrustStatus = Status;
  return Status;
}

VOID
WriteKaslrInfo (
  VOID
  )
{
  UINT32  *Info;

  Info = (UINT32 *)(UINTN)SEC_KASLR_INFO;
  ZeroMem (Info, SIZE_4KB);
  Info[0] = SEC_KASLR_MAGIC;
  WriteBackInvalidateDataCacheRange (Info, SIZE_4KB);
}

STATIC
VOID
EFIAPI
IgnoreEvent (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
}

EFI_STATUS
SignalNormalBooting (
  VOID
  )
{
  EFI_EVENT   Event;
  EFI_STATUS  Status;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, IgnoreEvent, NULL, &mNormalBootingGuid, &Event);
  if (!EFI_ERROR (Status)) {
    gBS->SignalEvent (Event);
    gBS->CloseEvent (Event);
  }

  return Status;
}
