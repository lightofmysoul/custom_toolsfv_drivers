#include "XrBoot.h"
#include <Guid/DxeServices.h>
#include <Pi/PiDxeCis.h>

#define KM_APP               "keymaster"
#define KM_GET_VERSION       0x200
#define KM_SET_ROT           0x201
#define KM_SET_BOOT_STATE    0x208
#define KM_SET_VBH           0x211
#define KM_GET_DATE_SUPPORT  0x215
#define KM_GREEN             0
#define BOARD_INFO_ITEM      135
#define BOARD_REVISION_BYTE  16
#define HYP_DTB_ADDRESS_ID   0x02000609
#define HYP_BOOT_INFO_MAGIC  0xC06B0071
#define SCM_MAX_PARAMETERS   10
#define SCM_MAX_RESULTS      4

typedef struct _CHIP_INFO_PROTOCOL CHIP_INFO_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *CHIP_INFO_GET)(
  IN  CHIP_INFO_PROTOCOL  *This,
  OUT UINT32              *Value
  );

struct _CHIP_INFO_PROTOCOL {
  UINT64           Revision;
  CHIP_INFO_GET    GetChipVersion;
  VOID             *GetRawChipVersion;
  CHIP_INFO_GET    GetChipId;
};

typedef struct {
  UINT32     Platform;
  UINT32     Version;
  UINT32     Subtype;
  BOOLEAN    Fusion;
  UINT32     OemVariantId;
} PLATFORM_INFO;

typedef struct _PLATFORM_INFO_PROTOCOL PLATFORM_INFO_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *PLATFORM_INFO_GET)(
  IN  PLATFORM_INFO_PROTOCOL  *This,
  OUT PLATFORM_INFO           *Info
  );

struct _PLATFORM_INFO_PROTOCOL {
  UINT64               Version;
  PLATFORM_INFO_GET    GetPlatformInfo;
};

typedef
EFI_STATUS
(EFIAPI *SMEM_GET_ADDRESS)(
  IN  UINT32  Item,
  OUT UINT32  *Size,
  OUT VOID    **Address
  );

typedef struct {
  UINT64              Revision;
  VOID                *Allocate;
  SMEM_GET_ADDRESS    GetAddress;
} SMEM_PROTOCOL;

typedef struct _SCM_PROTOCOL SCM_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *SCM_SIP_SYS_CALL)(
  IN  SCM_PROTOCOL  *This,
  IN  UINT32        SmcId,
  IN  UINT32        ParamId,
  IN  UINT64        Parameters[SCM_MAX_PARAMETERS],
  OUT UINT64        Results[SCM_MAX_RESULTS]
  );

struct _SCM_PROTOCOL {
  UINT64              Revision;
  VOID                *SysCall;
  VOID                *FastCall2;
  VOID                *GetVersion;
  VOID                *RegisterCallback;
  VOID                *SendCommand;
  VOID                *ExitBootServicesHandler;
  SCM_SIP_SYS_CALL    SipSysCall;
};

typedef struct {
  UINT64    Base;
  UINT64    Size;
} HYP_DTBO;

typedef struct {
  UINT32      Magic;
  UINT32      Version;
  UINT32      Size;
  UINT32      PilEnable;
  UINT32      VmType;
  UINT32      DtboCount;
  HYP_DTBO    Dtbos[MAX_HYP_OVERLAYS];
} HYP_BOOT_INFO;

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

STATIC EFI_GUID  mPartitionRecordGuid = PARTITION_RECORD_GUID;
STATIC EFI_GUID  mRamPartitionGuid    = RAM_PARTITION_PROTOCOL_GUID;
STATIC EFI_GUID  mQseecomGuid         = QSEECOM_PROTOCOL_GUID;
STATIC EFI_GUID  mVerifiedBootGuid    = VERIFIED_BOOT_PROTOCOL_GUID;
STATIC EFI_GUID  mChipInfoGuid        = CHIP_INFO_PROTOCOL_GUID;
STATIC EFI_GUID  mPlatformInfoGuid    = PLATFORM_INFO_PROTOCOL_GUID;
STATIC EFI_GUID  mSmemGuid            = SMEM_PROTOCOL_GUID;
STATIC EFI_GUID  mScmGuid             = SCM_PROTOCOL_GUID;

STATIC EFI_STATUS  mRootOfTrustStatus = EFI_NOT_STARTED;
STATIC BOOLEAN     mRootOfTrustSent;
STATIC EFI_STATUS  mBoardStatus = EFI_NOT_STARTED;
STATIC UINT32      mBoardRevision;

EFI_STATUS
OpenPartition (
  IN  CONST CHAR16           *Label,
  OUT EFI_BLOCK_IO_PROTOCOL  **BlockIo
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  Count;
  UINTN                  Index;
  EFI_PARTITION_ENTRY    *Entry;
  EFI_BLOCK_IO_PROTOCOL  *Candidate;
  EFI_STATUS             Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *BlockIo = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mPartitionRecordGuid, (VOID **)&Entry)) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&Candidate)) ||
        Candidate->Media->RemovableMedia || !Candidate->Media->LogicalPartition ||
        (StrnCmp (Entry->PartitionName, Label, ARRAY_SIZE (Entry->PartitionName)) != 0))
    {
      continue;
    }

    if (*BlockIo != NULL) {
      *BlockIo = NULL;
      break;
    }

    *BlockIo = Candidate;
  }

  gBS->FreePool (Handles);
  return *BlockIo != NULL ? EFI_SUCCESS : EFI_NOT_FOUND;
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

UINT64
GetMilliseconds (
  VOID
  )
{
  UINT64  Count;
  UINT64  Frequency;

  __asm__ __volatile__ ("mrs %0, cntvct_el0" : "=r" (Count));
  __asm__ __volatile__ ("mrs %0, cntfrq_el0" : "=r" (Frequency));
  return (Frequency != 0) ? DivU64x64Remainder (MultU64x32 (Count, 1000), Frequency, NULL) : 0;
}

STATIC
VOID
LogChip (
  VOID
  )
{
  CHIP_INFO_PROTOCOL      *ChipInfo;
  PLATFORM_INFO_PROTOCOL  *PlatformInfo;
  PLATFORM_INFO           Platform;
  UINT32                  ChipId;
  UINT32                  ChipVersion;
  EFI_STATUS              ChipStatus;
  EFI_STATUS              PlatformStatus;

  ChipId      = 0;
  ChipVersion = 0;
  ZeroMem (&Platform, sizeof (Platform));
  ChipStatus = gBS->LocateProtocol (&mChipInfoGuid, NULL, (VOID **)&ChipInfo);
  if (!EFI_ERROR (ChipStatus)) {
    ChipStatus = ChipInfo->GetChipId (ChipInfo, &ChipId);
  }

  if (!EFI_ERROR (ChipStatus)) {
    ChipStatus = ChipInfo->GetChipVersion (ChipInfo, &ChipVersion);
  }

  PlatformStatus = gBS->LocateProtocol (&mPlatformInfoGuid, NULL, (VOID **)&PlatformInfo);
  if (!EFI_ERROR (PlatformStatus)) {
    PlatformStatus = PlatformInfo->GetPlatformInfo (PlatformInfo, &Platform);
  }

  Log (
    "xrboot: chip 0x%x version 0x%x (%r), platform %u subtype %u version 0x%x (%r)\n",
    ChipId,
    ChipVersion,
    ChipStatus,
    Platform.Platform,
    Platform.Subtype,
    Platform.Version,
    PlatformStatus
    );
}

EFI_STATUS
GetBoardRevision (
  OUT UINT32  *Revision
  )
{
  SMEM_PROTOCOL  *Smem;
  UINT8          *Item;
  UINT32         ItemSize;
  EFI_STATUS     Status;

  if (mBoardStatus == EFI_NOT_STARTED) {
    Item     = NULL;
    ItemSize = 0;
    Status   = gBS->LocateProtocol (&mSmemGuid, NULL, (VOID **)&Smem);
    if (!EFI_ERROR (Status)) {
      Status = Smem->GetAddress (BOARD_INFO_ITEM, &ItemSize, (VOID **)&Item);
    }

    if (!EFI_ERROR (Status) && ((Item == NULL) || (ItemSize <= BOARD_REVISION_BYTE))) {
      Status = EFI_NOT_FOUND;
    }

    if (!EFI_ERROR (Status)) {
      mBoardRevision = Item[BOARD_REVISION_BYTE];
    }

    mBoardStatus = Status;
    LogChip ();
    Log ("xrboot: board revision %u: %r\n", mBoardRevision, Status);
  }

  *Revision = mBoardRevision;
  return mBoardStatus;
}

STATIC
EFI_DXE_SERVICES *
GetDxeServices (
  VOID
  )
{
  UINTN  Index;

  for (Index = 0; Index < gST->NumberOfTableEntries; Index++) {
    if (CompareGuid (&gST->ConfigurationTable[Index].VendorGuid, &gEfiDxeServicesTableGuid)) {
      return gST->ConfigurationTable[Index].VendorTable;
    }
  }

  return NULL;
}

EFI_STATUS
GetHypervisorOverlays (
  OUT HYP_OVERLAY  Overlays[MAX_HYP_OVERLAYS],
  OUT UINTN        *Count
  )
{
  SCM_PROTOCOL      *Scm;
  EFI_DXE_SERVICES  *Dxe;
  UINT64            Parameters[SCM_MAX_PARAMETERS];
  UINT64            Results[SCM_MAX_RESULTS];
  HYP_BOOT_INFO     *Info;
  UINT32            Index;
  EFI_STATUS        Status;

  *Count = 0;
  ZeroMem (Parameters, sizeof (Parameters));
  ZeroMem (Results, sizeof (Results));
  Info   = NULL;
  Dxe    = GetDxeServices ();
  Status = (Dxe != NULL) ? gBS->LocateProtocol (&mScmGuid, NULL, (VOID **)&Scm) : EFI_NOT_FOUND;
  if (!EFI_ERROR (Status)) {
    Status = Scm->SipSysCall (Scm, HYP_DTB_ADDRESS_ID, 0, Parameters, Results);
  }

  if (!EFI_ERROR (Status) && ((Results[1] == 0) || ((Results[1] & EFI_PAGE_MASK) != 0))) {
    Status = EFI_NOT_FOUND;
  }

  if (!EFI_ERROR (Status)) {
    Dxe->AddMemorySpace (EfiGcdMemoryTypeReserved, Results[1], EFI_PAGE_SIZE, EFI_MEMORY_WB);
    Status = Dxe->SetMemorySpaceAttributes (Results[1], EFI_PAGE_SIZE, EFI_MEMORY_WB);
  }

  if (!EFI_ERROR (Status)) {
    Info   = (HYP_BOOT_INFO *)(UINTN)Results[1];
    Status = (Info->Magic == HYP_BOOT_INFO_MAGIC) ? EFI_SUCCESS : EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    for (Index = 0; (Index < Info->DtboCount) && (Index < MAX_HYP_OVERLAYS); Index++) {
      Log ("xrboot: hypervisor overlay %u at 0x%lx, 0x%lx bytes\n", Index, Info->Dtbos[Index].Base, Info->Dtbos[Index].Size);
      if (Info->Dtbos[Index].Base != 0) {
        Overlays[*Count].Data = (CONST VOID *)(UINTN)Info->Dtbos[Index].Base;
        Overlays[*Count].Size = (UINTN)Info->Dtbos[Index].Size;
        (*Count)++;
      }
    }
  }

  Log (
    "xrboot: hypervisor boot info 0x%lx version %u, %lu of %u overlays: %r\n",
    Results[1],
    (Info != NULL) ? Info->Version : 0,
    *Count,
    (Info != NULL) ? Info->DtboCount : 0,
    Status
    );
  return Status;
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

STATIC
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
    Log ("xrboot: keymaster enabled %u: %r, version status 0x%x major %u\n", Enabled, Status, Version.Status, Version.Major);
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
    "xrboot: keymaster %u.%u app %u.%u, date %u, version 0x%x patch 0x%x, rot 0x%x boot state 0x%x vbh 0x%x\n",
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
  Log ("xrboot: keymaster milestone: %r\n", Status);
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
