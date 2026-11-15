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

#define EFI_ERR(x)              (0x8000000000000000ULL | (x))
#define EFI_SUCCESS             0
#define EFI_LOAD_ERROR          EFI_ERR(1)
#define EFI_INVALID_PARAMETER   EFI_ERR(2)
#define EFI_UNSUPPORTED         EFI_ERR(3)
#define EFI_BAD_BUFFER_SIZE     EFI_ERR(4)
#define EFI_BUFFER_TOO_SMALL    EFI_ERR(5)
#define EFI_NOT_READY           EFI_ERR(6)
#define EFI_DEVICE_ERROR        EFI_ERR(7)
#define EFI_OUT_OF_RESOURCES    EFI_ERR(9)
#define EFI_VOLUME_FULL         EFI_ERR(11)
#define EFI_NOT_FOUND           EFI_ERR(14)
#define EFI_ACCESS_DENIED       EFI_ERR(15)
#define EFI_ABORTED             EFI_ERR(21)
#define EFI_SECURITY_VIOLATION  EFI_ERR(26)
#define EFI_END_OF_FILE         EFI_ERR(31)

typedef struct {
  uint32_t  Data1;
  uint16_t  Data2;
  uint16_t  Data3;
  uint8_t   Data4[8];
} GUID;

static const GUID  ResetReasonGuid     = { 0xA022155A, 0x4828, 0x4535, { 0xA4, 0x99, 0x11, 0xF1, 0x52, 0x40, 0xB9, 0x1B } };
static const GUID  PwrOnGuid           = { 0x9BA45B66, 0xEFA4, 0x441C, { 0xA3, 0xE4, 0xED, 0x22, 0x24, 0x78, 0x6B, 0xE2 } };
static const GUID  PartitionRecordGuid = { 0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D } };
static const GUID  SimpleFsGuid        = { 0x964E5B22, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const GUID  BlockIoGuid         = { 0x964E5B21, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const GUID  LoadedImageGuid     = { 0x5B1B31A1, 0x9562, 0x11D2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static const GUID  TextInExGuid        = { 0xDD9E7534, 0x7762, 0x4698, { 0x8C, 0x14, 0xF5, 0x85, 0x17, 0xA6, 0x25, 0xAA } };
static const GUID  HobListGuid         = { 0x7739F24C, 0x93D7, 0x11D4, { 0x9A, 0x3A, 0x00, 0x90, 0x27, 0x3F, 0xC1, 0x4D } };
static const GUID  InfoBlkGuid         = { 0x90A49AFD, 0x422F, 0x08AE, { 0x96, 0x11, 0xE7, 0x88, 0xD3, 0x80, 0x48, 0x45 } };
static const GUID  ShLibGuid           = { 0xBEDAEABC, 0x5E70, 0x4D66, { 0x97, 0x33, 0x21, 0x3D, 0x07, 0x2B, 0x9D, 0x04 } };
static const GUID  OtherHobGuid        = { 0x11111111, 0x2222, 0x3333, { 0x44, 0x44, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55 } };
static const GUID  FileInfoGuid        = { 0x09576E92, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };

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
  uint32_t       Pe;
  uint32_t       ImageSize;
  uint16_t       Sections;
  const uint8_t  *Section;
  uint8_t        *Image;
  uint32_t       RelocRva;
  uint32_t       RelocSize;
  uint32_t       Offset;
  int            Index;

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

#define FILE_MODE_READ    1ULL
#define FILE_MODE_WRITE   2ULL
#define FILE_MODE_CREATE  0x8000000000000000ULL
#define FILE_READ_ONLY    0x01ULL
#define FILE_INFO_HEADER  0x50

#define QUEST_SIZE     0x1E8
#define QUEST_VERSION  0x00
#define QUEST_STEP     0x28
#define QUEST_HLOS     0x30
#define QUEST_QUEFI    0x34
#define QUEST_IMPORT   0xE8
#define FAKE_COUNTER   0x1234ABCDULL
#define BLOCK_SIZE     4096

typedef struct {
  uint64_t  Revision;
  void      *GetResetReason;
  void      *ClearResetReason;
} RESET_REASON;

typedef struct {
  uint64_t  Revision;
  void      *Reserved[4];
  void      *SetSpareReg;
} PWRON;

typedef struct {
  void  *Reset;
  void  *ReadKeyStrokeEx;
  void  *WaitForKeyEx;
  void  *SetState;
  void  *RegisterKeyNotify;
  void  *UnregisterKeyNotify;
} TEXT_INPUT_EX;

typedef struct {
  uint16_t  ScanCode;
  CHAR16    UnicodeChar;
  uint32_t  KeyShiftState;
  uint8_t   KeyToggleState;
} KEY_DATA;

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
  uint8_t   MediaPresent;
  uint8_t   LogicalPartition;
  uint8_t   ReadOnly;
  uint8_t   WriteCaching;
  uint32_t  BlockSize;
  uint32_t  IoAlign;
  uint64_t  LastBlock;
} MEDIA;

typedef struct {
  uint64_t  Revision;
  MEDIA     *Media;
  void      *Reset;
  void      *ReadBlocks;
  void      *WriteBlocks;
  void      *FlushBlocks;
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
  int              HasFs;
  SIMPLE_FS        Fs;
  BLOCK_IO         BlockIo;
  MEDIA            Media;
  PARTITION_ENTRY  Entry;
} VOLUME;

typedef struct {
  void  *Reset;
  void  *OutputString;
} TEXT_OUTPUT;

typedef struct {
  GUID  Guid;
  void  *Table;
} CONFIG_TABLE;

typedef struct {
  uint8_t   Reserved[0x38];
  char      *LogBuffer;
  uint64_t  LogBufferSize;
} INFO_BLK;

typedef struct {
  uint32_t    Version;
  void        *InstallLib;
  EFI_STATUS  (*LoadLib)(const char *Name, uint32_t Version, void **Interface);
} SHLIB_LOADER;

typedef struct {
  uint32_t  Version;
  void      *Initialize;
  uint64_t  (*Write)(uint8_t *Buffer, uint64_t Size, uint32_t Flags);
} SERIAL_PORT_LIB;

typedef enum {
  SERIAL_WORKS,
  SERIAL_NO_HOB,
  SERIAL_NULL_LOADER,
  SERIAL_NO_LOAD,
  SERIAL_LOAD_FAILS,
  SERIAL_NO_WRITE,
} SERIAL_MODE;

typedef enum {
  CLEAR_WORKS,
  CLEAR_FAILS,
  CLEAR_KEEPS_REASON,
} CLEAR_MODE;

typedef enum {
  FAKE_PAYLOAD,
  NO_PAYLOAD,
  HELLO_PAYLOAD,
} PAYLOAD_KIND;

typedef enum {
  CONIN_WORKS,
  CONIN_MISSING,
  CONIN_FAILS,
} CONIN_MODE;

typedef enum {
  LOG_BEFORE,
  LOG_AFTER,
  LOG_AT_END,
  LOG_NO_LINE,
  LOG_NO_HOB,
} LOG_MODE;

typedef enum {
  QUEST_FILE_ARMED,
  QUEST_FILE_VERSION0,
  QUEST_FILE_STEP0,
  QUEST_FILE_HLOS,
  QUEST_FILE_SHORT,
  QUEST_FILE_MISSING,
} QUEST_MODE;

typedef enum {
  INJECT_NONE,
  INJECT_OPEN_PAYLOAD,
  INJECT_GETINFO,
  INJECT_READ,
  INJECT_SHORT_READ,
  INJECT_LOADIMAGE,
  INJECT_SECURITY_VIOLATION,
  INJECT_START_BEFORE_ENTRY,
  INJECT_RESIDENT,
  INJECT_NO_CONOUT,
  INJECT_MISC_READ,
  INJECT_QUEST_WRITE,
  INJECT_QUEST_LOST,
} INJECT;

typedef struct {
  const char    *Name;
  int           NoResetReason;
  uint64_t      Revision;
  uint32_t      Reason;
  CLEAR_MODE    ClearMode;
  const char    *Volumes[4];
  PAYLOAD_KIND  Payload;
  long          PayloadSize;
  uint64_t      PayloadAttribute;
  int           RanExists;
  uint16_t      Keys;
  CONIN_MODE    ConIn;
  const char    *Bcb;
  LOG_MODE      Log;
  const char    *LogReason;
  SERIAL_MODE   Serial;
  int           NoConsoleLog;
  QUEST_MODE    Quest;
  int           NoPwrOn;
  INJECT        Inject;
  EFI_STATUS    InjectStatus;
  EFI_STATUS    StartStatus;
  const char    *ExitText;
  EFI_STATUS    ExpectStatus;
  int           ExpectOpens;
  int           ExpectStarted;
  int           ExpectUnloads;
  int           ExpectResident;
  int           ExpectRearmed;
  uint32_t      ExpectWriteBack;
  const char    *ExpectOutput;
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
static uint8_t         *mPayloadData;
static size_t          mPayloadSize;
static uint8_t         mQuestOriginal[QUEST_SIZE];
static size_t          mQuestSize;
static uint32_t        mReason;
static void            *mPool[64];
static int             mAllocations;
static int             mFrees;
static void            *mPages[8];
static int             mPageAllocations;
static int             mPageFrees;
static int             mLoads;
static int             mStarts;
static int             mUnloads;
static char            mStartProblem[160];
static void            *mPayloadBase;
static uint64_t        mPayloadImageSize;
static uint8_t         *mPayloadImage;
static uint64_t        mPayloadEntry;
static jmp_buf         mExitJump;
static EFI_STATUS      mExitStatus;
static uint64_t        mExitDataSize;
static CHAR16          *mExitData;
static char            mOutput[4096];
static char            mRamLog[16384];
static int             mConsoleWrites;
static int             mSerialWrites;
static int             mLibraryLoads;
static SHLIB_LOADER    mShLibLoader;
static SERIAL_PORT_LIB mSerialPort;
static int             mCurrentElReads;
static int             mConInOpens;
static int             mConInCloses;
static int             mConInReads;
static int             mKeyArmed;
static int             mSpareWrites;
static uint8_t         mSpareValue;
static int             mMiscReads;
static RESET_REASON    mResetReason;
static PWRON           mPwrOn;
static TEXT_INPUT_EX   mTextInEx;
static LOADED_IMAGE    mLauncherImage;
static LOADED_IMAGE    mPayloadLoadedImage;
static INFO_BLK        mInfoBlk;
static uint64_t        mHobList[16];
static CONFIG_TABLE    mConfigTable;
static uint8_t         mImageHandle;
static uint8_t         mPayloadHandle;
static uint8_t         mConInHandle;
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

  if ((Insn & ~0x1FU) == 0xD53BE020) {
    if ((Insn & 0x1F) != 31) {
      Uc->uc_mcontext.regs[Insn & 0x1F] = FAKE_COUNTER;
    }

    Uc->uc_mcontext.pc += 4;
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
  if (strcmp (Ascii, "payload.efi") && strcmp (Ascii, "quest_param")) {
    Fail ("Open of a file other than payload.efi or quest_param");
  }

  if (!strcmp (Ascii, "payload.efi") && (Mode != FILE_MODE_READ)) {
    Fail ("payload.efi opened for writing");
  }

  if (IsInject (INJECT_OPEN_PAYLOAD) && !strcmp (Ascii, "payload.efi")) {
    return mScenario->InjectStatus;
  }

  if (Mode & FILE_MODE_CREATE) {
    Fail ("Open with create");
  }

  File = FindFile (Ascii);
  if (File == NULL) {
    return EFI_NOT_FOUND;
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

  if (IsInject (INJECT_READ) && !strcmp (This->File->Name, "payload.efi")) {
    return mScenario->InjectStatus;
  }

  Left = This->Position < This->File->Size ? This->File->Size - This->Position : 0;
  if (*Size > Left) {
    *Size = Left;
  }

  if (IsInject (INJECT_SHORT_READ) && !strcmp (This->File->Name, "payload.efi") && (*Size > 1)) {
    *Size -= 1;
  }

  memcpy (Buffer, This->File->Data + This->Position, *Size);
  This->Position += *Size;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileWrite (FAKE_HANDLE *This, uint64_t *Size, const void *Buffer)
{
  if ((This->File == NULL) || !This->Open || strcmp (This->File->Name, "quest_param") ||
      !(This->Mode & FILE_MODE_WRITE) || (This->Position != QUEST_QUEFI) || (*Size != 4))
  {
    Fail ("Write other than the 4 bytes of QuefiRemainedCount in quest_param");
  }

  if (IsInject (INJECT_QUEST_WRITE)) {
    return mScenario->InjectStatus;
  }

  if (!IsInject (INJECT_QUEST_LOST)) {
    memcpy (This->File->Data + This->Position, Buffer, 4);
  }

  This->Position += 4;
  This->Dirty     = 1;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileSetPosition (FAKE_HANDLE *This, uint64_t Position)
{
  if ((This->File == NULL) || !This->Open) {
    Fail ("SetPosition on root or closed handle");
  }

  This->Position = Position;
  return EFI_SUCCESS;
}

static EFI_STATUS
FileUnexpected (void)
{
  Fail ("file protocol call other than Open, Close, Read, Write, SetPosition, GetInfo or Flush");
  return EFI_UNSUPPORTED;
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
    *(uint16_t *)(Buffer + Index)    = 2026;
    *(uint8_t *)(Buffer + Index + 2) = 10;
    *(uint8_t *)(Buffer + Index + 3) = 25;
  }

  *(uint64_t *)(Buffer + 0x48) = File->Attribute;
  for (Index = 0; File->Name[Index] != 0; Index++) {
    ((CHAR16 *)(Buffer + FILE_INFO_HEADER))[Index] = (CHAR16)File->Name[Index];
  }

  *Size = Needed;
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
  int          Index;

  if (mHandleCount == 32) {
    Fail ("too many handles");
  }

  Handle = &mHandles[mHandleCount++];
  memset (Handle, 0, sizeof (*Handle));
  for (Index = 0; Index < 14; Index++) {
    Handle->Fn[Index] = (void *)FileUnexpected;
  }

  Handle->Revision = 0x20000;
  Handle->Fn[0]    = (void *)FileOpen;
  Handle->Fn[1]    = (void *)FileClose;
  Handle->Fn[3]    = (void *)FileRead;
  Handle->Fn[4]    = (void *)FileWrite;
  Handle->Fn[6]    = (void *)FileSetPosition;
  Handle->Fn[7]    = (void *)FileGetInfo;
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

  if (strcmp (Volume->Label, "logfs") || Volume->Removable || !Volume->HasRecord || !Volume->HasFs) {
    Fail ("OpenVolume on the wrong volume");
  }

  mOpenVolumes++;
  *Root = NewHandle (NULL, FILE_MODE_READ | FILE_MODE_WRITE);
  return EFI_SUCCESS;
}

static EFI_STATUS
ReadBlocks (BLOCK_IO *This, uint32_t MediaId, uint64_t Lba, uint64_t Size, uint8_t *Buffer)
{
  VOLUME  *Volume = (VOLUME *)((uint8_t *)This - offsetof (VOLUME, BlockIo));

  if (strcmp (Volume->Label, "misc") || (MediaId != Volume->Media.MediaId) || (Lba != 0) ||
      (Size != Volume->Media.BlockSize) || ((uintptr_t)Buffer & 4095))
  {
    Fail ("ReadBlocks other than block 0 of misc into a page");
  }

  mMiscReads++;
  if (IsInject (INJECT_MISC_READ)) {
    return mScenario->InjectStatus;
  }

  memset (Buffer, 0, Size);
  if (mScenario->Bcb != NULL) {
    memcpy (Buffer, mScenario->Bcb, strlen (mScenario->Bcb));
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
BlockIoUnexpected (void)
{
  Fail ("block I/O call other than ReadBlocks");
  return EFI_UNSUPPORTED;
}

static EFI_STATUS
GetResetReason (RESET_REASON *This, uint32_t *Reason, CHAR16 *String, uint32_t *StringSize)
{
  if ((This != &mResetReason) || (String != NULL) || (StringSize != NULL)) {
    Fail ("GetResetReason arguments");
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

  if (mScenario->ClearMode == CLEAR_FAILS) {
    return EFI_DEVICE_ERROR;
  }

  if (mScenario->ClearMode == CLEAR_WORKS) {
    mReason = 0;
  }

  return EFI_SUCCESS;
}

static EFI_STATUS
SetSpareReg (uint32_t Pmic, uint32_t Reg, uint8_t Value, uint8_t Mask)
{
  if ((Pmic != 0) || (Reg != 3) || (Mask != 0xFE) || (Value & 1)) {
    Fail ("SetSpareReg arguments");
  }

  mSpareWrites++;
  mSpareValue = Value;
  return EFI_SUCCESS;
}

static EFI_STATUS
InputReset (TEXT_INPUT_EX *This, uint8_t Extended)
{
  if ((This != &mTextInEx) || Extended || (mConInOpens == mConInCloses)) {
    Fail ("Reset of console input");
  }

  mKeyArmed = 1;
  return EFI_SUCCESS;
}

static EFI_STATUS
ReadKeyStrokeEx (TEXT_INPUT_EX *This, KEY_DATA *Key)
{
  if ((This != &mTextInEx) || (Key == NULL) || (mConInOpens == mConInCloses)) {
    Fail ("ReadKeyStrokeEx arguments");
  }

  mConInReads++;
  if (mScenario->ConIn == CONIN_FAILS) {
    return EFI_DEVICE_ERROR;
  }

  if ((mScenario->Keys == 0) || !mKeyArmed) {
    return EFI_NOT_READY;
  }

  mKeyArmed           = 0;
  Key->ScanCode       = mScenario->Keys;
  Key->UnicodeChar    = 0;
  Key->KeyShiftState  = 0;
  Key->KeyToggleState = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS
InputUnexpected (void)
{
  Fail ("console input call other than Reset or ReadKeyStrokeEx");
  return EFI_UNSUPPORTED;
}

static EFI_STATUS
OpenProtocol (EFI_HANDLE Handle, const GUID *Protocol, void **Interface, EFI_HANDLE Agent, EFI_HANDLE Controller,
              uint32_t Attributes)
{
  if ((Handle != &mConInHandle) || memcmp (Protocol, &TextInExGuid, sizeof (GUID)) || (Agent != &mImageHandle) ||
      (Controller != NULL) || (Attributes != 2))
  {
    Fail ("OpenProtocol arguments");
  }

  if (mScenario->ConIn == CONIN_MISSING) {
    return EFI_UNSUPPORTED;
  }

  mConInOpens++;
  *Interface = &mTextInEx;
  return EFI_SUCCESS;
}

static EFI_STATUS
CloseProtocol (EFI_HANDLE Handle, const GUID *Protocol, EFI_HANDLE Agent, EFI_HANDLE Controller)
{
  if ((Handle != &mConInHandle) || memcmp (Protocol, &TextInExGuid, sizeof (GUID)) || (Agent != &mImageHandle) ||
      (Controller != NULL) || (mConInOpens == mConInCloses))
  {
    Fail ("CloseProtocol arguments");
  }

  mConInCloses++;
  return EFI_SUCCESS;
}

static EFI_STATUS
Stall (uint64_t Microseconds)
{
  if (Microseconds > 100000) {
    Fail ("Stall over 100 ms");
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
AllocatePages (int Type, int MemoryType, uint64_t Pages, uint64_t *Memory)
{
  int  Index;

  if ((Type != 0) || (MemoryType != 4) || (Pages == 0) || (Pages > 16)) {
    Fail ("AllocatePages arguments");
  }

  for (Index = 0; Index < 8 && mPages[Index] != NULL; Index++) {
  }

  if (Index == 8) {
    Fail ("page table full");
  }

  mPages[Index] = aligned_alloc (4096, Pages * 4096);
  memset (mPages[Index], 0xAF, Pages * 4096);
  mPageAllocations++;
  *Memory = (uint64_t)(uintptr_t)mPages[Index];
  return EFI_SUCCESS;
}

static EFI_STATUS
FreePages (uint64_t Memory, uint64_t Pages)
{
  int  Index;

  for (Index = 0; Index < 8 && mPages[Index] != (void *)(uintptr_t)Memory; Index++) {
  }

  if ((Memory == 0) || (Index == 8) || (Pages != 1)) {
    Fail ("FreePages of unknown pages");
  }

  free (mPages[Index]);
  mPages[Index] = NULL;
  mPageFrees++;
  return EFI_SUCCESS;
}

static EFI_STATUS
LocateProtocol (const GUID *Protocol, void *Registration, void **Interface)
{
  if (Registration != NULL) {
    Fail ("LocateProtocol registration");
  }

  if (!memcmp (Protocol, &ResetReasonGuid, sizeof (GUID)) && !mScenario->NoResetReason) {
    *Interface = &mResetReason;
    return EFI_SUCCESS;
  }

  if (!memcmp (Protocol, &PwrOnGuid, sizeof (GUID)) && !mScenario->NoPwrOn) {
    *Interface = &mPwrOn;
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

  if (!memcmp (Protocol, &SimpleFsGuid, sizeof (GUID)) && Volume->HasFs) {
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
  int         Fs;
  int         Index;
  int         Found;

  Fs = !memcmp (Protocol, &SimpleFsGuid, sizeof (GUID));
  if ((SearchType != 2) || (!Fs && memcmp (Protocol, &BlockIoGuid, sizeof (GUID))) || (SearchKey != NULL)) {
    Fail ("LocateHandleBuffer arguments");
  }

  for (Index = 0, Found = 0; Index < mVolumeCount; Index++) {
    Found += Fs ? mVolumes[Index].HasFs : mVolumes[Index].HasRecord;
  }

  if (Found == 0) {
    return EFI_NOT_FOUND;
  }

  AllocatePool (4, Found * sizeof (EFI_HANDLE), (void **)&Handles);
  for (Index = 0, Found = 0; Index < mVolumeCount; Index++) {
    if (Fs ? mVolumes[Index].HasFs : mVolumes[Index].HasRecord) {
      Handles[Found++] = &mVolumes[Index];
    }
  }

  *Count  = Found;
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

static int
QuestRearmed (void)
{
  FAKE_FILE  *Quest = FindFile ("quest_param");

  return (Quest != NULL) && (Quest->Size == QUEST_SIZE) && (*(uint32_t *)(Quest->Data + QUEST_QUEFI) == 3);
}

static void
CheckBeforeStart (void)
{
  FAKE_FILE   *Efi   = FindFile ("payload.efi");
  const char  *Tail  = "starting\r\n";
  size_t      Length = strlen (mOutput);

  if ((Efi == NULL) || (Efi->Size != mPayloadSize) || memcmp (Efi->Data, mPayloadData, mPayloadSize)) {
    snprintf (mStartProblem, sizeof (mStartProblem), "payload.efi missing or changed at StartImage");
  } else if (QuestRearmed () != mScenario->ExpectRearmed) {
    snprintf (mStartProblem, sizeof (mStartProblem), "quest_param re-armed %d at StartImage", QuestRearmed ());
  } else if (OpenHandles () != 0) {
    snprintf (mStartProblem, sizeof (mStartProblem), "%d file handles open at StartImage", OpenHandles ());
  } else if (mUnflushedCloses != 0) {
    snprintf (mStartProblem, sizeof (mStartProblem), "unflushed close before StartImage");
  } else if ((mConInOpens != mConInCloses) || !mKeyArmed) {
    snprintf (mStartProblem, sizeof (mStartProblem), "console input open or not reset at StartImage");
  } else if ((mScenario->Serial == SERIAL_WORKS) && (mScenario->Log != LOG_NO_HOB) &&
             ((Length < strlen (Tail)) || strcmp (mOutput + Length - strlen (Tail), Tail)))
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
  size_t  Length = strlen (mOutput);
  size_t  Logged = strlen (mRamLog);

  if (This != &mTextOutput) {
    Fail ("OutputString This");
  }

  mConsoleWrites++;
  ToAscii (Text, mOutput + Length, sizeof (mOutput) - Length);
  if (!mScenario->NoConsoleLog) {
    ToAscii (Text, mRamLog + Logged, sizeof (mRamLog) / 2 - Logged);
  }

  return EFI_SUCCESS;
}

static uint64_t
SerialWrite (uint8_t *Buffer, uint64_t Size, uint32_t Flags)
{
  size_t  Length = strlen (mOutput);
  size_t  Logged = strlen (mRamLog);

  if ((Flags != 0) || (memchr (Buffer, 0, Size) != NULL) ||
      (Size >= sizeof (mOutput) - Length) || (Size >= sizeof (mRamLog) / 2 - Logged))
  {
    Fail ("SerialPort Lib Write arguments");
  }

  mSerialWrites++;
  memcpy (mOutput + Length, Buffer, Size);
  mOutput[Length + Size] = 0;
  memcpy (mRamLog + Logged, Buffer, Size);
  mRamLog[Logged + Size] = 0;
  return Size;
}

static EFI_STATUS
LoadLibrary (const char *Name, uint32_t Version, void **Interface)
{
  if ((strcmp (Name, "SerialPort Lib") != 0) || (Version != 0) || (Interface == NULL)) {
    Fail ("shared-library lookup arguments");
  }

  mLibraryLoads++;
  *Interface = &mSerialPort;
  return mScenario->Serial == SERIAL_LOAD_FAILS ? EFI_NOT_FOUND : EFI_SUCCESS;
}

static void
AddVolume (const char *Spec)
{
  VOLUME  *Volume = &mVolumes[mVolumeCount++];
  int     Index;

  memset (Volume, 0, sizeof (*Volume));
  Volume->HasRecord          = Spec[0] != '-';
  Volume->Removable          = Spec[0] == 'r';
  Volume->HasFs              = Spec[0] != 'b';
  Volume->Label              = Spec + 1;
  Volume->Fs.Revision        = 0x10000;
  Volume->Fs.OpenVolume      = (void *)OpenVolume;
  Volume->BlockIo.Revision   = 0x20001;
  Volume->BlockIo.Media      = &Volume->Media;
  Volume->BlockIo.Reset      = (void *)BlockIoUnexpected;
  Volume->BlockIo.ReadBlocks = (void *)ReadBlocks;
  Volume->BlockIo.WriteBlocks = (void *)BlockIoUnexpected;
  Volume->BlockIo.FlushBlocks = (void *)BlockIoUnexpected;
  Volume->Media.MediaId      = 7;
  Volume->Media.RemovableMedia = (uint8_t)Volume->Removable;
  Volume->Media.MediaPresent = 1;
  Volume->Media.BlockSize    = BLOCK_SIZE;
  Volume->Media.LastBlock    = 255;
  for (Index = 0; Volume->Label[Index] != 0; Index++) {
    Volume->Entry.PartitionName[Index] = (CHAR16)Volume->Label[Index];
  }
}

static void
Expand (const char *Template, char *Out, size_t Size)
{
  const char  *Counter = strstr (mOutput, "counter 0x");
  uint32_t    Crc      = 0;
  size_t      Used     = 0;
  size_t      Digits;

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
    } else if (!strncmp (Template, "{CNT}", 5)) {
      Digits = Counter != NULL ? strspn (Counter + 10, "0123456789ABCDEF") : 0;
      Used  += snprintf (Out + Used, Size - Used, "%.*s", (int)Digits, Counter != NULL ? Counter + 10 : "");
      Template += 5;
    } else {
      Out[Used++] = *Template++;
    }
  }

  Out[Used] = 0;
}

static void
Reset (const SCENARIO *Scenario)
{
  static const char  *Default[] = { "nlogfs", "bmisc", NULL };
  const char         **Volumes;
  char               Line[96];
  size_t             Index;
  uint8_t            Quest[QUEST_SIZE];

  for (Index = 0; Index < (size_t)mFileCount; Index++) {
    free (mFiles[Index].Data);
  }

  free (mPayloadData);
  mScenario         = Scenario;
  mFileCount        = 0;
  mHandleCount      = 0;
  mUnflushedCloses  = 0;
  mVolumeCount      = 0;
  mOpenVolumes      = 0;
  mAllocations      = 0;
  mFrees            = 0;
  mPageAllocations  = 0;
  mPageFrees        = 0;
  mLoads            = 0;
  mStarts           = 0;
  mUnloads          = 0;
  mStartProblem[0]  = 0;
  mPayloadBase      = NULL;
  mPayloadImageSize = 0;
  mPayloadEntry     = 0;
  mCurrentElReads   = 0;
  mConInOpens       = 0;
  mConInCloses      = 0;
  mConInReads       = 0;
  mKeyArmed         = 1;
  mSpareWrites      = 0;
  mSpareValue       = 0;
  mMiscReads        = 0;
  mOutput[0]        = 0;
  mConsoleWrites    = 0;
  mSerialWrites     = 0;
  mLibraryLoads     = 0;
  mShLibLoader.LoadLib = Scenario->Serial == SERIAL_NO_LOAD ? NULL : LoadLibrary;
  mSerialPort.Write = Scenario->Serial == SERIAL_NO_WRITE ? NULL : SerialWrite;
  memcpy (&mHobList[9], Scenario->Serial == SERIAL_NO_HOB ? &OtherHobGuid : &ShLibGuid, sizeof (GUID));
  mHobList[11] = Scenario->Serial == SERIAL_NULL_LOADER ? 0 : (uint64_t)(uintptr_t)&mShLibLoader;
  *(void **)(mSystemTable + 0x40)    = IsInject (INJECT_NO_CONOUT) ? NULL : &mTextOutput;
  *(uint64_t *)(mSystemTable + 0x68) = Scenario->Log == LOG_NO_HOB ? 0 : 1;
  mReason                = Scenario->Reason != 0 ? Scenario->Reason : 0x41;
  mResetReason.Revision  = Scenario->Revision != 0 ? Scenario->Revision : 0x10002;
  memset (mPool, 0, sizeof (mPool));
  memset (mPages, 0, sizeof (mPages));
  memset (&mPayloadLoadedImage, 0, sizeof (mPayloadLoadedImage));

  memset (mRamLog, 0, sizeof (mRamLog));
  snprintf (Line, sizeof (Line), "[QUEST] Current Reset Reason Value : %s \r\n",
            Scenario->LogReason != NULL ? Scenario->LogReason : "0x14");
  strcat (mRamLog, "Format: Log Type - Time(microsec) - Message - Optional Info\r\nUEFI Start\r\n");
  if (Scenario->Log == LOG_BEFORE) {
    strcat (mRamLog, Line);
  }

  strcat (mRamLog, "[QUEST] quefi will start\r\n");
  if (Scenario->Log == LOG_AFTER) {
    memcpy (mRamLog + sizeof (mRamLog) - 256, Line, strlen (Line));
  }

  if (Scenario->Log == LOG_AT_END) {
    memcpy (mRamLog + sizeof (mRamLog) - (strlen (Line) - 3), Line, strlen (Line) - 3);
  }

  Volumes = Scenario->Volumes[0] != NULL ? (const char **)Scenario->Volumes : Default;
  for (Index = 0; Index < 4 && Volumes[Index] != NULL; Index++) {
    AddVolume (Volumes[Index]);
  }

  for (Index = 0; Index < QUEST_SIZE; Index++) {
    Quest[Index] = (uint8_t)(Index * 13 + 5);
  }

  memset (Quest + QUEST_STEP, 0, 0x18);
  memset (Quest + QUEST_IMPORT, 0, 4);
  *(uint32_t *)(Quest + QUEST_VERSION) = Scenario->Quest == QUEST_FILE_VERSION0 ? 0 : 1;
  *(uint32_t *)(Quest + QUEST_STEP)    = Scenario->Quest == QUEST_FILE_STEP0 ? 0 : 3;
  *(uint32_t *)(Quest + QUEST_HLOS)    = Scenario->Quest == QUEST_FILE_HLOS ? 1 : 0;
  *(uint32_t *)(Quest + QUEST_QUEFI)   = 2;
  mQuestSize = Scenario->Quest == QUEST_FILE_SHORT ? 0x100 : QUEST_SIZE;
  memcpy (mQuestOriginal, Quest, QUEST_SIZE);
  if (Scenario->Quest != QUEST_FILE_MISSING) {
    AddFile ("quest_param", Quest, mQuestSize, 0x20);
  }

  if (Scenario->Payload == HELLO_PAYLOAD) {
    mPayloadSize = mHelloSize;
    mPayloadData = malloc (mPayloadSize);
    memcpy (mPayloadData, mHello, mPayloadSize);
  } else {
    mPayloadSize = Scenario->PayloadSize == 0 ? 64 : Scenario->PayloadSize < 0 ? 0 : (size_t)Scenario->PayloadSize;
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
  EFI_STATUS   (*EntryPoint)(EFI_HANDLE, void *) = (void *)(mLauncher + Entry);
  EFI_STATUS   Status;
  FAKE_FILE    *Efi;
  FAKE_FILE    *Ran;
  FAKE_FILE    *Quest;
  static char  Expected[32768];
  uint8_t      Wanted[QUEST_SIZE];
  int          Ok;
  int          DirectLog;
  int          ExpectLoads;
  char         Why[200];

  Reset (Scenario);
  Status = EntryPoint (&mImageHandle, mSystemTable);
  DirectLog = (Scenario->Serial == SERIAL_WORKS) && (Scenario->Log != LOG_NO_HOB);
  ExpectLoads = (Scenario->Log != LOG_NO_HOB) &&
                ((Scenario->Serial == SERIAL_WORKS) || (Scenario->Serial == SERIAL_LOAD_FAILS) ||
                 (Scenario->Serial == SERIAL_NO_WRITE));

  Efi   = FindFile ("payload.efi");
  Ran   = FindFile ("payload.ran");
  Quest = FindFile ("quest_param");
  memcpy (Wanted, mQuestOriginal, QUEST_SIZE);
  if (Scenario->ExpectRearmed) {
    *(uint32_t *)(Wanted + QUEST_QUEFI) = 3;
  }

  Expand (Scenario->ExpectOutput, Expected, sizeof (Expected));
  Why[0] = 0;
  if (Status != Scenario->ExpectStatus) {
    snprintf (Why, sizeof (Why), "status %#llx, expected %#llx", (unsigned long long)Status,
              (unsigned long long)Scenario->ExpectStatus);
  } else if ((Scenario->Payload != NO_PAYLOAD) &&
             ((Efi == NULL) || (Efi->Size != mPayloadSize) || memcmp (Efi->Data, mPayloadData, mPayloadSize)))
  {
    snprintf (Why, sizeof (Why), "payload.efi missing or changed");
  } else if ((Scenario->Payload == NO_PAYLOAD) && (Efi != NULL)) {
    snprintf (Why, sizeof (Why), "payload.efi appeared");
  } else if ((Ran != NULL) != (Scenario->RanExists != 0)) {
    snprintf (Why, sizeof (Why), "payload.ran appeared or vanished");
  } else if ((Ran != NULL) && ((Ran->Size != 12) || memcmp (Ran->Data, "previous run", 12))) {
    snprintf (Why, sizeof (Why), "payload.ran changed");
  } else if ((Quest != NULL) && ((Quest->Size != mQuestSize) || memcmp (Quest->Data, Wanted, mQuestSize))) {
    snprintf (Why, sizeof (Why), "quest_param %s", QuestRearmed () ? "re-armed, not expected" : "differs");
  } else if ((Scenario->ExpectWriteBack == 0) ? (mSpareWrites != 0) :
             ((mSpareWrites != 1) || (mSpareValue != (uint8_t)(Scenario->ExpectWriteBack << 1))))
  {
    snprintf (Why, sizeof (Why), "%d reset reason writes, last %#x", mSpareWrites, mSpareValue >> 1);
  } else if ((mStarts != Scenario->ExpectStarted) || (mUnloads != Scenario->ExpectUnloads) ||
             (mLoads - mUnloads != Scenario->ExpectResident))
  {
    snprintf (Why, sizeof (Why), "starts %d unloads %d loads %d", mStarts, mUnloads, mLoads);
  } else if (mStartProblem[0] != 0) {
    snprintf (Why, sizeof (Why), "%s", mStartProblem);
  } else if ((mAllocations != mFrees) || (mPageAllocations != mPageFrees)) {
    snprintf (Why, sizeof (Why), "leak: pool %d/%d, pages %d/%d", mFrees, mAllocations, mPageFrees, mPageAllocations);
  } else if ((OpenHandles () != 0) || (mUnflushedCloses != 0)) {
    snprintf (Why, sizeof (Why), "%d handles open, %d unflushed closes", OpenHandles (), mUnflushedCloses);
  } else if ((mConInOpens != mConInCloses) || ((mConInOpens != 0) && !mKeyArmed)) {
    snprintf (Why, sizeof (Why), "console input: %d opens, %d closes, keys left %s", mConInOpens, mConInCloses,
              mKeyArmed ? "re-armed" : "consumed");
  } else if (mOpenVolumes != Scenario->ExpectOpens) {
    snprintf (Why, sizeof (Why), "opened logfs %d times, expected %d", mOpenVolumes, Scenario->ExpectOpens);
  } else if (strcmp (mOutput, Expected)) {
    snprintf (Why, sizeof (Why), "log differs");
  } else if (mLibraryLoads != ExpectLoads) {
    snprintf (Why, sizeof (Why), "library loads %d, expected %d", mLibraryLoads, ExpectLoads);
  } else if (DirectLog && ((mSerialWrites == 0) || (mConsoleWrites != (Scenario->Payload == HELLO_PAYLOAD)))) {
    snprintf (Why, sizeof (Why), "serial writes %d, console writes %d", mSerialWrites, mConsoleWrites);
  } else if (!DirectLog && ((mSerialWrites != 0) || (mConsoleWrites != 0))) {
    snprintf (Why, sizeof (Why), "unavailable logger produced output");
  } else if ((Scenario->Payload == HELLO_PAYLOAD) && Scenario->ExpectStarted && (mCurrentElReads != 1)) {
    snprintf (Why, sizeof (Why), "CurrentEL reads %d", mCurrentElReads);
  }

  Ok = Why[0] == 0;
  printf ("%s %s: status %#llx, loads %d, starts %d, unloads %d, pool %d/%d, logfs opened %d, key reads %d, "
          "misc reads %d, reason writes %d%s%s\n",
          Ok ? "ok  " : "FAIL", Scenario->Name, (unsigned long long)Status, mLoads, mStarts, mUnloads, mFrees,
          mAllocations, mOpenVolumes, mConInReads, mMiscReads, mSpareWrites, Ok ? "" : " -- ", Why);
  if (!Ok || (Scenario->Payload == HELLO_PAYLOAD)) {
    printf ("--- log:\n%.3000s--- expected:\n%.3000s---\n", mOutput, Expected);
  }

  return Ok;
}

int
main (int Argc, char **Argv)
{
#define L1(Text)          "toolsfv: launcher at 0x{IMG}, counter 0x{CNT}, reset reason " Text "\r\n"
#define QUEST             L1 ("0x41 -> 0x0 (Success)")
#define INPUT(K, S, C, M, R) \
  "toolsfv: keys " K " (" S "), misc command \"" C "\" (" M "), reset reason before quest " R "\r\n"
#define CHECKS            INPUT ("0x00", "Success", "", "Success", "0x14")
#define CANCELLED         "toolsfv: cancelled, not started\r\n"
#define WRITTEN(R, S)     "toolsfv: reset reason " R " written back (" S ")\r\n"
#define GIVEN_BACK        WRITTEN ("0x14", "Success")
#define PAYLOAD           "toolsfv: payload.efi: {SIZE} bytes, crc32 0x{CRC}\r\n"
#define REARMED(S)        "toolsfv: quest_param re-armed for 3 quest boots (" S ")\r\n"
#define LOADED            "toolsfv: payload loaded at 0x{PAY} bytes, starting\r\n"
#define STARTED           PAYLOAD REARMED ("Success") LOADED
#define RETURNED(T)       "toolsfv: payload returned " T "\r\n"
#define FAILED(T)         "toolsfv: payload.efi: " T ", not started\r\n"
#define NO_LOGFS          "toolsfv: logfs: open failed (Not Found), not started\r\n"
#define RUN               .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectWriteBack = 0x14
#define REFUSED           .ExpectOpens = 1, .ExpectWriteBack = 0x14
#define CANCEL            .ExpectWriteBack = 0x14
  static const SCENARIO  Scenarios[] = {
    { "fake_payload", .Volumes = { "-fv", "rlogfs", "nlogfs", "bmisc" }, .ExitText = "done\nline two", RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "hello_payload", .Payload = HELLO_PAYLOAD, RUN,
      .ExpectOutput = QUEST CHECKS STARTED "hello from payload: EL1, firmware Harness 0x00010000, UEFI 0x0002004E\r\n"
                       RETURNED ("Success") GIVEN_BACK },
    { "payload_fails", .StartStatus = EFI_ABORTED, RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Aborted") GIVEN_BACK },
    { "old_payload_ran_ignored", .RanExists = 1, RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "dram_reason", .Reason = 0x47, RUN,
      .ExpectOutput = L1 ("0x47 -> 0x0 (Success)") CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "no_payload", .Payload = NO_PAYLOAD, REFUSED,
      .ExpectOutput = QUEST CHECKS "toolsfv: no payload.efi\r\n" GIVEN_BACK },

    { "keys_volup", .Keys = 0x01, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "keys_voldown", .Keys = 0x02, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "keys_odin", .Keys = 0x03, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x03", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "keys_recovery", .Keys = 0x81, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x81", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "keys_all", .Keys = 0x83, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x83", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "keys_power", .Keys = 0x80, RUN,
      .ExpectOutput = QUEST INPUT ("0x80", "Success", "", "Success", "0x14") STARTED RETURNED ("Success") GIVEN_BACK },
    { "keys_ours", .Keys = 0x82, RUN,
      .ExpectOutput = QUEST INPUT ("0x82", "Success", "", "Success", "0x14") STARTED RETURNED ("Success") GIVEN_BACK },
    { "no_console_input", .ConIn = CONIN_MISSING, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Unsupported", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "console_input_fails", .ConIn = CONIN_FAILS, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Device Error", "", "Success", "0x14") CANCELLED GIVEN_BACK },

    { "misc_recovery", .Bcb = "boot-recovery", CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "boot-recovery", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "misc_unprintable", .Bcb = "\x01" "boot", CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "?boot", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "misc_long_command", .Bcb = "0123456789012345678901234567890123456789", CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "01234567890123456789012345678901", "Success", "0x14")
                       CANCELLED GIVEN_BACK },
    { "misc_erased", .Bcb = "\xff\xff\xff\xff", RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "misc_read_fails", .Inject = INJECT_MISC_READ, .InjectStatus = EFI_DEVICE_ERROR, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "", "Device Error", "0x14") CANCELLED GIVEN_BACK },
    { "no_misc", .Volumes = { "nlogfs" }, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "", "Not Found", "0x14") CANCELLED GIVEN_BACK },
    { "two_misc", .Volumes = { "nlogfs", "bmisc", "bmisc" }, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "", "Not Found", "0x14") CANCELLED GIVEN_BACK },
    { "removable_misc", .Volumes = { "nlogfs", "rmisc" }, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "", "Not Found", "0x14") CANCELLED GIVEN_BACK },

    { "no_hob_list", .Log = LOG_NO_HOB, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1, .ExpectRearmed = 1,
      .ExpectOutput = "" },
    { "no_reason_line", .Log = LOG_NO_LINE, .Keys = 0x01,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0xFFFFFFFF") CANCELLED },
    { "reason_line_wrapped", .Log = LOG_AFTER, .LogReason = "0x1F", .Keys = 0x01, .ExpectWriteBack = 0x1F,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0x1F") CANCELLED WRITTEN ("0x1F", "Success") },
    { "reason_cut_at_log_end", .Log = LOG_AT_END, .LogReason = "0x1", .Keys = 0x01,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0xFFFFFFFF") CANCELLED },
    { "reason_eight_digits", .LogReason = "0x00000014", .Keys = 0x01, .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0x14") CANCELLED WRITTEN ("0x14", "Success") },
    { "reason_nine_digits", .LogReason = "0x100000014", .Keys = 0x01,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0xFFFFFFFF") CANCELLED },
    { "reason_lowercase", .LogReason = "0x1c", .Keys = 0x01, .ExpectWriteBack = 0x1C,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0x1C") CANCELLED WRITTEN ("0x1C", "Success") },
    { "reason_recovery", .LogReason = "0x1", .Bcb = "boot-recovery", .ExpectWriteBack = 0x1,
      .ExpectOutput = QUEST INPUT ("0x00", "Success", "boot-recovery", "Success", "0x1") CANCELLED
                       WRITTEN ("0x1", "Success") },
    { "reason_cold_boot", .LogReason = "0x0", .Keys = 0x02,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0x0") CANCELLED },
    { "reason_quest", .LogReason = "0x41", .Keys = 0x02,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0x41") CANCELLED },
    { "reason_too_big", .LogReason = "0xFF", .Keys = 0x02,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0xFF") CANCELLED },
    { "reason_no_digits", .LogReason = "0xzz", .Keys = 0x02,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0xFFFFFFFF") CANCELLED },
    { "no_pmic_protocol", .NoPwrOn = 1, .Keys = 0x02,
      .ExpectOutput = QUEST INPUT ("0x02", "Success", "", "Success", "0x14") CANCELLED WRITTEN ("0x14", "Not Found") },

    { "normal_boot", .Reason = 0x14, .ExpectOutput = L1 ("0x14 -> 0x14 (Not started)") },
    { "reason_0x44", .Reason = 0x44, .ExpectOutput = L1 ("0x44 -> 0x44 (Not started)") },
    { "clear_fails", .ClearMode = CLEAR_FAILS, .ExpectStatus = EFI_DEVICE_ERROR,
      .ExpectOutput = L1 ("0x41 -> 0xFFFFFFFF (Device Error)") },
    { "clear_keeps_reason", .ClearMode = CLEAR_KEEPS_REASON, .ExpectStatus = EFI_DEVICE_ERROR,
      .ExpectOutput = L1 ("0x41 -> 0x41 (Device Error)") },
    { "old_revision", .Revision = 0x10001, .ExpectStatus = EFI_UNSUPPORTED,
      .ExpectOutput = L1 ("0xFFFFFFFF -> 0xFFFFFFFF (Unsupported)") },
    { "no_reset_reason_protocol", .NoResetReason = 1, .ExpectStatus = EFI_NOT_FOUND,
      .ExpectOutput = L1 ("0xFFFFFFFF -> 0xFFFFFFFF (Not Found)") },

    { "two_logfs", .Volumes = { "nlogfs", "nlogfs", "bmisc" }, .ExpectStatus = EFI_NOT_FOUND, CANCEL,
      .ExpectOutput = QUEST CHECKS NO_LOGFS GIVEN_BACK },
    { "only_removable_logfs", .Volumes = { "rlogfs", "bmisc" }, .ExpectStatus = EFI_NOT_FOUND, CANCEL,
      .ExpectOutput = QUEST CHECKS NO_LOGFS GIVEN_BACK },
    { "read_only_payload", .PayloadAttribute = 0x21, RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "open_fails", .Inject = INJECT_OPEN_PAYLOAD, .InjectStatus = EFI_DEVICE_ERROR, .ExpectStatus = EFI_DEVICE_ERROR,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("open failed (Device Error)") GIVEN_BACK },
    { "getinfo_fails", .Inject = INJECT_GETINFO, .InjectStatus = EFI_DEVICE_ERROR, .ExpectStatus = EFI_DEVICE_ERROR,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("GetInfo failed (Device Error)") GIVEN_BACK },
    { "read_fails", .Inject = INJECT_READ, .InjectStatus = EFI_DEVICE_ERROR, .ExpectStatus = EFI_DEVICE_ERROR,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("read failed (Device Error)") GIVEN_BACK },
    { "short_read", .Inject = INJECT_SHORT_READ, .ExpectStatus = EFI_END_OF_FILE,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("read failed (End of File)") GIVEN_BACK },
    { "empty_payload", .PayloadSize = -1, .ExpectStatus = EFI_BAD_BUFFER_SIZE,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("read failed (Bad Buffer Size)") GIVEN_BACK },
    { "too_big_payload", .PayloadSize = (4 << 20) + 1, .ExpectStatus = EFI_BAD_BUFFER_SIZE,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("read failed (Bad Buffer Size)") GIVEN_BACK },
    { "max_size_payload", .PayloadSize = 4 << 20, RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "payload_is_directory", .PayloadAttribute = 0x30, .ExpectStatus = EFI_BAD_BUFFER_SIZE,
      REFUSED, .ExpectOutput = QUEST CHECKS FAILED ("read failed (Bad Buffer Size)") GIVEN_BACK },
    { "loadimage_fails", .Inject = INJECT_LOADIMAGE, .InjectStatus = EFI_LOAD_ERROR, .ExpectStatus = EFI_LOAD_ERROR,
      REFUSED, .ExpectOutput = QUEST CHECKS PAYLOAD "toolsfv: LoadImage failed (Load Error), not started\r\n" GIVEN_BACK },
    { "security_violation", .Inject = INJECT_SECURITY_VIOLATION, .ExpectStatus = EFI_SECURITY_VIOLATION,
      .ExpectOpens = 1, .ExpectUnloads = 1, .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD "toolsfv: LoadImage failed (Security Violation), not started\r\n"
                       GIVEN_BACK },
    { "start_before_entry", .Inject = INJECT_START_BEFORE_ENTRY, .InjectStatus = EFI_OUT_OF_RESOURCES, RUN,
      .ExpectOutput = QUEST CHECKS STARTED
                       "toolsfv: StartImage failed (Out of Resources) before the entry point, payload unloaded\r\n"
                       GIVEN_BACK },
    { "resident_driver", .Inject = INJECT_RESIDENT, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectResident = 1,
      .ExpectRearmed = 1, .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "no_conout", .Inject = INJECT_NO_CONOUT, .ExitText = "exit data", RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "azj2_console_not_logged", .NoConsoleLog = 1, RUN,
      .ExpectOutput = QUEST CHECKS STARTED RETURNED ("Success") GIVEN_BACK },
    { "azj2_cancel_restores_reason", .NoConsoleLog = 1, .Keys = 0x01, CANCEL,
      .ExpectOutput = QUEST INPUT ("0x01", "Success", "", "Success", "0x14") CANCELLED GIVEN_BACK },
    { "no_serial_hob", .Serial = SERIAL_NO_HOB, .ExpectOpens = 1, .ExpectStarted = 1,
      .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectOutput = "" },
    { "null_serial_loader", .Serial = SERIAL_NULL_LOADER, .ExpectOpens = 1, .ExpectStarted = 1,
      .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectOutput = "" },
    { "no_load_library", .Serial = SERIAL_NO_LOAD, .ExpectOpens = 1, .ExpectStarted = 1,
      .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectOutput = "" },
    { "serial_library_fails", .Serial = SERIAL_LOAD_FAILS, .ExpectOpens = 1, .ExpectStarted = 1,
      .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectOutput = "" },
    { "no_serial_write", .Serial = SERIAL_NO_WRITE, .ExpectOpens = 1, .ExpectStarted = 1,
      .ExpectUnloads = 1, .ExpectRearmed = 1, .ExpectOutput = "" },

    { "quest_bad_version", .Quest = QUEST_FILE_VERSION0, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Unsupported") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_not_scheduled", .Quest = QUEST_FILE_STEP0, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Unsupported") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_other_test", .Quest = QUEST_FILE_HLOS, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Unsupported") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_short", .Quest = QUEST_FILE_SHORT, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("End of File") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_missing", .Quest = QUEST_FILE_MISSING, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Not Found") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_write_fails", .Inject = INJECT_QUEST_WRITE, .InjectStatus = EFI_VOLUME_FULL, .ExpectOpens = 1,
      .ExpectStarted = 1, .ExpectUnloads = 1, .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Volume Full") LOADED RETURNED ("Success") GIVEN_BACK },
    { "quest_write_lost", .Inject = INJECT_QUEST_LOST, .ExpectOpens = 1, .ExpectStarted = 1, .ExpectUnloads = 1,
      .ExpectWriteBack = 0x14,
      .ExpectOutput = QUEST CHECKS PAYLOAD REARMED ("Volume Corrupt") LOADED RETURNED ("Success") GIVEN_BACK },
  };
  uint8_t           *Data;
  size_t            Size;
  uint64_t          Entry;
  size_t            Index;
  int               Failed;
  struct sigaction  Action;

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

  mLauncherImage.ImageBase       = mLauncher;
  mResetReason.GetResetReason    = (void *)GetResetReason;
  mResetReason.ClearResetReason  = (void *)ClearResetReason;
  mPwrOn.Revision                = 0x10000;
  mPwrOn.SetSpareReg             = (void *)SetSpareReg;
  mTextInEx.Reset                = (void *)InputReset;
  mTextInEx.ReadKeyStrokeEx      = (void *)ReadKeyStrokeEx;
  mTextInEx.WaitForKeyEx         = (void *)InputUnexpected;
  mTextInEx.SetState             = (void *)InputUnexpected;
  mTextInEx.RegisterKeyNotify    = (void *)InputUnexpected;
  mTextInEx.UnregisterKeyNotify  = (void *)InputUnexpected;
  mTextOutput.OutputString       = (void *)OutputString;
  mInfoBlk.LogBuffer             = mRamLog;
  mInfoBlk.LogBufferSize         = sizeof (mRamLog);
  mHobList[0]                    = 0x0000000000200004ULL;
  memcpy (&mHobList[1], &OtherHobGuid, sizeof (GUID));
  mHobList[3]                    = 0;
  mHobList[4]                    = 0x0000000000200004ULL;
  memcpy (&mHobList[5], &InfoBlkGuid, sizeof (GUID));
  mHobList[7]                    = (uint64_t)(uintptr_t)&mInfoBlk;
  mHobList[8]                    = 0x0000000000200004ULL;
  mHobList[12]                   = 0x000000000008FFFFULL;
  mConfigTable.Guid              = HobListGuid;
  mConfigTable.Table             = mHobList;
  mBootServices[0x28 / 8]        = (void *)AllocatePages;
  mBootServices[0x30 / 8]        = (void *)FreePages;
  mBootServices[0x40 / 8]        = (void *)AllocatePool;
  mBootServices[0x48 / 8]        = (void *)FreePool;
  mBootServices[0x98 / 8]        = (void *)HandleProtocol;
  mBootServices[0xC8 / 8]        = (void *)LoadImage;
  mBootServices[0xD0 / 8]        = (void *)StartImage;
  mBootServices[0xD8 / 8]        = (void *)Exit;
  mBootServices[0xE0 / 8]        = (void *)UnloadImage;
  mBootServices[0xF8 / 8]        = (void *)Stall;
  mBootServices[0x118 / 8]       = (void *)OpenProtocol;
  mBootServices[0x120 / 8]       = (void *)CloseProtocol;
  mBootServices[0x138 / 8]       = (void *)LocateHandleBuffer;
  mBootServices[0x140 / 8]       = (void *)LocateProtocol;
  mBootServices[0x158 / 8]       = (void *)CalculateCrc32;
  *(uint32_t *)(mSystemTable + 0x08)      = 0x2004E;
  *(const CHAR16 **)(mSystemTable + 0x18) = mVendor;
  *(uint32_t *)(mSystemTable + 0x20)      = 0x10000;
  *(void **)(mSystemTable + 0x28)         = &mConInHandle;
  *(void **)(mSystemTable + 0x60)         = mBootServices;
  *(void **)(mSystemTable + 0x70)         = &mConfigTable;

  Failed = 0;
  for (Index = 0; Index < sizeof (Scenarios) / sizeof (Scenarios[0]); Index++) {
    Failed += !RunScenario (&Scenarios[Index], Entry);
  }

  printf ("%zu scenarios, %s\n", sizeof (Scenarios) / sizeof (Scenarios[0]), Failed ? "FAILED" : "all passed");
  return Failed != 0;
}
