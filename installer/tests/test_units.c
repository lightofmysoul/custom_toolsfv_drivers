#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xrboot.h"

static int  failures;

static void
check (bool ok, const char *name)
{
  printf ("%s %s\n", ok ? "ok  " : "FAIL", name);
  failures += !ok;
}

static bool
state_is (const uint8_t *block, const char *state)
{
  const char  *found = quest_state (block);

  return (found != NULL) && (strcmp (found, state) == 0);
}

static void
put16 (uint8_t *bytes, uint32_t value)
{
  bytes[0] = (uint8_t)value;
  bytes[1] = (uint8_t)(value >> 8);
}

static void
put32 (uint8_t *bytes, uint32_t value)
{
  put16 (bytes, value);
  put16 (bytes + 2, value >> 16);
}

static void
test_hashes (void)
{
  static const struct {
    const char  *text;
    size_t      repeat;
    const char  *hex;
  } vectors[] = {
    { "",    1,       "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
    { "abc", 1,       "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
    { "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1,
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
    { "a",   55,      "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318" },
    { "a",   56,      "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a" },
    { "a",   63,      "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34" },
    { "a",   64,      "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb" },
    { "a",   65,      "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0" },
    { "a",   119,     "31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb" },
    { "a",   120,     "2f3d335432c70b580af0e8e1b3674a7c020d683aa5f73aaaedfdc55af904c21c" },
    { "a",   1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" }
  };
  static const size_t  chunks[] = { 1, 7, 63, 64, 65, 4096 };
  static uint8_t       data[1000000];
  struct sha256        ctx;
  uint8_t              digest[32];
  char                 hex[65];
  char                 name[96];
  size_t               index, chunk, done, size, length;
  bool                 ok;

  for (index = 0; index < sizeof (vectors) / sizeof (vectors[0]); index++) {
    length = strlen (vectors[index].text);
    size   = length * vectors[index].repeat;
    for (done = 0; done < vectors[index].repeat; done++) {
      memcpy (data + done * length, vectors[index].text, length);
    }

    sha256_hex (data, size, hex);
    ok = strcmp (hex, vectors[index].hex) == 0;
    for (chunk = 0; chunk < sizeof (chunks) / sizeof (chunks[0]); chunk++) {
      sha256_init (&ctx);
      for (done = 0; done < size; done += chunks[chunk]) {
        sha256_update (&ctx, data + done, size - done < chunks[chunk] ? size - done : chunks[chunk]);
      }

      sha256_final (&ctx, digest);
      for (done = 0; done < 32; done++) {
        snprintf (hex + 2 * done, 3, "%02x", digest[done]);
      }

      ok = ok && (strcmp (hex, vectors[index].hex) == 0);
    }

    snprintf (name, sizeof (name), "sha256 of %zu bytes, whole and in chunks", size);
    check (ok, name);
  }

  check (crc32 (0, "123456789", 9) == 0xCBF43926, "crc32 check value");
  check (crc32 (crc32 (0, "1234", 4), "56789", 5) == 0xCBF43926, "crc32 in two chunks");
  check (crc32 (0, "", 0) == 0, "crc32 of nothing");
}

static void
quest_block (uint8_t *block, uint32_t version, uint32_t step, uint32_t quefi)
{
  uint32_t  fields[QUEST_FIELDS];

  quest_disarmed (fields);
  fields[QUEST_VERSION] = version;
  fields[QUEST_STEP]    = step;
  fields[QUEST_QUEFI]   = quefi;
  quest_patch (block, block, fields);
}

static void
test_quest (void)
{
  static const uint32_t  offsets[QUEST_FIELDS] = { 0x00, 0x28, 0x30, 0x34, 0x38, 0x3C, 0xE8 };
  uint8_t                block[QUEST_SIZE];
  uint8_t                patched[QUEST_SIZE];
  uint32_t               fields[QUEST_FIELDS];
  int                    index;
  bool                   ok = true;

  memset (block, 0xAA, sizeof (block));
  quest_armed (fields, 2);
  quest_patch (block, patched, fields);
  for (index = 0; index < QUEST_SIZE; index++) {
    bool  field = false;
    int   which;

    for (which = 0; which < QUEST_FIELDS; which++) {
      field |= (index >= (int)offsets[which]) && (index < (int)offsets[which] + 4);
    }

    ok = ok && (field || (patched[index] == 0xAA));
  }

  quest_read (patched, fields);
  check (ok && (fields[QUEST_VERSION] == 1) && (fields[QUEST_STEP] == 3) && (fields[QUEST_QUEFI] == 2) &&
         (fields[QUEST_HLOS] == 0) && (fields[QUEST_SUEFI] == 0) && (fields[QUEST_DDRSCAN] == 0) &&
         (fields[QUEST_IMPORT] == 0), "quest_patch writes the fields and keeps every other byte");
  check (strcmp (quest_text (patched), "armed, 2 quest boots") == 0, "armed for 2");

  quest_block (block, 1, 3, 1);
  check (state_is (block, "armed") && (strcmp (quest_text (block), "armed, 1 quest boot") == 0), "armed for 1");
  quest_block (block, 1, 3, 3);
  check (state_is (block, "armed"), "armed for 3");
  quest_block (block, 1, 3, 4);
  check (quest_state (block) == NULL, "4 quest boots unknown");
  check (strcmp (quest_text (block), "Version 1, CurrStep 3, HlosRemainedCount 0, QuefiRemainedCount 4, "
                 "SuefiRemainedCount 0, DdrscanRemainedCount 0, ParamImportRequest 0") == 0, "unknown state text");
  quest_block (block, 1, 3, 0);
  check (state_is (block, "consumed"), "consumed");
  quest_block (block, 1, 0, 0);
  check (state_is (block, "disarmed"), "disarmed");
  quest_block (block, 1, 0, 1);
  check (quest_state (block) == NULL, "Quefi without CurrStep 3 unknown");
  quest_block (block, 0, 0, 0);
  check (quest_state (block) == NULL, "version 0 unknown");
  quest_block (block, 1, 3, 1);
  put32 (block + 0x30, 1);
  check (quest_state (block) == NULL, "HLOS count unknown");
  quest_block (block, 1, 0, 0);
  put32 (block + 0xE8, 1);
  check (quest_state (block) == NULL, "ParamImportRequest unknown");
  quest_block (block, 1, 3, 0);
  put32 (block + 0x3C, 1);
  check (quest_state (block) == NULL, "DDR scan unknown");

  memset (block, 0, sizeof (block));
  check (!has_fv (block, sizeof (block)), "no _FVH");
  memcpy (block + 0x28, "_FVH", 4);
  check (has_fv (block, sizeof (block)) && !has_fv (block, 0x2B), "_FVH at 0x28");
}

static void
boot_sector (uint8_t *boot, uint32_t sector, uint32_t sectors_per_cluster, uint32_t root_entries, uint32_t sectors)
{
  memset (boot, 0, 4096);
  boot[0] = 0xEB;
  put16 (boot + 0x0B, sector);
  boot[0x0D] = (uint8_t)sectors_per_cluster;
  put16 (boot + 0x0E, 1);
  boot[0x10] = 2;
  put16 (boot + 0x11, root_entries);
  boot[0x15] = 0xF8;
  put16 (boot + 0x16, root_entries ? 14 : 0);
  put32 (boot + 0x20, sectors);
  put32 (boot + 0x24, root_entries ? 0 : 100);
  put32 (boot + 0x2C, root_entries ? 0 : 5);
  boot[0x1FE] = 0x55;
  boot[0x1FF] = 0xAA;
}

static void
entry (uint8_t *slot, const char *name, uint8_t attribute)
{
  memcpy (slot, name, 11);
  slot[0x0B] = attribute;
}

static bool
mounts (const uint8_t *boot)
{
  return fat_mountable (boot, 4096) == NULL;
}

static bool
parses (const uint8_t *boot, size_t size)
{
  struct fat_layout  layout;

  return fat_parse (boot, size, &layout);
}

struct image {
  uint8_t   *data;
  size_t    size;
  uint64_t  broken;
};

static int
read_image (void *context, void *buffer, size_t size, uint64_t offset)
{
  struct image  *image = context;

  if ((offset + size > image->size) || ((image->broken != 0) && (offset <= image->broken) &&
                                        (image->broken < offset + size)))
  {
    return -1;
  }

  memcpy (buffer, image->data + offset, size);
  return 0;
}

static bool
root_label (struct image *image, char label[12], size_t *size)
{
  static uint8_t     root[MAX_ROOT];
  struct fat_layout  layout;

  label[0] = '\0';
  if (!fat_parse (image->data, 4096, &layout) || (fat_root (&layout, image->size, read_image, image, root, size) != 0)) {
    return false;
  }

  return fat_label_in (root, *size, label);
}

static void
test_root (void)
{
  static uint8_t  disk[256 << 10];
  struct image    image = { .data = disk, .size = sizeof (disk) };
  char            label[12];
  size_t          size;
  int             slot;

  boot_sector (image.data, 4096, 1, 4096, 100000);
  for (slot = 0; slot < 3000; slot++) {
    entry (image.data + 29 * 4096 + 32 * slot, "FILE    TXT", 0x20);
  }

  entry (image.data + 29 * 4096 + 32 * 3000, "XRBOOT     ", 0x08);
  check (root_label (&image, label, &size) && (strcmp (label, "XRBOOT") == 0) && (size == 4096 * 32),
         "FAT16 label at entry 3000, past 64 KiB");
  image.size = 29 * 4096 + 4096 * 32 - 1;
  check (!root_label (&image, label, &size) && (size == 0), "FAT16 root directory past the end");

  memset (disk, 0, sizeof (disk));
  image = (struct image){ .data = disk, .size = (201 + 20) * 512 };
  boot_sector (image.data, 512, 1, 0, 201 + 20);
  put32 (image.data + 512 + 5 * 4, 9);
  put32 (image.data + 512 + 9 * 4, 12);
  put32 (image.data + 512 + 12 * 4, 0x0FFFFFFF);
  for (slot = 0; slot < 16; slot++) {
    entry (image.data + (201 + 3) * 512 + 32 * slot, "FILE    TXT", 0x20);
    entry (image.data + (201 + 7) * 512 + 32 * slot, "FILE    TXT", 0x20);
  }

  entry (image.data + (201 + 10) * 512, "XRBOOT     ", 0x08);
  check (root_label (&image, label, &size) && (strcmp (label, "XRBOOT") == 0) && (size == 3 * 512),
         "FAT32 label in the third cluster of the root");
  put32 (image.data + 512 + 12 * 4, 5);
  check (root_label (&image, label, &size) && (size == (2u << 20)), "FAT32 root chain loop stops at 2 MiB");
  put32 (image.data + 512 + 9 * 4, 1000);
  check (!root_label (&image, label, &size) && (size == 2 * 512), "FAT32 root chain leaving the volume");
  put32 (image.data + 512 + 9 * 4, 12);
  image.broken = (201 + 10) * 512 + 10;
  check (!root_label (&image, label, &size) && (label[0] == '\0'), "FAT32 root read error");
}

static void
test_fat (void)
{
  uint8_t  boot[4096];
  uint8_t  root[8 * 32];
  char     label[12];

  boot_sector (boot, 4096, 1, 512, 10000);
  check (mounts (boot) && parses (boot, sizeof (boot)), "FAT16");
  boot_sector (boot, 4096, 1, 512, 33 + 65524);
  check (mounts (boot), "FAT16 with 65524 clusters");
  boot_sector (boot, 4096, 1, 512, 33 + 65525);
  check ((strcmp (fat_mountable (boot, sizeof (boot)), "FAT16 with 65525 clusters, the firmware allows at most 65524") ==
          0) && parses (boot, sizeof (boot)), "FAT16 with 65525 clusters, its root still found");
  boot_sector (boot, 512, 8, 0, 201 + 8 * 65525);
  check (mounts (boot) && parses (boot, sizeof (boot)), "FAT32 with 65525 clusters");
  boot_sector (boot, 512, 8, 0, 201 + 8 * 65525 - 1);
  check ((strcmp (fat_mountable (boot, sizeof (boot)), "FAT32 with 65524 clusters, the firmware needs at least 65525") ==
          0) && parses (boot, sizeof (boot)), "FAT32 with 65524 clusters, its root still found");
  boot_sector (boot, 512, 8, 0, 201 + 8 * 65525);
  put16 (boot + 0x2A, 1);
  check (!mounts (boot), "FAT32 version 1");
  boot_sector (boot, 512, 8, 0, 201 + 8 * 65525);
  boot[0x28] = 0x80;
  check (!mounts (boot), "FAT32 without FAT mirroring");
  boot_sector (boot, 512, 8, 0, 201 + 8 * 65525);
  put32 (boot + 0x2C, 1);
  check (!mounts (boot), "FAT32 root cluster 1");
  boot_sector (boot, 4096, 1, 512, 10000);
  put16 (boot + 0x11, 0);
  check (!mounts (boot), "FAT16 without root entries");
  boot_sector (boot, 4096, 1, 512, 10000);
  boot[0x15] = 0xF7;
  check (!mounts (boot), "media 0xF7");
  boot[0x15] = 0xF0;
  check (mounts (boot), "media 0xF0");
  boot_sector (boot, 4096, 1, 512, 0);
  check (!mounts (boot), "no sectors");
  boot_sector (boot, 4096, 1, 512, 33);
  check (!mounts (boot), "no data clusters");
  boot_sector (boot, 4096, 1, 512, 10000);
  boot[0] = 0;
  boot[0x1FE] = 0;
  boot[0x1FF] = 0;
  check (mounts (boot), "no jump instruction or boot signature, as Fat.efi");
  boot_sector (boot, 8192, 1, 512, 10000);
  check (!mounts (boot), "8 KiB sectors");
  boot_sector (boot, 256, 1, 512, 10000);
  check (!mounts (boot), "256-byte sectors");
  boot_sector (boot, 4096, 3, 512, 10000);
  check (!mounts (boot), "3 sectors per cluster");
  boot_sector (boot, 512, 128, 512, 100000);
  check (mounts (boot), "128 sectors per cluster");
  boot_sector (boot, 4096, 0, 512, 10000);
  check (!mounts (boot), "0 sectors per cluster");
  boot_sector (boot, 4096, 1, 512, 10000);
  boot[0x10] = 0;
  check (!mounts (boot), "no FAT copies");
  boot_sector (boot, 4096, 1, 512, 10000);
  check ((fat_mountable (boot, 0x59) != NULL) && !parses (boot, 0x59) && parses (boot, 0x5A),
         "Fat.efi reads 0x5A bytes of the boot sector");
  memset (boot, 0, sizeof (boot));
  check (!mounts (boot) && !parses (boot, sizeof (boot)), "zeros");

  memset (root, 0, sizeof (root));
  entry (root, "\xE5" "RBOOT     ", 0x08);
  entry (root + 32, "AXRBOOT    ", 0x0F);
  entry (root + 64, "LOADER  CFG", 0x20);
  entry (root + 96, "XRBOOT     ", 0x28);
  check (fat_label_in (root, sizeof (root), label) && (strcmp (label, "XRBOOT") == 0),
         "label after deleted, LFN and file entries, archive bit set");
  entry (root + 96, "MY DISK    ", 0x08);
  check (fat_label_in (root, sizeof (root), label) && (strcmp (label, "MY DISK") == 0), "label with a space");
  entry (root + 96, "XRBOOT     ", 0x18);
  check (!fat_label_in (root, sizeof (root), label), "directory is no label");
  memset (root + 96, 0, 32);
  entry (root + 128, "XRBOOT     ", 0x08);
  check (!fat_label_in (root, sizeof (root), label), "no label after the end of the directory");
  check (!fat_label_in (root, 31, label), "short directory");
}

static uint8_t  pattern[3 * CHUNK + 5];

static bool
file_with (char path[32], size_t size)
{
  int  fd;

  snprintf (path, 32, "/tmp/xrboot-test.XXXXXX");
  fd = mkstemp (path);
  return (fd >= 0) && (write (fd, pattern, size) == (ssize_t)size) && (close (fd) == 0);
}

static void
test_files (void)
{
  uint8_t  quest[QUEST_SIZE];
  char     path[32];
  char     hex[65];
  char     expected[65];
  size_t   size;
  size_t   index;

  for (index = 0; index < sizeof (pattern); index++) {
    pattern[index] = (uint8_t)(index * 7 + 1);
  }

  check (file_with (path, QUEST_SIZE) && (read_file (path, quest, QUEST_SIZE, &size) == 0) && (size == QUEST_SIZE) &&
         (memcmp (quest, pattern, QUEST_SIZE) == 0), "read_file of exactly its capacity");
  unlink (path);
  check (file_with (path, QUEST_SIZE + 1) && (read_file (path, quest, QUEST_SIZE, &size) == -1) && (errno == EFBIG),
         "read_file of one byte more than its capacity");
  unlink (path);
  check (file_with (path, QUEST_SIZE - 1) && (read_file (path, quest, QUEST_SIZE, &size) == 0) &&
         (size == QUEST_SIZE - 1), "read_file of less than its capacity");
  unlink (path);
  check (file_with (path, 0) && (read_file (path, quest, QUEST_SIZE, &size) == 0) && (size == 0), "read_file of nothing");
  unlink (path);
  check ((read_file ("/nonexistent/xrboot", quest, QUEST_SIZE, &size) == -1) && (errno == ENOENT),
         "read_file of a missing file");

  check (file_with (path, sizeof (pattern)), "file of 3 chunks and 5 bytes");
  hash_file (path, 0, sizeof (pattern), hex);
  sha256_hex (pattern, sizeof (pattern), expected);
  check (strcmp (hex, expected) == 0, "hash_file over several chunks");
  hash_file (path, 3, CHUNK, hex);
  sha256_hex (pattern + 3, CHUNK, expected);
  check (strcmp (hex, expected) == 0, "hash_file of one chunk at an offset");
  hash_file (path, 0, 0, hex);
  check (strcmp (hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0, "hash_file of nothing");
  unlink (path);
}

static void
pe_image (uint8_t image[0x100], uint32_t pe, uint32_t major, uint32_t minor)
{
  memset (image, 0, 0x100);
  memcpy (image, "MZ", 2);
  put32 (image + 0x3C, pe);
  memcpy (image + pe, "PE", 2);
  put16 (image + pe + 68, major);
  put16 (image + pe + 70, minor);
}

static bool
version_is (const uint8_t *image, size_t size, const char *expected)
{
  uint8_t  *copy = malloc (size ? size : 1);
  char     version[VERSION_SIZE];

  memcpy (copy, image, size);
  payload_version (copy, size, version);
  free (copy);
  return strcmp (version, expected) == 0;
}

static void
test_version (void)
{
  uint8_t  image[0x100];

  pe_image (image, 0x80, 1, 0);
  check (version_is (image, sizeof (image), "1.0"), "image version 1.0");
  pe_image (image, 0x80, 65535, 65535);
  check (version_is (image, sizeof (image), "65535.65535"), "largest image version");
  pe_image (image, 0x80, 0, 0);
  check (version_is (image, sizeof (image), ""), "image version 0.0 is none");
  pe_image (image, 0x80, 0, 9);
  check (version_is (image, 0x80 + 72, "0.9"), "image version at the end");
  check (version_is (image, 0x80 + 71, ""), "image cut inside its version");
  check (version_is (image, 0x3F, "") && version_is (image, 0, ""), "image shorter than a DOS header");
  image[0x81] = 'F';
  check (version_is (image, sizeof (image), ""), "no PE signature");
  pe_image (image, 0x80, 0, 9);
  image[1] = 'M';
  check (version_is (image, sizeof (image), ""), "no MZ signature");
  pe_image (image, 0x80, 0, 9);
  put32 (image + 0x3C, 0xFFFFFFFF);
  check (version_is (image, sizeof (image), ""), "PE header past the end");
}

int
main (void)
{
  test_hashes ();
  test_quest ();
  test_version ();
  test_fat ();
  test_root ();
  test_files ();
  printf ("%s\n", failures ? "FAILED" : "all passed");
  return failures != 0;
}
