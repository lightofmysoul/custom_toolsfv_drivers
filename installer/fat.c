#include <stdio.h>
#include <string.h>

#include "xrboot.h"

#define ENTRY_SIZE     32
#define ATTR_LABEL     0x08
#define ATTR_ARCHIVE   0x20
#define ATTR_LFN       0x0F
#define END_OF_CHAIN   0x0FFFFFF8
#define MIN_FAT32      0xFFF5

static uint32_t
le16 (const uint8_t *bytes)
{
  return bytes[0] | (uint32_t)bytes[1] << 8;
}

static uint32_t
le32 (const uint8_t *bytes)
{
  return le16 (bytes) | le16 (bytes + 2) << 16;
}

static int
bits_of (uint32_t value)
{
  int  bits;

  if ((value == 0) || ((value & (value - 1)) != 0)) {
    return -1;
  }

  for (bits = 0; (1u << bits) != value; bits++) {
  }

  return bits;
}

bool
fat_parse (const uint8_t *boot, size_t size, struct fat_layout *layout)
{
  if (size < 0x5A) {
    return false;
  }

  layout->sector       = le16 (boot + 0x0B);
  layout->per_cluster  = boot[0x0D];
  layout->reserved     = le16 (boot + 0x0E);
  layout->copies       = boot[0x10];
  layout->root_entries = le16 (boot + 0x11);
  layout->sectors      = le16 (boot + 0x13) != 0 ? le16 (boot + 0x13) : le32 (boot + 0x20);
  layout->fat_size     = le16 (boot + 0x16);
  layout->fat32        = layout->fat_size == 0;
  layout->fat_size     = layout->fat32 ? le32 (boot + 0x24) : layout->fat_size;
  layout->root_cluster = le32 (boot + 0x2C);
  if ((layout->reserved == 0) || (layout->copies == 0) || (bits_of (layout->sector) < 9) ||
      (bits_of (layout->sector) > 12) || (bits_of (layout->per_cluster) < 0) || (bits_of (layout->per_cluster) > 7) ||
      (layout->fat_size == 0) || (layout->fat32 ? (layout->root_cluster < 2) : (layout->root_entries == 0)))
  {
    return false;
  }

  layout->first_cluster = layout->reserved + (uint64_t)layout->copies * layout->fat_size;
  if (!layout->fat32) {
    layout->first_cluster += ((uint64_t)layout->root_entries * ENTRY_SIZE + layout->sector - 1) / layout->sector;
  }

  if (layout->sectors <= layout->first_cluster) {
    return false;
  }

  layout->clusters = (layout->sectors - layout->first_cluster) >> bits_of (layout->per_cluster);
  return true;
}

int
fat_root (const struct fat_layout *layout, uint64_t end, fat_reader read, void *context, uint8_t root[MAX_ROOT],
          size_t *size)
{
  uint64_t  fat = (uint64_t)layout->reserved * layout->sector;
  uint64_t  offset;
  uint32_t  cluster = layout->root_cluster;
  uint8_t   next[4];
  size_t    length;
  int       status = 0;

  *size = 0;
  if (!layout->fat32) {
    length = (size_t)layout->root_entries * ENTRY_SIZE;
    offset = fat + (uint64_t)layout->copies * layout->fat_size * layout->sector;
    if (offset + length <= end) {
      status = read (context, root, length, offset);
      *size  = length;
    }
  } else {
    length = (size_t)layout->per_cluster * layout->sector;
    while ((cluster >= 2) && (cluster < END_OF_CHAIN) && (cluster - 2 < layout->clusters) &&
           (*size + length <= MAX_ROOT))
    {
      offset = (layout->first_cluster + (uint64_t)(cluster - 2) * layout->per_cluster) * layout->sector;
      if ((offset + length > end) || (fat + (uint64_t)cluster * 4 + 4 > end)) {
        break;
      }

      if ((read (context, root + *size, length, offset) != 0) ||
          (read (context, next, 4, fat + (uint64_t)cluster * 4) != 0))
      {
        status = -1;
        break;
      }

      *size  += length;
      cluster = le32 (next) & 0x0FFFFFFF;
    }
  }

  if (status != 0) {
    *size = 0;
  }

  return status;
}

const char *
fat_mountable (const uint8_t *boot, size_t size)
{
  static char        reason[96];
  struct fat_layout  layout;
  uint32_t           media = size > 0x15 ? boot[0x15] : 0;

  if (!fat_parse (boot, size, &layout) || ((media <= 0xF7) && (media != 0xF0) && (media > 0x01)) ||
      (layout.fat32 && ((le16 (boot + 0x2A) != 0) || ((boot[0x28] & 0x80) != 0))))
  {
    return "no FAT the firmware can mount";
  }

  if (layout.fat32 && (layout.clusters < MIN_FAT32)) {
    snprintf (reason, sizeof (reason), "FAT32 with %llu clusters, the firmware needs at least %u",
              (unsigned long long)layout.clusters, MIN_FAT32);
    return reason;
  }

  if (!layout.fat32 && (layout.clusters >= MIN_FAT32)) {
    snprintf (reason, sizeof (reason), "FAT16 with %llu clusters, the firmware allows at most %u",
              (unsigned long long)layout.clusters, MIN_FAT32 - 1);
    return reason;
  }

  return NULL;
}

bool
fat_label_in (const uint8_t *directory, size_t size, char label[12])
{
  size_t  slot;
  int     length;

  for (slot = 0; slot + ENTRY_SIZE <= size; slot += ENTRY_SIZE) {
    const uint8_t  *entry = directory + slot;

    if (entry[0] == 0x00) {
      break;
    }

    if ((entry[0] != 0xE5) && (entry[0x0B] != ATTR_LFN) && ((entry[0x0B] & ~ATTR_ARCHIVE) == ATTR_LABEL)) {
      for (length = 11; (length > 0) && (entry[length - 1] == ' '); length--) {
      }

      memcpy (label, entry, (size_t)length);
      label[length] = '\0';
      return true;
    }
  }

  return false;
}
