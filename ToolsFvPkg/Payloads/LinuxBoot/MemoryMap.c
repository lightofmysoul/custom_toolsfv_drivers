#include "LinuxBoot.h"

#define MAX_RAM_GAPS    32
#define RAM_ATTRIBUTES  (EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_WP)

STATIC EFI_GET_MEMORY_MAP   mGetMemoryMap;
STATIC EFI_LOCATE_HANDLE    mLocateHandle;
STATIC RAM_PARTITION_ENTRY  *mRamPartitions;
STATIC UINT32               mRamPartitionCount;

VOID
UpdateBootServicesCrc (
  VOID
  )
{
  UINT32  Crc;

  gBS->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &Crc);
  gBS->Hdr.CRC32 = Crc;
}

STATIC
UINT64
CoveredUntil (
  IN EFI_MEMORY_DESCRIPTOR  *Map,
  IN UINTN                  MapSize,
  IN UINTN                  DescriptorSize,
  IN UINT64                 Address
  )
{
  EFI_MEMORY_DESCRIPTOR  *Entry;

  for (Entry = Map; (UINT8 *)Entry < (UINT8 *)Map + MapSize; Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Entry + DescriptorSize)) {
    if ((Entry->PhysicalStart <= Address) && (Address < Entry->PhysicalStart + EFI_PAGES_TO_SIZE (Entry->NumberOfPages))) {
      return Entry->PhysicalStart + EFI_PAGES_TO_SIZE (Entry->NumberOfPages);
    }
  }

  return Address;
}

STATIC
UINT64
NextCovered (
  IN EFI_MEMORY_DESCRIPTOR  *Map,
  IN UINTN                  MapSize,
  IN UINTN                  DescriptorSize,
  IN UINT64                 Address,
  IN UINT64                 End
  )
{
  EFI_MEMORY_DESCRIPTOR  *Entry;

  for (Entry = Map; (UINT8 *)Entry < (UINT8 *)Map + MapSize; Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Entry + DescriptorSize)) {
    if ((Entry->PhysicalStart > Address) && (Entry->PhysicalStart < End)) {
      End = Entry->PhysicalStart;
    }
  }

  return End;
}

STATIC
BOOLEAN
InRamPartition (
  IN EFI_MEMORY_DESCRIPTOR  *Entry
  )
{
  UINT64  End;
  UINT32  Index;

  End = Entry->PhysicalStart + EFI_PAGES_TO_SIZE (Entry->NumberOfPages);
  for (Index = 0; Index < mRamPartitionCount; Index++) {
    if ((mRamPartitions[Index].Base <= Entry->PhysicalStart) &&
        (End <= mRamPartitions[Index].Base + mRamPartitions[Index].AvailableLength))
    {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
GetMemoryMapWithRam (
  IN OUT UINTN                  *MemoryMapSize,
  OUT    EFI_MEMORY_DESCRIPTOR  *MemoryMap,
  OUT    UINTN                  *MapKey,
  OUT    UINTN                  *DescriptorSize,
  OUT    UINT32                 *DescriptorVersion
  )
{
  EFI_MEMORY_DESCRIPTOR  *Entry;
  EFI_MEMORY_DESCRIPTOR  *Gap;
  UINTN                  Size;
  UINTN                  Used;
  UINT32                 Index;
  UINT64                 Cursor;
  UINT64                 End;
  UINT64                 GapEnd;
  EFI_STATUS             Status;

  Size   = *MemoryMapSize;
  Status = mGetMemoryMap (&Size, MemoryMap, MapKey, DescriptorSize, DescriptorVersion);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    *MemoryMapSize = Size + MAX_RAM_GAPS * *DescriptorSize;
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (*MemoryMapSize - Size < MAX_RAM_GAPS * *DescriptorSize) {
    *MemoryMapSize = Size + MAX_RAM_GAPS * *DescriptorSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  for (Entry = MemoryMap; (UINT8 *)Entry < (UINT8 *)MemoryMap + Size; Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Entry + *DescriptorSize)) {
    if ((Entry->Type == EfiReservedMemoryType) && InRamPartition (Entry)) {
      Entry->Type      = EfiLoaderData;
      Entry->Attribute = RAM_ATTRIBUTES;
    }
  }

  Used = Size;
  for (Index = 0; Index < mRamPartitionCount; Index++) {
    Cursor = mRamPartitions[Index].Base;
    End    = Cursor + mRamPartitions[Index].AvailableLength;
    while (Cursor < End) {
      GapEnd = CoveredUntil (MemoryMap, Size, *DescriptorSize, Cursor);
      if (GapEnd > Cursor) {
        Cursor = GapEnd;
        continue;
      }

      GapEnd = NextCovered (MemoryMap, Size, *DescriptorSize, Cursor, End);
      if (Used + *DescriptorSize <= Size + MAX_RAM_GAPS * *DescriptorSize) {
        Gap = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)MemoryMap + Used);
        ZeroMem (Gap, *DescriptorSize);
        Gap->Type          = EfiLoaderData;
        Gap->PhysicalStart = Cursor;
        Gap->NumberOfPages = EFI_SIZE_TO_PAGES (GapEnd - Cursor);
        Gap->Attribute     = RAM_ATTRIBUTES;
        Used              += *DescriptorSize;
      }

      Cursor = GapEnd;
    }
  }

  *MemoryMapSize = Used;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
LocateHandleWithoutGop (
  IN     EFI_LOCATE_SEARCH_TYPE  SearchType,
  IN     EFI_GUID                *Protocol OPTIONAL,
  IN     VOID                    *SearchKey OPTIONAL,
  IN OUT UINTN                   *BufferSize,
  OUT    EFI_HANDLE              *Buffer
  )
{
  if ((SearchType == ByProtocol) && (Protocol != NULL) && CompareGuid (Protocol, &gEfiGraphicsOutputProtocolGuid)) {
    return EFI_NOT_FOUND;
  }

  return mLocateHandle (SearchType, Protocol, SearchKey, BufferSize, Buffer);
}

VOID
StartRamMemoryMap (
  IN RAM_PARTITION_ENTRY  *Partitions,
  IN UINT32               Count
  )
{
  mRamPartitions     = Partitions;
  mRamPartitionCount = Count;
  mGetMemoryMap      = gBS->GetMemoryMap;
  mLocateHandle      = gBS->LocateHandle;
  gBS->GetMemoryMap  = GetMemoryMapWithRam;
  gBS->LocateHandle  = LocateHandleWithoutGop;
  UpdateBootServicesCrc ();
}

VOID
StopRamMemoryMap (
  VOID
  )
{
  gBS->GetMemoryMap = mGetMemoryMap;
  gBS->LocateHandle = mLocateHandle;
  UpdateBootServicesCrc ();
}
