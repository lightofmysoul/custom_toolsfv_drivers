#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

typedef uint64_t EFI_STATUS;
typedef void *EFI_HANDLE;
typedef uint16_t CHAR16;

#define EFI_ERR(x)        (0x8000000000000000ULL | (x))
#define EFI_SUCCESS       0
#define EFI_UNSUPPORTED   EFI_ERR(3)
#define EFI_NOT_FOUND     EFI_ERR(14)
#define EFI_DEVICE_ERROR  EFI_ERR(7)
#define FILE_MODE_RWC     0x8000000000000003ULL

typedef struct {
  uint32_t  Data1;
  uint16_t  Data2;
  uint16_t  Data3;
  uint8_t   Data4[8];
} GUID;

static const GUID  ResetReasonGuid     = { 0xA022155A, 0x4828, 0x4535, { 0xA4, 0x99, 0x11, 0xF1, 0x52, 0x40, 0xB9, 0x1B } };
static const GUID  PartitionRecordGuid = { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } };
static const GUID  SimpleFsGuid        = { 0x964E5B22, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const GUID  BlockIoGuid         = { 0x964E5B21, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const GUID  LoadedImageGuid     = { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };

typedef struct {
  uint64_t  Revision;
  void      *GetResetReason;
  void      *ClearResetReason;
} RESET_REASON;

typedef struct {
  uint64_t  Revision;
  void      *Fn[14];
} FILE_PROTOCOL;

typedef struct {
  uint64_t  Revision;
  void      *OpenVolume;
} SIMPLE_FS;

typedef struct {
  uint32_t  MediaId;
  uint8_t   RemovableMedia;
} MEDIA;

typedef struct {
  uint64_t  Revision;
  MEDIA     *Media;
} BLOCK_IO;

typedef struct {
  uint8_t   Guids[0x38];
  CHAR16    PartitionName[36];
} PARTITION_ENTRY;

typedef struct {
  uint8_t   Pad[0x40];
  void      *ImageBase;
} LOADED_IMAGE;

typedef struct {
  const char       *Label;
  int              Removable;
  int              HasRecord;
  SIMPLE_FS        Fs;
  BLOCK_IO         BlockIo;
  MEDIA            Media;
  PARTITION_ENTRY  Entry;
} VOLUME;

typedef enum {
  CLEAR_WORKS,
  CLEAR_FAILS,
  CLEAR_KEEPS_REASON,
} CLEAR_MODE;

typedef struct {
  const char  *Name;
  int         HasProtocol;
  uint64_t    Revision;
  uint32_t    Reason;
  CLEAR_MODE  ClearMode;
  int         GetFailsAt;
  const char  *Volumes[4];
  int         ExpectClear;
  EFI_STATUS  ExpectStatus;
  const char  *ExpectVolume;
  const char  *ExpectLine;
} SCENARIO;

static uint8_t       *mImage;
static VOLUME        mVolumes[4];
static int           mVolumeCount;
static uint32_t      mReason;
static CLEAR_MODE    mClearMode;
static int           mGetFailsAt;
static int           mGets;
static int           mClears;
static int           mHasProtocol;
static VOLUME        *mOpenedVolume;
static char          mWritten[256];
static size_t        mWrittenSize;
static CHAR16        mOpenedName[64];
static uint64_t      mOpenMode;
static uint64_t      mPosition;
static int           mFlushes;
static int           mCloses;
static int           mFrees;
static int           mBufferAllocated;
static RESET_REASON  mResetReason;
static FILE_PROTOCOL mRoot;
static FILE_PROTOCOL mFile;
static LOADED_IMAGE  mLoadedImage;
static uint8_t       mImageHandle;
static void          *mBootServices[0x40];
static uint8_t       mSystemTable[0x78];

static void
Fail (const char *Message)
{
  printf ("FAIL: %s\n", Message);
  exit (1);
}

static void
OnFault (int Signal, siginfo_t *Info, void *Context)
{
  ucontext_t  *Uc = Context;

  printf ("FAIL: signal %d at pc %#llx lr %#llx (image %p), fault address %p\n", Signal,
          (unsigned long long)Uc->uc_mcontext.pc, (unsigned long long)Uc->uc_mcontext.regs[30], mImage, Info->si_addr);
  _exit (1);
}

static EFI_STATUS
GetResetReason (RESET_REASON *This, uint32_t *Reason, CHAR16 *String, uint32_t *StringSize)
{
  if ((This != &mResetReason) || (String != NULL) || (StringSize != NULL)) {
    Fail ("GetResetReason arguments");
  }

  if (++mGets == mGetFailsAt) {
    return EFI_ERR (7);
  }

  *Reason = mReason;
  return EFI_SUCCESS;
}

static EFI_STATUS
ClearResetReason (RESET_REASON *This)
{
  if (This != &mResetReason) {
    Fail ("ClearResetReason This");
  }

  mClears++;
  if (mClearMode == CLEAR_FAILS) {
    return EFI_ERR (7);
  }

  if (mClearMode == CLEAR_WORKS) {
    mReason = 0;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
FileClose (FILE_PROTOCOL *This)
{
  if ((This != &mRoot) && (This != &mFile)) {
    Fail ("Close on unknown file");
  }

  mCloses++;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileSetPosition (FILE_PROTOCOL *This, uint64_t Position)
{
  if (This != &mFile) {
    Fail ("SetPosition on root");
  }

  mPosition = Position;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileWrite (FILE_PROTOCOL *This, uint64_t *Size, void *Buffer)
{
  if ((This != &mFile) || (*Size >= sizeof (mWritten) - mWrittenSize)) {
    Fail ("Write");
  }

  memcpy (mWritten + mWrittenSize, Buffer, *Size);
  mWrittenSize += *Size;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileFlush (FILE_PROTOCOL *This)
{
  if (This != &mFile) {
    Fail ("Flush on root");
  }

  mFlushes++;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileOpen (FILE_PROTOCOL *This, FILE_PROTOCOL **NewHandle, CHAR16 *Name, uint64_t Mode, uint64_t Attributes)
{
  int  Index;

  if ((This != &mRoot) || (Attributes != 0)) {
    Fail ("Open arguments");
  }

  for (Index = 0; Name[Index] != 0 && Index < 63; Index++) {
    mOpenedName[Index] = Name[Index];
  }

  mOpenedName[Index] = 0;
  mOpenMode          = Mode;
  *NewHandle         = &mFile;
  return EFI_SUCCESS;
}

static EFI_STATUS
OpenVolume (SIMPLE_FS *This, FILE_PROTOCOL **Root)
{
  mOpenedVolume = (VOLUME *)((uint8_t *)This - offsetof (VOLUME, Fs));
  *Root         = &mRoot;
  return EFI_SUCCESS;
}

static EFI_STATUS
LocateProtocol (const GUID *Protocol, void *Registration, void **Interface)
{
  if (Registration != NULL) {
    Fail ("LocateProtocol registration");
  }

  if (!memcmp (Protocol, &ResetReasonGuid, sizeof (GUID)) && mHasProtocol) {
    *Interface = &mResetReason;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

static EFI_STATUS
HandleProtocol (EFI_HANDLE Handle, const GUID *Protocol, void **Interface)
{
  VOLUME  *Volume;

  if (Handle == &mImageHandle) {
    if (memcmp (Protocol, &LoadedImageGuid, sizeof (GUID))) {
      Fail ("HandleProtocol on image handle");
    }

    *Interface = &mLoadedImage;
    return EFI_SUCCESS;
  }

  Volume = Handle;
  if ((Volume < mVolumes) || (Volume >= mVolumes + mVolumeCount)) {
    Fail ("HandleProtocol on unknown handle");
  }

  if (!memcmp (Protocol, &SimpleFsGuid, sizeof (GUID))) {
    *Interface = &Volume->Fs;
  } else if (!memcmp (Protocol, &BlockIoGuid, sizeof (GUID)) && Volume->HasRecord) {
    *Interface = &Volume->BlockIo;
  } else if (!memcmp (Protocol, &PartitionRecordGuid, sizeof (GUID)) && Volume->HasRecord) {
    *Interface = &Volume->Entry;
  } else {
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
LocateHandleBuffer (int SearchType, const GUID *Protocol, void *SearchKey, uint64_t *Count, EFI_HANDLE **Buffer)
{
  EFI_HANDLE  *Handles;
  int         Index;

  if ((SearchType != 2) || memcmp (Protocol, &SimpleFsGuid, sizeof (GUID)) || (SearchKey != NULL)) {
    Fail ("LocateHandleBuffer arguments");
  }

  if (mVolumeCount == 0) {
    return EFI_NOT_FOUND;
  }

  Handles = malloc (mVolumeCount * sizeof (EFI_HANDLE));
  for (Index = 0; Index < mVolumeCount; Index++) {
    Handles[Index] = &mVolumes[Index];
  }

  mBufferAllocated++;
  *Count  = mVolumeCount;
  *Buffer = Handles;
  return EFI_SUCCESS;
}

static EFI_STATUS
FreePool (void *Buffer)
{
  mFrees++;
  free (Buffer);
  return EFI_SUCCESS;
}

static uint8_t *
LoadImage (const char *Path, uint64_t *Entry)
{
  FILE      *File;
  uint8_t   *Data;
  long      Size;
  uint32_t  Pe;
  uint32_t  ImageSize;
  uint16_t  Sections;
  uint8_t   *Section;
  uint8_t   *Image;
  uint32_t  RelocRva;
  uint32_t  RelocSize;
  uint32_t  Offset;
  int       Index;

  File = fopen (Path, "rb");
  if (File == NULL) {
    Fail ("cannot open image");
  }

  fseek (File, 0, SEEK_END);
  Size = ftell (File);
  fseek (File, 0, SEEK_SET);
  Data = malloc (Size);
  if (fread (Data, 1, Size, File) != (size_t)Size) {
    Fail ("cannot read image");
  }

  fclose (File);
  Pe = *(uint32_t *)(Data + 0x3C);
  if ((*(uint32_t *)(Data + Pe) != 0x4550) || (*(uint16_t *)(Data + Pe + 4) != 0xAA64) || (*(uint16_t *)(Data + Pe + 0x18) != 0x20B)) {
    Fail ("not an AArch64 PE32+ image");
  }

  ImageSize = *(uint32_t *)(Data + Pe + 0x18 + 0x38);
  *Entry    = *(uint32_t *)(Data + Pe + 0x18 + 0x10);
  Image     = mmap (NULL, ImageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (Image == MAP_FAILED) {
    Fail ("mmap");
  }

  memcpy (Image, Data, *(uint32_t *)(Data + Pe + 0x18 + 0x3C));
  Sections = *(uint16_t *)(Data + Pe + 6);
  Section  = Data + Pe + 0x18 + *(uint16_t *)(Data + Pe + 0x14);
  for (Index = 0; Index < Sections; Index++, Section += 40) {
    memcpy (Image + *(uint32_t *)(Section + 12), Data + *(uint32_t *)(Section + 20), *(uint32_t *)(Section + 16));
  }

  RelocRva  = *(uint32_t *)(Data + Pe + 0x18 + 0x70 + 5 * 8);
  RelocSize = *(uint32_t *)(Data + Pe + 0x18 + 0x70 + 5 * 8 + 4);
  for (Offset = 0; Offset < RelocSize;) {
    uint32_t  Page  = *(uint32_t *)(Image + RelocRva + Offset);
    uint32_t  Block = *(uint32_t *)(Image + RelocRva + Offset + 4);
    uint32_t  Item;

    for (Item = 8; Item < Block; Item += 2) {
      uint16_t  Fixup = *(uint16_t *)(Image + RelocRva + Offset + Item);

      if ((Fixup >> 12) == 10) {
        *(uint64_t *)(Image + Page + (Fixup & 0xFFF)) += (uint64_t)Image;
      } else if ((Fixup >> 12) != 0) {
        Fail ("unsupported relocation type");
      }
    }

    Offset += Block;
  }

  if (mprotect (Image, ImageSize, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    Fail ("mprotect");
  }

  __builtin___clear_cache ((char *)Image, (char *)Image + ImageSize);
  free (Data);
  printf ("loaded %s at %p, size %#x, entry +%#llx, %u relocation bytes\n", Path, Image, ImageSize,
          (unsigned long long)*Entry, RelocSize);
  return Image;
}

static void
AddVolume (const char *Spec)
{
  VOLUME  *Volume = &mVolumes[mVolumeCount++];
  int     Index;

  memset (Volume, 0, sizeof (*Volume));
  Volume->HasRecord  = Spec[0] != '-';
  Volume->Removable  = Spec[0] == 'r';
  Volume->Label      = Spec + 1;
  Volume->Fs.Revision   = 0x10000;
  Volume->Fs.OpenVolume = (void *)OpenVolume;
  Volume->BlockIo.Media = &Volume->Media;
  Volume->Media.RemovableMedia = (uint8_t)Volume->Removable;
  for (Index = 0; Volume->Label[Index] != 0; Index++) {
    Volume->Entry.PartitionName[Index] = (CHAR16)Volume->Label[Index];
  }
}

static int
RunScenario (const SCENARIO *Scenario, uint64_t Entry)
{
  EFI_STATUS  (*EntryPoint)(EFI_HANDLE, void *) = (void *)(mImage + Entry);
  EFI_STATUS  Status;
  char        Expected[160];
  char        Name[64];
  int         Index;
  int         Ok;

  mVolumeCount = 0;
  for (Index = 0; Index < 4 && Scenario->Volumes[Index] != NULL; Index++) {
    AddVolume (Scenario->Volumes[Index]);
  }

  mHasProtocol     = Scenario->HasProtocol;
  mReason          = Scenario->Reason;
  mClearMode       = Scenario->ClearMode;
  mGetFailsAt      = Scenario->GetFailsAt;
  mGets            = 0;
  mResetReason.Revision = Scenario->Revision;
  mClears          = 0;
  mOpenedVolume    = NULL;
  mWrittenSize     = 0;
  mOpenedName[0]   = 0;
  mOpenMode        = 0;
  mPosition        = 0;
  mFlushes         = 0;
  mCloses          = 0;
  mFrees           = 0;
  mBufferAllocated = 0;
  memset (mWritten, 0, sizeof (mWritten));

  Status = EntryPoint (&mImageHandle, mSystemTable);

  for (Index = 0; mOpenedName[Index] != 0; Index++) {
    Name[Index] = (char)mOpenedName[Index];
  }

  Name[Index] = 0;
  Expected[0] = 0;
  if (Scenario->ExpectLine != NULL) {
    snprintf (Expected, sizeof (Expected), Scenario->ExpectLine, (unsigned long long)(uintptr_t)mImage);
  }

  Ok = Status == Scenario->ExpectStatus && mClears == Scenario->ExpectClear && mFrees == mBufferAllocated;
  if (Scenario->ExpectVolume != NULL) {
    Ok = Ok && mOpenedVolume != NULL && !strcmp (mOpenedVolume->Label, Scenario->ExpectVolume) &&
         !strcmp (Name, "toolsfv_marker.txt") && mOpenMode == FILE_MODE_RWC && mPosition == UINT64_MAX &&
         !strcmp (mWritten, Expected) && mFlushes == 1 && mCloses == 2;
  } else {
    Ok = Ok && mOpenedVolume == NULL && mWrittenSize == 0;
  }

  printf ("%s %s: status %#llx (expected %#llx), clears %d, volume %s, file '%s', mode %#llx, pos %#llx, flushes %d, closes %d, frees %d/%d\n",
          Ok ? "ok  " : "FAIL", Scenario->Name, (unsigned long long)Status,
          (unsigned long long)Scenario->ExpectStatus, mClears,
          mOpenedVolume != NULL ? mOpenedVolume->Label : "-", Name, (unsigned long long)mOpenMode,
          (unsigned long long)mPosition, mFlushes, mCloses, mFrees, mBufferAllocated);
  printf ("     wrote: %s", mWrittenSize != 0 ? mWritten : "(nothing)\n");
  if (!Ok && (Expected[0] != 0)) {
    printf ("  expected: %s", Expected);
    for (Index = 0; Index < 96; Index++) {
      if (mWritten[Index] != Expected[Index]) {
        printf ("  first difference at %d: wrote %#x, expected %#x (written size %zu)\n", Index,
                (unsigned char)mWritten[Index], (unsigned char)Expected[Index], mWrittenSize);
        break;
      }
    }
  }

  return Ok;
}

int
main (int Argc, char **Argv)
{
#define LINE(Text)  "toolsfv marker: image 0x%llX, reset reason " Text "\r\n"
  static const SCENARIO  Scenarios[] = {
    { "quest",              1, 0x10002, 0x41, CLEAR_WORKS,        0, { "-fv", "rlogfs", "nlogfs", "nlogfs2" }, 1, EFI_SUCCESS,      "logfs", LINE ("0x41 -> 0x0 (Success)") },
    { "quest_dram",         1, 0x10002, 0x47, CLEAR_WORKS,        0, { "nlogfs" },           1, EFI_SUCCESS,      "logfs", LINE ("0x47 -> 0x0 (Success)") },
    { "normal",             1, 0x10002, 0x14, CLEAR_WORKS,        0, { "nlogfs" },           0, EFI_SUCCESS,      "logfs", LINE ("0x14 -> 0x14 (Not started)") },
    { "not_quest_0x44",     1, 0x10002, 0x44, CLEAR_WORKS,        0, { "nlogfs" },           0, EFI_SUCCESS,      "logfs", LINE ("0x44 -> 0x44 (Not started)") },
    { "clear_fails",        1, 0x10002, 0x41, CLEAR_FAILS,        0, { "nlogfs" },           1, EFI_DEVICE_ERROR, NULL,    NULL },
    { "clear_keeps_reason", 1, 0x10002, 0x41, CLEAR_KEEPS_REASON, 0, { "nlogfs" },           1, EFI_DEVICE_ERROR, NULL,    NULL },
    { "first_get_fails",    1, 0x10002, 0x41, CLEAR_WORKS,        1, { "nlogfs" },           0, EFI_DEVICE_ERROR, NULL,    NULL },
    { "second_get_fails",   1, 0x10002, 0x41, CLEAR_WORKS,        2, { "nlogfs" },           1, EFI_DEVICE_ERROR, NULL,    NULL },
    { "old_revision",       1, 0x10001, 0x41, CLEAR_WORKS,        0, { "nlogfs" },           0, EFI_UNSUPPORTED,  NULL,    NULL },
    { "no_protocol",        0, 0x10002, 0x41, CLEAR_WORKS,        0, { "nlogfs" },           0, EFI_NOT_FOUND,    NULL,    NULL },
    { "two_logfs",          1, 0x10002, 0x41, CLEAR_WORKS,        0, { "nlogfs", "nlogfs" }, 1, EFI_NOT_FOUND,    NULL,    NULL },
    { "only_removable",     1, 0x10002, 0x41, CLEAR_WORKS,        0, { "rlogfs" },           1, EFI_NOT_FOUND,    NULL,    NULL },
    { "no_volumes",         1, 0x10002, 0x41, CLEAR_WORKS,        0, { NULL },               1, EFI_NOT_FOUND,    NULL,    NULL },
  };
  struct sigaction  Action;
  uint64_t          Entry;
  size_t            Index;
  int               Failed;

  if (Argc != 2) {
    fprintf (stderr, "usage: %s ToolsFvMarkerDxe.efi\n", Argv[0]);
    return 2;
  }

  memset (&Action, 0, sizeof (Action));
  Action.sa_sigaction = OnFault;
  Action.sa_flags     = SA_SIGINFO;
  sigaction (SIGSEGV, &Action, NULL);
  sigaction (SIGBUS, &Action, NULL);
  sigaction (SIGILL, &Action, NULL);

  mImage                        = LoadImage (Argv[1], &Entry);
  mLoadedImage.ImageBase        = mImage;
  mResetReason.GetResetReason   = (void *)GetResetReason;
  mResetReason.ClearResetReason = (void *)ClearResetReason;
  mRoot.Fn[0]                   = (void *)FileOpen;
  mRoot.Fn[1]                   = (void *)FileClose;
  mFile.Fn[1]                   = (void *)FileClose;
  mFile.Fn[4]                   = (void *)FileWrite;
  mFile.Fn[6]                   = (void *)FileSetPosition;
  mFile.Fn[9]                   = (void *)FileFlush;
  mBootServices[0x48 / 8]       = (void *)FreePool;
  mBootServices[0x98 / 8]       = (void *)HandleProtocol;
  mBootServices[0x138 / 8]      = (void *)LocateHandleBuffer;
  mBootServices[0x140 / 8]      = (void *)LocateProtocol;
  *(void **)(mSystemTable + 0x60) = mBootServices;

  Failed = 0;
  for (Index = 0; Index < sizeof (Scenarios) / sizeof (Scenarios[0]); Index++) {
    Failed += !RunScenario (&Scenarios[Index], Entry);
  }

  printf ("%s\n", Failed ? "FAILED" : "all scenarios passed");
  return Failed != 0;
}
