#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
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
  const char  *Name;
  uint8_t     *Base;
  uint32_t    Size;
} PE_IMAGE;

static PE_IMAGE  mPeImages[4];
static int       mPeImageCount;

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
  uint64_t    Pc  = Uc->uc_mcontext.pc;
  int         Index;

  printf ("FAIL: signal %d at pc %#llx lr %#llx, fault address %p\n", Signal, (unsigned long long)Pc,
          (unsigned long long)Uc->uc_mcontext.regs[30], Info->si_addr);
  for (Index = 0; Index < mPeImageCount; Index++) {
    if ((Pc >= (uint64_t)mPeImages[Index].Base) && (Pc < (uint64_t)mPeImages[Index].Base + mPeImages[Index].Size)) {
      printf ("      pc is %s+%#llx\n", mPeImages[Index].Name, (unsigned long long)(Pc - (uint64_t)mPeImages[Index].Base));
    }
  }

  _exit (1);
}

static void
InstallFaultHandlers (void)
{
  struct sigaction  Action;

  memset (&Action, 0, sizeof (Action));
  Action.sa_sigaction = OnFault;
  Action.sa_flags     = SA_SIGINFO;
  sigaction (SIGSEGV, &Action, NULL);
  sigaction (SIGBUS, &Action, NULL);
  sigaction (SIGILL, &Action, NULL);
}

static uint8_t *
ReadFile (const char *Path, size_t *Size)
{
  FILE     *File;
  uint8_t  *Data;
  long     Length;

  File = fopen (Path, "rb");
  if (File == NULL) {
    Fail ("cannot open file");
  }

  fseek (File, 0, SEEK_END);
  Length = ftell (File);
  fseek (File, 0, SEEK_SET);
  Data = malloc (Length);
  if (fread (Data, 1, Length, File) != (size_t)Length) {
    Fail ("cannot read file");
  }

  fclose (File);
  *Size = Length;
  return Data;
}

static uint8_t *
LoadPe (const char *Name, const uint8_t *Data, uint64_t *Entry)
{
  uint32_t  Pe;
  uint32_t  ImageSize;
  uint16_t  Sections;
  const uint8_t  *Section;
  uint8_t   *Image;
  uint32_t  RelocRva;
  uint32_t  RelocSize;
  uint32_t  Offset;
  int       Index;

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
  if (mPeImageCount < 4) {
    mPeImages[mPeImageCount++] = (PE_IMAGE){ Name, Image, ImageSize };
  }

  return Image;
}

static void
UnloadPe (uint8_t *Image)
{
  int  Index;

  for (Index = 0; Index < mPeImageCount; Index++) {
    if (mPeImages[Index].Base == Image) {
      munmap (Image, mPeImages[Index].Size);
      mPeImages[Index] = mPeImages[--mPeImageCount];
      return;
    }
  }

  Fail ("UnloadPe of an unknown image");
}


#define EFI_LOAD_ERROR          EFI_ERR(1)
#define EFI_INVALID_PARAMETER   EFI_ERR(2)
#define EFI_OUT_OF_RESOURCES    EFI_ERR(9)
#define EFI_BAD_BUFFER_SIZE     EFI_ERR(4)
#define EFI_BUFFER_TOO_SMALL    EFI_ERR(5)
#define EFI_VOLUME_FULL         EFI_ERR(11)
#define EFI_ACCESS_DENIED       EFI_ERR(15)
#define EFI_ABORTED             EFI_ERR(21)
#define EFI_SECURITY_VIOLATION  EFI_ERR(26)
#define EFI_END_OF_FILE         EFI_ERR(31)

#define FILE_MODE_READ    1ULL
#define FILE_MODE_WRITE   2ULL
#define FILE_MODE_CREATE  0x8000000000000000ULL
#define FILE_READ_ONLY    0x01ULL
#define FILE_INFO_HEADER  0x50

#define HAS_EFI  1
#define HAS_RAN  2

static const GUID  FileInfoGuid = { 0x09576E92, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };

typedef struct {
  uint64_t  Revision;
  void      *GetResetReason;
  void      *ClearResetReason;
} RESET_REASON;

typedef struct {
  char      Name[32];
  uint8_t   *Data;
  size_t    Size;
  uint64_t  Attribute;
} FAKE_FILE;

typedef struct {
  uint64_t   Revision;
  void       *Fn[14];
  FAKE_FILE  *File;
  uint64_t   Position;
  uint64_t   Mode;
  int        Open;
  int        Dirty;
} FAKE_HANDLE;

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
  uint64_t  ImageSize;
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

typedef struct {
  void  *Reset;
  void  *OutputString;
} TEXT_OUTPUT;

typedef enum {
  CLEAR_WORKS,
  CLEAR_FAILS,
  CLEAR_KEEPS_REASON,
} CLEAR_MODE;

typedef enum {
  NO_PAYLOAD,
  FAKE_PAYLOAD,
  HELLO_PAYLOAD,
} PAYLOAD_KIND;

typedef enum {
  INJECT_NONE,
  INJECT_OPEN_PAYLOAD,
  INJECT_GETINFO,
  INJECT_READ,
  INJECT_SHORT_READ,
  INJECT_SETINFO,
  INJECT_RENAME_NOOP,
  INJECT_LOADIMAGE,
  INJECT_SECURITY_VIOLATION,
  INJECT_LOG_WRITE,
  INJECT_START_BEFORE_ENTRY,
  INJECT_RESIDENT,
} INJECT;

typedef struct {
  const char    *Name;
  int           HasProtocol;
  uint64_t      Revision;
  uint32_t      Reason;
  CLEAR_MODE    ClearMode;
  const char    *Volumes[4];
  PAYLOAD_KIND  Payload;
  size_t        PayloadSize;
  uint64_t      PayloadAttribute;
  int           RanExists;
  INJECT        Inject;
  EFI_STATUS    InjectStatus;
  int           InjectAt;
  EFI_STATUS    StartStatus;
  const char    *ExitText;
  EFI_STATUS    ExpectStatus;
  int           ExpectFiles;
  int           ExpectStarted;
  int           ExpectUnloads;
  const char    *ExpectLog;
  int           ExpectResident;
} SCENARIO;

static const SCENARIO  *mScenario;
static uint8_t         *mLauncher;
static uint8_t         *mHello;
static size_t          mHelloSize;
static VOLUME          mVolumes[4];
static int             mVolumeCount;
static int             mOpenVolumes;
static FAKE_FILE       mFiles[8];
static int             mFileCount;
static FAKE_HANDLE     mHandles[32];
static int             mHandleCount;
static int             mUnflushedCloses;
static int             mLogWrites;
static uint8_t         *mPayloadData;
static size_t          mPayloadSize;
static uint32_t        mReason;
static int             mGets;
static int             mClears;
static void            *mPool[64];
static int             mAllocations;
static int             mFrees;
static int             mLoads;
static int             mStarts;
static int             mUnloads;
static int             mStartChecks;
static char            mStartProblem[160];
static void            *mPayloadBase;
static uint64_t        mPayloadImageSize;
static uint8_t         *mPayloadImage;
static uint64_t        mPayloadEntry;
static char            mLongText[20000];
static jmp_buf         mExitJump;
static EFI_STATUS      mExitStatus;
static uint64_t        mExitDataSize;
static CHAR16          *mExitData;
static char            mConOut[256];
static int             mCurrentElReads;
static RESET_REASON    mResetReason;
static LOADED_IMAGE    mLauncherImage;
static LOADED_IMAGE    mPayloadLoadedImage;
static uint8_t         mImageHandle;
static uint8_t         mPayloadHandle;
static TEXT_OUTPUT     mTextOutput;
static void            *mBootServices[0x40];
static uint8_t         mSystemTable[0x78];
static const CHAR16    mVendor[] = { 'H', 'a', 'r', 'n', 'e', 's', 's', 0 };

static void
OnIllegal (int Signal, siginfo_t *Info, void *Context)
{
  ucontext_t  *Uc  = Context;
  uint32_t    Insn = *(uint32_t *)Uc->uc_mcontext.pc;

  if ((Insn & ~0x1FU) == 0xD5384240) {
    if ((Insn & 0x1F) != 31) {
      Uc->uc_mcontext.regs[Insn & 0x1F] = 1 << 2;
    }

    Uc->uc_mcontext.pc += 4;
    mCurrentElReads++;
    return;
  }

  OnFault (Signal, Info, Context);
}

static void
ToAscii (const CHAR16 *Name, char *Out, size_t Size)
{
  size_t  Index;

  for (Index = 0; Index + 1 < Size && Name[Index] != 0; Index++) {
    Out[Index] = (char)Name[Index];
  }

  Out[Index] = 0;
}

static FAKE_FILE *
FindFile (const char *Name)
{
  int  Index;

  for (Index = 0; Index < mFileCount; Index++) {
    if (!strcasecmp (mFiles[Index].Name, Name)) {
      return &mFiles[Index];
    }
  }

  return NULL;
}

static FAKE_FILE *
AddFile (const char *Name, const uint8_t *Data, size_t Size, uint64_t Attribute)
{
  FAKE_FILE  *File = &mFiles[mFileCount++];

  snprintf (File->Name, sizeof (File->Name), "%s", Name);
  File->Data = malloc (Size + 1);
  memcpy (File->Data, Data, Size);
  File->Size      = Size;
  File->Attribute = Attribute;
  return File;
}

static int
IsInject (INJECT Inject)
{
  return mScenario->Inject == Inject;
}

static FAKE_HANDLE *
NewHandle (FAKE_FILE *File, uint64_t Mode);

static EFI_STATUS
FileOpen (FAKE_HANDLE *This, FAKE_HANDLE **New, CHAR16 *Name, uint64_t Mode, uint64_t Attributes)
{
  FAKE_FILE  *File;
  char       Ascii[64];

  if ((This->File != NULL) || !This->Open || (Attributes != 0)) {
    Fail ("Open on a non-root or closed handle");
  }

  ToAscii (Name, Ascii, sizeof (Ascii));
  if (IsInject (INJECT_OPEN_PAYLOAD) && !strcasecmp (Ascii, "payload.efi")) {
    return mScenario->InjectStatus;
  }

  File = FindFile (Ascii);
  if (File == NULL) {
    if ((Mode & FILE_MODE_CREATE) == 0) {
      return EFI_NOT_FOUND;
    }

    File = AddFile (Ascii, (const uint8_t *)"", 0, 0x20);
  }

  if ((Mode & FILE_MODE_WRITE) && (File->Attribute & FILE_READ_ONLY)) {
    return EFI_ACCESS_DENIED;
  }

  *New = NewHandle (File, Mode);
  return EFI_SUCCESS;
}

static EFI_STATUS
FileClose (FAKE_HANDLE *This)
{
  if (!This->Open) {
    Fail ("Close of a closed handle");
  }

  mUnflushedCloses += This->Dirty;
  This->Open = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileRead (FAKE_HANDLE *This, uint64_t *Size, void *Buffer)
{
  size_t  Left;

  if ((This->File == NULL) || !This->Open) {
    Fail ("Read on root or closed handle");
  }

  if (IsInject (INJECT_READ)) {
    return mScenario->InjectStatus;
  }

  Left = This->Position < This->File->Size ? This->File->Size - This->Position : 0;
  if (*Size > Left) {
    *Size = Left;
  }

  if (IsInject (INJECT_SHORT_READ) && (*Size > 1)) {
    *Size -= 1;
  }

  memcpy (Buffer, This->File->Data + This->Position, *Size);
  This->Position += *Size;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileWrite (FAKE_HANDLE *This, uint64_t *Size, void *Buffer)
{
  FAKE_FILE  *File = This->File;

  if ((File == NULL) || !This->Open || !(This->Mode & FILE_MODE_WRITE) || strcmp (File->Name, "toolsfv.log")) {
    Fail ("Write to something other than an open toolsfv.log");
  }

  if (IsInject (INJECT_LOG_WRITE) && (++mLogWrites == mScenario->InjectAt)) {
    return mScenario->InjectStatus;
  }

  if (This->Position > File->Size) {
    This->Position = File->Size;
  }

  File->Data = realloc (File->Data, This->Position + *Size + 1);
  memcpy (File->Data + This->Position, Buffer, *Size);
  This->Position += *Size;
  if (This->Position > File->Size) {
    File->Size = This->Position;
  }

  This->Dirty = 1;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileSetPosition (FAKE_HANDLE *This, uint64_t Position)
{
  if ((This->File == NULL) || !This->Open) {
    Fail ("SetPosition on root or closed handle");
  }

  This->Position = Position == UINT64_MAX ? This->File->Size : Position;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileGetInfo (FAKE_HANDLE *This, const GUID *Type, uint64_t *Size, uint8_t *Buffer)
{
  FAKE_FILE  *File = This->File;
  uint64_t   Needed;
  size_t     Index;

  if ((File == NULL) || !This->Open || memcmp (Type, &FileInfoGuid, sizeof (GUID))) {
    Fail ("GetInfo arguments");
  }

  if (IsInject (INJECT_GETINFO)) {
    return mScenario->InjectStatus;
  }

  Needed = FILE_INFO_HEADER + 2 * (strlen (File->Name) + 1);
  if (*Size < Needed) {
    *Size = Needed;
    return EFI_BUFFER_TOO_SMALL;
  }

  memset (Buffer, 0, Needed);
  *(uint64_t *)(Buffer + 0x00) = Needed;
  *(uint64_t *)(Buffer + 0x08) = File->Size;
  *(uint64_t *)(Buffer + 0x10) = (File->Size + 4095) & ~4095ULL;
  for (Index = 0x18; Index < 0x48; Index += 0x10) {
    *(uint16_t *)(Buffer + Index)     = 2026;
    *(uint8_t *)(Buffer + Index + 2)  = 10;
    *(uint8_t *)(Buffer + Index + 3)  = 25;
  }

  *(uint64_t *)(Buffer + 0x48) = File->Attribute;
  for (Index = 0; File->Name[Index] != 0; Index++) {
    ((CHAR16 *)(Buffer + FILE_INFO_HEADER))[Index] = (CHAR16)File->Name[Index];
  }

  *Size = Needed;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileSetInfo (FAKE_HANDLE *This, const GUID *Type, uint64_t Size, uint8_t *Buffer)
{
  FAKE_FILE  *File = This->File;
  uint8_t    Zero[0x30];
  char       Name[32];

  if ((File == NULL) || !This->Open || memcmp (Type, &FileInfoGuid, sizeof (GUID)) ||
      (Size < FILE_INFO_HEADER + 2) || (*(uint64_t *)Buffer > Size))
  {
    Fail ("SetInfo arguments");
  }

  memset (Zero, 0, sizeof (Zero));
  if (memcmp (Buffer + 0x18, Zero, sizeof (Zero)) || (*(uint64_t *)(Buffer + 0x08) != File->Size) ||
      (*(uint64_t *)(Buffer + 0x48) != File->Attribute))
  {
    Fail ("SetInfo would change times, size or attributes");
  }

  if (!(This->Mode & FILE_MODE_WRITE)) {
    return EFI_ACCESS_DENIED;
  }

  if (IsInject (INJECT_SETINFO)) {
    return mScenario->InjectStatus;
  }

  ToAscii ((CHAR16 *)(Buffer + FILE_INFO_HEADER), Name, sizeof (Name));
  if (strcasecmp (Name, File->Name) && (FindFile (Name) != NULL)) {
    return EFI_ACCESS_DENIED;
  }

  if (!IsInject (INJECT_RENAME_NOOP)) {
    snprintf (File->Name, sizeof (File->Name), "%s", Name);
  }

  This->Dirty = 1;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileFlush (FAKE_HANDLE *This)
{
  if ((This->File == NULL) || !This->Open) {
    Fail ("Flush on root or closed handle");
  }

  This->Dirty = 0;
  return EFI_SUCCESS;
}

static FAKE_HANDLE *
NewHandle (FAKE_FILE *File, uint64_t Mode)
{
  FAKE_HANDLE  *Handle;

  if (mHandleCount == 32) {
    Fail ("too many handles");
  }

  Handle = &mHandles[mHandleCount++];
  memset (Handle, 0, sizeof (*Handle));
  Handle->Revision = 0x20000;
  Handle->Fn[0]    = (void *)FileOpen;
  Handle->Fn[1]    = (void *)FileClose;
  Handle->Fn[3]    = (void *)FileRead;
  Handle->Fn[4]    = (void *)FileWrite;
  Handle->Fn[6]    = (void *)FileSetPosition;
  Handle->Fn[7]    = (void *)FileGetInfo;
  Handle->Fn[8]    = (void *)FileSetInfo;
  Handle->Fn[9]    = (void *)FileFlush;
  Handle->File     = File;
  Handle->Mode     = Mode;
  Handle->Open     = 1;
  return Handle;
}

static int
OpenHandles (void)
{
  int  Index;
  int  Count = 0;

  for (Index = 0; Index < mHandleCount; Index++) {
    Count += mHandles[Index].Open;
  }

  return Count;
}

static EFI_STATUS
OpenVolume (SIMPLE_FS *This, FAKE_HANDLE **Root)
{
  VOLUME  *Volume = (VOLUME *)((uint8_t *)This - offsetof (VOLUME, Fs));

  if (strcmp (Volume->Label, "logfs") || Volume->Removable || !Volume->HasRecord) {
    Fail ("OpenVolume on the wrong volume");
  }

  mOpenVolumes++;
  *Root = NewHandle (NULL, FILE_MODE_READ | FILE_MODE_WRITE);
  return EFI_SUCCESS;
}

static EFI_STATUS
GetResetReason (RESET_REASON *This, uint32_t *Reason, CHAR16 *String, uint32_t *StringSize)
{
  if ((This != &mResetReason) || (String != NULL) || (StringSize != NULL)) {
    Fail ("GetResetReason arguments");
  }

  mGets++;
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
  if (mScenario->ClearMode == CLEAR_FAILS) {
    return EFI_DEVICE_ERROR;
  }

  if (mScenario->ClearMode == CLEAR_WORKS) {
    mReason = 0;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
AllocatePool (int Type, uint64_t Size, void **Buffer)
{
  int  Index;

  if (Type != 4) {
    Fail ("AllocatePool type");
  }

  for (Index = 0; Index < 64 && mPool[Index] != NULL; Index++) {
  }

  if (Index == 64) {
    Fail ("pool table full");
  }

  mPool[Index] = malloc (Size ? Size : 1);
  memset (mPool[Index], 0xAF, Size);
  mAllocations++;
  *Buffer = mPool[Index];
  return EFI_SUCCESS;
}

static EFI_STATUS
FreePool (void *Buffer)
{
  int  Index;

  for (Index = 0; Index < 64 && mPool[Index] != Buffer; Index++) {
  }

  if ((Buffer == NULL) || (Index == 64)) {
    Fail ("FreePool of an unknown buffer");
  }

  free (Buffer);
  mPool[Index] = NULL;
  mFrees++;
  return EFI_SUCCESS;
}

static EFI_STATUS
LocateProtocol (const GUID *Protocol, void *Registration, void **Interface)
{
  if (Registration != NULL) {
    Fail ("LocateProtocol registration");
  }

  if (!memcmp (Protocol, &ResetReasonGuid, sizeof (GUID)) && mScenario->HasProtocol) {
    *Interface = &mResetReason;
    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}

static EFI_STATUS
HandleProtocol (EFI_HANDLE Handle, const GUID *Protocol, void **Interface)
{
  VOLUME  *Volume;

  if ((Handle == &mImageHandle) || (Handle == &mPayloadHandle)) {
    if (memcmp (Protocol, &LoadedImageGuid, sizeof (GUID))) {
      Fail ("HandleProtocol on an image handle");
    }

    if ((Handle == &mPayloadHandle) && (mLoads == mUnloads)) {
      return EFI_INVALID_PARAMETER;
    }

    *Interface = Handle == &mImageHandle ? &mLauncherImage : &mPayloadLoadedImage;
    return EFI_SUCCESS;
  }

  Volume = Handle;
  if ((Volume < mVolumes) || (Volume >= mVolumes + mVolumeCount)) {
    Fail ("HandleProtocol on an unknown handle");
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

  AllocatePool (4, mVolumeCount * sizeof (EFI_HANDLE), (void **)&Handles);
  for (Index = 0; Index < mVolumeCount; Index++) {
    Handles[Index] = &mVolumes[Index];
  }

  *Count  = mVolumeCount;
  *Buffer = Handles;
  return EFI_SUCCESS;
}

static EFI_STATUS
CalculateCrc32 (const uint8_t *Data, uint64_t Size, uint32_t *Crc)
{
  uint32_t  Value = 0xFFFFFFFF;
  uint64_t  Index;
  int       Bit;

  for (Index = 0; Index < Size; Index++) {
    Value ^= Data[Index];
    for (Bit = 0; Bit < 8; Bit++) {
      Value = (Value >> 1) ^ (0xEDB88320 & -(Value & 1));
    }
  }

  *Crc = ~Value;
  return EFI_SUCCESS;
}

static EFI_STATUS
LoadImage (uint8_t BootPolicy, EFI_HANDLE Parent, void *DevicePath, uint8_t *Source, uint64_t Size, EFI_HANDLE *Handle)
{
  if (BootPolicy || (Parent != &mImageHandle) || (DevicePath != NULL) || (Source == NULL) ||
      (Size != mPayloadSize) || memcmp (Source, mPayloadData, Size))
  {
    Fail ("LoadImage arguments or source bytes");
  }

  if (IsInject (INJECT_LOADIMAGE)) {
    return mScenario->InjectStatus;
  }

  mLoads++;
  *Handle = &mPayloadHandle;
  if (mScenario->Payload == HELLO_PAYLOAD) {
    mPayloadImage     = LoadPe ("payload", Source, &mPayloadEntry);
    mPayloadBase      = mPayloadImage;
    mPayloadImageSize = *(uint32_t *)(Source + *(uint32_t *)(Source + 0x3C) + 0x18 + 0x38);
  } else {
    mPayloadBase      = (void *)0x12340000;
    mPayloadImageSize = 0x5000;
  }

  mPayloadLoadedImage.ImageBase = mPayloadBase;
  mPayloadLoadedImage.ImageSize = mPayloadImageSize;
  return IsInject (INJECT_SECURITY_VIOLATION) ? EFI_SECURITY_VIOLATION : EFI_SUCCESS;
}

static EFI_STATUS
UnloadImage (EFI_HANDLE Handle)
{
  if ((Handle != &mPayloadHandle) || (mLoads == mUnloads)) {
    Fail ("UnloadImage of an unknown image");
  }

  mUnloads++;
  if (mPayloadImage != NULL) {
    UnloadPe (mPayloadImage);
    mPayloadImage = NULL;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
Exit (EFI_HANDLE Handle, EFI_STATUS Status, uint64_t Size, CHAR16 *Data)
{
  if (Handle != &mPayloadHandle) {
    Fail ("Exit with a foreign handle");
  }

  mExitStatus   = Status;
  mExitDataSize = 0;
  mExitData     = NULL;
  if (Data != NULL) {
    AllocatePool (4, Size, (void **)&mExitData);
    memcpy (mExitData, Data, Size);
    mExitDataSize = Size;
  }

  longjmp (mExitJump, 1);
}

static void
CheckBeforeStart (void)
{
  FAKE_FILE   *Log = FindFile ("toolsfv.log");
  FAKE_FILE   *Ran = FindFile ("payload.ran");
  const char  *Tail = "starting\r\n";

  mStartChecks++;
  if (FindFile ("payload.efi") != NULL) {
    snprintf (mStartProblem, sizeof (mStartProblem), "payload.efi still exists at StartImage");
  } else if ((Ran == NULL) || (Ran->Size != mPayloadSize) || memcmp (Ran->Data, mPayloadData, mPayloadSize)) {
    snprintf (mStartProblem, sizeof (mStartProblem), "payload.ran missing or different at StartImage");
  } else if (OpenHandles () != 0) {
    snprintf (mStartProblem, sizeof (mStartProblem), "%d file handles open at StartImage", OpenHandles ());
  } else if (mUnflushedCloses != 0) {
    snprintf (mStartProblem, sizeof (mStartProblem), "unflushed close before StartImage");
  } else if ((Log == NULL) || (Log->Size < strlen (Tail)) ||
             memcmp (Log->Data + Log->Size - strlen (Tail), Tail, strlen (Tail)))
  {
    snprintf (mStartProblem, sizeof (mStartProblem), "log does not end with the starting line");
  }
}

static CHAR16 *
ExitDataFromText (const char *Text, uint64_t *Size)
{
  CHAR16  *Data;
  size_t  Length = strlen (Text);
  size_t  Index;

  AllocatePool (4, (Length + 1) * sizeof (CHAR16), (void **)&Data);
  for (Index = 0; Index <= Length; Index++) {
    Data[Index] = (unsigned char)Text[Index];
  }

  *Size = (Length + 1) * sizeof (CHAR16);
  return Data;
}

static EFI_STATUS
StartImage (EFI_HANDLE Handle, uint64_t *ExitDataSize, CHAR16 **ExitData)
{
  EFI_STATUS  (*Entry)(EFI_HANDLE, void *);
  EFI_STATUS  Status;

  if ((Handle != &mPayloadHandle) || (mLoads == mUnloads) || (ExitDataSize == NULL) || (ExitData == NULL)) {
    Fail ("StartImage arguments");
  }

  CheckBeforeStart ();
  mStarts++;
  *ExitDataSize = 0;
  *ExitData     = NULL;
  if (IsInject (INJECT_START_BEFORE_ENTRY)) {
    return mScenario->InjectStatus;
  }

  if (IsInject (INJECT_RESIDENT)) {
    return EFI_SUCCESS;
  }

  if (mScenario->Payload == HELLO_PAYLOAD) {
    Entry = (void *)(mPayloadImage + mPayloadEntry);
    if (setjmp (mExitJump) == 0) {
      Status = Entry (&mPayloadHandle, mSystemTable);
    } else {
      Status        = mExitStatus;
      *ExitDataSize = mExitDataSize;
      *ExitData     = mExitData;
    }
  } else {
    Status = mScenario->StartStatus;
    if (mScenario->ExitText != NULL) {
      *ExitData = ExitDataFromText (mScenario->ExitText, ExitDataSize);
    }
  }

  UnloadImage (Handle);
  return Status;
}

static EFI_STATUS
OutputString (TEXT_OUTPUT *This, CHAR16 *Text)
{
  size_t  Length = strlen (mConOut);

  if (This != &mTextOutput) {
    Fail ("OutputString This");
  }

  ToAscii (Text, mConOut + Length, sizeof (mConOut) - Length);
  return EFI_SUCCESS;
}

static void
AddVolume (const char *Spec)
{
  VOLUME  *Volume = &mVolumes[mVolumeCount++];
  int     Index;

  memset (Volume, 0, sizeof (*Volume));
  Volume->HasRecord             = Spec[0] != '-';
  Volume->Removable             = Spec[0] == 'r';
  Volume->Label                 = Spec + 1;
  Volume->Fs.Revision           = 0x10000;
  Volume->Fs.OpenVolume         = (void *)OpenVolume;
  Volume->BlockIo.Media         = &Volume->Media;
  Volume->Media.RemovableMedia  = (uint8_t)Volume->Removable;
  for (Index = 0; Volume->Label[Index] != 0; Index++) {
    Volume->Entry.PartitionName[Index] = (CHAR16)Volume->Label[Index];
  }
}

static void
Expand (const char *Template, char *Out, size_t Size)
{
  uint32_t  Crc = 0;
  size_t    Used = 0;

  CalculateCrc32 (mPayloadData, mPayloadSize, &Crc);
  while (*Template != 0 && Used + 1 < Size) {
    if (!strncmp (Template, "{IMG}", 5)) {
      Used     += snprintf (Out + Used, Size - Used, "%llX", (unsigned long long)(uintptr_t)mLauncher);
      Template += 5;
    } else if (!strncmp (Template, "{PAY}", 5)) {
      Used     += snprintf (Out + Used, Size - Used, "%llX, 0x%llX", (unsigned long long)(uintptr_t)mPayloadBase,
                            (unsigned long long)mPayloadImageSize);
      Template += 5;
    } else if (!strncmp (Template, "{SIZE}", 6)) {
      Used     += snprintf (Out + Used, Size - Used, "%zu", mPayloadSize);
      Template += 6;
    } else if (!strncmp (Template, "{CRC}", 5)) {
      Used     += snprintf (Out + Used, Size - Used, "%08X", Crc);
      Template += 5;
    } else if (!strncmp (Template, "{LONG}", 6)) {
      memset (Out + Used, 'x', 16384);
      Used     += 16384;
      Template += 6;
    } else {
      Out[Used++] = *Template++;
    }
  }

  Out[Used] = 0;
}

static void
Reset (const SCENARIO *Scenario)
{
  size_t  Index;

  for (Index = 0; Index < (size_t)mFileCount; Index++) {
    free (mFiles[Index].Data);
  }

  free (mPayloadData);
  mScenario        = Scenario;
  mFileCount       = 0;
  mHandleCount     = 0;
  mUnflushedCloses = 0;
  mLogWrites       = 0;
  mVolumeCount     = 0;
  mOpenVolumes     = 0;
  mGets            = 0;
  mClears          = 0;
  mAllocations     = 0;
  mFrees           = 0;
  mLoads           = 0;
  mStarts          = 0;
  mUnloads         = 0;
  mStartChecks     = 0;
  mStartProblem[0] = 0;
  mPayloadBase     = NULL;
  mPayloadImageSize = 0;
  mPayloadEntry    = 0;
  mCurrentElReads  = 0;
  mConOut[0]       = 0;
  mReason          = Scenario->Reason;
  mResetReason.Revision = Scenario->Revision;
  memset (mPool, 0, sizeof (mPool));
  memset (&mPayloadLoadedImage, 0, sizeof (mPayloadLoadedImage));
  for (Index = 0; Index < 4 && Scenario->Volumes[Index] != NULL; Index++) {
    AddVolume (Scenario->Volumes[Index]);
  }

  AddFile ("quest_param", (const uint8_t *)"quest", 5, 0x20);
  if (Scenario->Payload == HELLO_PAYLOAD) {
    mPayloadSize = mHelloSize;
    mPayloadData = malloc (mPayloadSize);
    memcpy (mPayloadData, mHello, mPayloadSize);
  } else {
    mPayloadSize = Scenario->PayloadSize;
    mPayloadData = malloc (mPayloadSize + 1);
    for (Index = 0; Index < mPayloadSize; Index++) {
      mPayloadData[Index] = (uint8_t)(Index * 7 + 3);
    }

    if (mPayloadSize >= 2) {
      memcpy (mPayloadData, "MZ", 2);
    }
  }

  if (Scenario->Payload != NO_PAYLOAD) {
    AddFile ("payload.efi", mPayloadData, mPayloadSize, Scenario->PayloadAttribute ? Scenario->PayloadAttribute : 0x20);
  }

  if (Scenario->RanExists) {
    AddFile ("payload.ran", (const uint8_t *)"previous run", 12, 0x20);
  }
}

static int
RunScenario (const SCENARIO *Scenario, uint64_t Entry)
{
  EFI_STATUS  (*EntryPoint)(EFI_HANDLE, void *) = (void *)(mLauncher + Entry);
  EFI_STATUS  Status;
  FAKE_FILE   *Log;
  FAKE_FILE   *Efi;
  FAKE_FILE   *Ran;
  static char Expected[32768];
  static char Actual[32768];
  int         Files;
  int         Ok;
  char        Why[200];

  Reset (Scenario);
  Status = EntryPoint (&mImageHandle, mSystemTable);

  Log = FindFile ("toolsfv.log");
  Efi = FindFile ("payload.efi");
  Ran = FindFile ("payload.ran");
  Files = (Efi != NULL ? HAS_EFI : 0) | (Ran != NULL ? HAS_RAN : 0);
  snprintf (Actual, sizeof (Actual), "%.*s", Log != NULL ? (int)Log->Size : 0, Log != NULL ? (char *)Log->Data : "");
  Expected[0] = 0;
  if (Scenario->ExpectLog != NULL) {
    Expand (Scenario->ExpectLog, Expected, sizeof (Expected));
  }

  Why[0] = 0;
  if (Status != Scenario->ExpectStatus) {
    snprintf (Why, sizeof (Why), "status %#llx, expected %#llx", (unsigned long long)Status,
              (unsigned long long)Scenario->ExpectStatus);
  } else if (Files != Scenario->ExpectFiles) {
    snprintf (Why, sizeof (Why), "files %d, expected %d", Files, Scenario->ExpectFiles);
  } else if ((Efi != NULL) && ((Efi->Size != mPayloadSize) || memcmp (Efi->Data, mPayloadData, mPayloadSize))) {
    snprintf (Why, sizeof (Why), "payload.efi content changed");
  } else if ((Ran != NULL) && !Scenario->RanExists &&
             ((Ran->Size != mPayloadSize) || memcmp (Ran->Data, mPayloadData, mPayloadSize)))
  {
    snprintf (Why, sizeof (Why), "payload.ran is not the payload");
  } else if ((Ran != NULL) && Scenario->RanExists && ((Ran->Size != 12) || memcmp (Ran->Data, "previous run", 12))) {
    snprintf (Why, sizeof (Why), "previous payload.ran changed");
  } else if ((mStarts != Scenario->ExpectStarted) || (mUnloads != Scenario->ExpectUnloads) ||
             (mLoads - mUnloads != Scenario->ExpectResident))
  {
    snprintf (Why, sizeof (Why), "starts %d unloads %d loads %d", mStarts, mUnloads, mLoads);
  } else if (mStartProblem[0] != 0) {
    snprintf (Why, sizeof (Why), "%s", mStartProblem);
  } else if (mAllocations != mFrees) {
    snprintf (Why, sizeof (Why), "pool leak: %d allocations, %d frees", mAllocations, mFrees);
  } else if ((OpenHandles () != 0) || (mUnflushedCloses != 0)) {
    snprintf (Why, sizeof (Why), "%d handles open, %d unflushed closes", OpenHandles (), mUnflushedCloses);
  } else if ((Scenario->ExpectLog == NULL) && (mOpenVolumes != 0)) {
    snprintf (Why, sizeof (Why), "opened logfs %d times, expected no file system access", mOpenVolumes);
  } else if (strcmp (Actual, Expected)) {
    snprintf (Why, sizeof (Why), "log differs");
  } else if ((Scenario->Payload == HELLO_PAYLOAD) && Scenario->ExpectStarted &&
             (strcmp (mConOut, "toolsfv hello payload: ConOut\r\n") || (mCurrentElReads != 1)))
  {
    snprintf (Why, sizeof (Why), "ConOut '%s', CurrentEL reads %d", mConOut, mCurrentElReads);
  }

  Ok = Why[0] == 0;
  printf ("%s %s: status %#llx, files %d, loads %d, starts %d, unloads %d, pool %d/%d, volumes opened %d%s%s\n",
          Ok ? "ok  " : "FAIL", Scenario->Name, (unsigned long long)Status, Files, mLoads, mStarts, mUnloads,
          mFrees, mAllocations, mOpenVolumes, Ok ? "" : " -- ", Why);
  if (!Ok || (Scenario->Payload == HELLO_PAYLOAD)) {
    printf ("--- log:\n%.2000s--- expected:\n%.2000s---\n", Actual, Expected);
  }

  return Ok;
}

int
main (int Argc, char **Argv)
{
#define L1(Text)  "toolsfv launcher: image 0x{IMG}, reset reason " Text "\r\n"
#define RENAMED   "payload.efi: {SIZE} bytes, crc32 0x{CRC}, renamed to payload.ran\r\n"
#define LOADED    "payload loaded at 0x{PAY} bytes, starting\r\n"
#define QUEST     L1 ("0x41 -> 0x0 (Success)")
  static const SCENARIO  Scenarios[] = {
    { "fake_payload",          1, 0x10002, 0x41, CLEAR_WORKS,        { "-fv", "rlogfs", "nlogfs", "nother" }, FAKE_PAYLOAD,  5000,          0,    0, INJECT_NONE,               0,                      0, EFI_SUCCESS, "done\nline two", EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "payload returned Success, exit data 28 bytes\r\ndone\nline two\r\n" },
    { "hello_payload",         1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            HELLO_PAYLOAD, 0,             0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "payload returned Success, exit data 172 bytes\r\nhello from payload: EL1, firmware Harness 0x00010000, UEFI 0x0002004E, ConOut Success\r\n" },
    { "no_payload",            1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            NO_PAYLOAD,    0,             0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_SUCCESS,            0,                 0, 0, QUEST "no payload.efi\r\n" },
    { "dram_reason",           1, 0x10002, 0x47, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, EFI_ABORTED, NULL,             EFI_SUCCESS,            HAS_RAN,           1, 1, L1 ("0x47 -> 0x0 (Success)") RENAMED LOADED "payload returned Aborted, exit data 0 bytes\r\n" },
    { "normal_boot",           1, 0x10002, 0x14, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_SUCCESS,            HAS_EFI,           0, 0, L1 ("0x14 -> 0x14 (Not started)") },
    { "reason_0x44",           1, 0x10002, 0x44, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_SUCCESS,            HAS_EFI,           0, 0, L1 ("0x44 -> 0x44 (Not started)") },
    { "clear_fails",           1, 0x10002, 0x41, CLEAR_FAILS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_DEVICE_ERROR,       HAS_EFI,           0, 0, NULL },
    { "clear_keeps_reason",    1, 0x10002, 0x41, CLEAR_KEEPS_REASON, { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_DEVICE_ERROR,       HAS_EFI,           0, 0, NULL },
    { "old_revision",          1, 0x10001, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_UNSUPPORTED,        HAS_EFI,           0, 0, NULL },
    { "no_protocol",           0, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_NOT_FOUND,          HAS_EFI,           0, 0, NULL },
    { "two_logfs",             1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs", "nlogfs" },                  FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_NOT_FOUND,          HAS_EFI,           0, 0, NULL },
    { "only_removable",        1, 0x10002, 0x41, CLEAR_WORKS,        { "rlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_NOT_FOUND,          HAS_EFI,           0, 0, NULL },
    { "ran_exists",            1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    1, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_ACCESS_DENIED,      HAS_EFI | HAS_RAN, 0, 0, QUEST "payload.efi: rename to payload.ran failed (Access Denied), not started\r\n" },
    { "read_only_payload",     1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0x21, 0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_ACCESS_DENIED,      HAS_EFI,           0, 0, QUEST "payload.efi: open failed (Access Denied), not started\r\n" },
    { "open_fails",            1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_OPEN_PAYLOAD,       EFI_DEVICE_ERROR,       0, 0,           NULL,             EFI_DEVICE_ERROR,       HAS_EFI,           0, 0, QUEST "payload.efi: open failed (Device Error), not started\r\n" },
    { "getinfo_fails",         1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_GETINFO,            EFI_DEVICE_ERROR,       0, 0,           NULL,             EFI_DEVICE_ERROR,       HAS_EFI,           0, 0, QUEST "payload.efi: GetInfo failed (Device Error), not started\r\n" },
    { "read_fails",            1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_READ,               EFI_DEVICE_ERROR,       0, 0,           NULL,             EFI_DEVICE_ERROR,       HAS_EFI,           0, 0, QUEST "payload.efi: read failed (Device Error), not started\r\n" },
    { "short_read",            1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_SHORT_READ,         0,                      0, 0,           NULL,             EFI_END_OF_FILE,        HAS_EFI,           0, 0, QUEST "payload.efi: read failed (End of File), not started\r\n" },
    { "empty_payload",         1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  0,             0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_BAD_BUFFER_SIZE,    HAS_EFI,           0, 0, QUEST "payload.efi: read failed (Bad Buffer Size), not started\r\n" },
    { "too_big_payload",       1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  (4 << 20) + 1, 0,    0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_BAD_BUFFER_SIZE,    HAS_EFI,           0, 0, QUEST "payload.efi: read failed (Bad Buffer Size), not started\r\n" },
    { "max_size_payload",      1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  4 << 20,       0,    0, INJECT_NONE,               0,                      0, EFI_SUCCESS, NULL,             EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "payload returned Success, exit data 0 bytes\r\n" },
    { "payload_is_directory",  1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0x30, 0, INJECT_NONE,               0,                      0, 0,           NULL,             EFI_BAD_BUFFER_SIZE,    HAS_EFI,           0, 0, QUEST "payload.efi: read failed (Bad Buffer Size), not started\r\n" },
    { "setinfo_fails",         1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_SETINFO,            EFI_VOLUME_FULL,        0, 0,           NULL,             EFI_VOLUME_FULL,        HAS_EFI,           0, 0, QUEST "payload.efi: rename to payload.ran failed (Volume Full), not started\r\n" },
    { "rename_noop",           1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_RENAME_NOOP,        0,                      0, 0,           NULL,             EFI_ABORTED,            HAS_EFI,           0, 0, QUEST "payload.efi: rename to payload.ran failed (Aborted), not started\r\n" },
    { "loadimage_fails",       1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_LOADIMAGE,          EFI_LOAD_ERROR,         0, 0,           NULL,             EFI_LOAD_ERROR,         HAS_RAN,           0, 0, QUEST RENAMED "LoadImage failed (Load Error), not started\r\n" },
    { "security_violation",    1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_SECURITY_VIOLATION, 0,                      0, 0,           NULL,             EFI_SECURITY_VIOLATION, HAS_RAN,           0, 1, QUEST RENAMED "LoadImage failed (Security Violation), not started\r\n" },
    { "exit_data_sanitized",   1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, EFI_ABORTED, "a\tb\x01" "c\xff", EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "payload returned Aborted, exit data 14 bytes\r\na?b?c?\r\n" },
    { "exit_data_truncated",   1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_NONE,               0,                      0, EFI_SUCCESS, mLongText,        EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "payload returned Success, exit data 40000 bytes\r\n{LONG}\r\n" },
    { "start_before_entry",    1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_START_BEFORE_ENTRY, EFI_OUT_OF_RESOURCES,   0, 0,           NULL,             EFI_SUCCESS,            HAS_RAN,           1, 1, QUEST RENAMED LOADED "StartImage failed (Out of Resources) before the entry point, payload unloaded\r\n" },
    { "resident_driver",       1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_RESIDENT,           0,                      0, 0,           NULL,             EFI_SUCCESS,            HAS_RAN,           1, 0, QUEST RENAMED LOADED "payload returned Success, exit data 0 bytes\r\n", 1 },
    { "first_log_write_fails", 1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_LOG_WRITE,          EFI_VOLUME_FULL,        1, 0,           NULL,             EFI_VOLUME_FULL,        HAS_EFI,           0, 0, "" },
    { "renamed_log_fails",     1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_LOG_WRITE,          EFI_VOLUME_FULL,        2, 0,           NULL,             EFI_VOLUME_FULL,        HAS_RAN,           0, 0, QUEST },
    { "starting_log_fails",    1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_LOG_WRITE,          EFI_VOLUME_FULL,        3, 0,           NULL,             EFI_VOLUME_FULL,        HAS_RAN,           0, 1, QUEST RENAMED },
    { "result_log_fails",      1, 0x10002, 0x41, CLEAR_WORKS,        { "nlogfs" },                            FAKE_PAYLOAD,  64,            0,    0, INJECT_LOG_WRITE,          EFI_VOLUME_FULL,        4, EFI_SUCCESS, "lost",           EFI_VOLUME_FULL,        HAS_RAN,           1, 1, QUEST RENAMED LOADED },
  };
  uint8_t          *Data;
  size_t           Size;
  uint64_t         Entry;
  size_t           Index;
  int              Failed;
  struct sigaction Action;

  if (Argc != 3) {
    fprintf (stderr, "usage: %s ToolsFvLauncherDxe.efi HelloPayload.efi\n", Argv[0]);
    return 2;
  }

  InstallFaultHandlers ();
  memset (&Action, 0, sizeof (Action));
  Action.sa_sigaction = OnIllegal;
  Action.sa_flags     = SA_SIGINFO;
  sigaction (SIGILL, &Action, NULL);

  Data      = ReadFile (Argv[1], &Size);
  mLauncher = LoadPe ("launcher", Data, &Entry);
  mHello    = ReadFile (Argv[2], &mHelloSize);
  printf ("loaded %s at %p, entry +%#llx; payload %s, %zu bytes\n", Argv[1], mLauncher, (unsigned long long)Entry,
          Argv[2], mHelloSize);

  mLauncherImage.ImageBase      = mLauncher;
  mResetReason.GetResetReason   = (void *)GetResetReason;
  mResetReason.ClearResetReason = (void *)ClearResetReason;
  mTextOutput.OutputString      = (void *)OutputString;
  mBootServices[0x40 / 8]       = (void *)AllocatePool;
  mBootServices[0x48 / 8]       = (void *)FreePool;
  mBootServices[0x98 / 8]       = (void *)HandleProtocol;
  mBootServices[0xC8 / 8]       = (void *)LoadImage;
  mBootServices[0xD0 / 8]       = (void *)StartImage;
  mBootServices[0xD8 / 8]       = (void *)Exit;
  mBootServices[0xE0 / 8]       = (void *)UnloadImage;
  mBootServices[0x138 / 8]      = (void *)LocateHandleBuffer;
  mBootServices[0x140 / 8]      = (void *)LocateProtocol;
  mBootServices[0x158 / 8]      = (void *)CalculateCrc32;
  *(uint32_t *)(mSystemTable + 0x08)      = 0x2004E;
  *(const CHAR16 **)(mSystemTable + 0x18) = mVendor;
  *(uint32_t *)(mSystemTable + 0x20)      = 0x10000;
  *(void **)(mSystemTable + 0x40)         = &mTextOutput;
  *(void **)(mSystemTable + 0x60)         = mBootServices;

  memset (mLongText, 'x', sizeof (mLongText) - 1);

  Failed = 0;
  for (Index = 0; Index < sizeof (Scenarios) / sizeof (Scenarios[0]); Index++) {
    Failed += !RunScenario (&Scenarios[Index], Entry);
  }

  printf ("%s\n", Failed ? "FAILED" : "all scenarios passed");
  return Failed != 0;
}
