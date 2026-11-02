#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "xrboot.h"

#define SYS_BLOCK  "/sys/class/block"

struct candidate  loader_candidates[MAX_CANDIDATES];
size_t            loader_candidate_count;
char              loader_missing[160];

struct partition  partitions[PARTITIONS] = {
  { "logfs",   LOGFS_SIZE,   NULL,         "", "" },
  { "param",   PARAM_SIZE,   NULL,         "", "" },
  { "toolsfv", TOOLSFV_SIZE, TOOLSFV_TYPE, "", "" },
  { "uefi",    UEFI_SIZE,    NULL,         "", "" },
  { "pad",     0,            NULL,         "", "" }
};

static uint64_t
le16 (const uint8_t *bytes)
{
  return bytes[0] | (uint64_t)bytes[1] << 8;
}

static uint64_t
le32 (const uint8_t *bytes)
{
  return le16 (bytes) | le16 (bytes + 2) << 16;
}

static uint64_t
le64 (const uint8_t *bytes)
{
  return le32 (bytes) | le32 (bytes + 4) << 32;
}

static int
read_sys (const char *path, char *text, size_t size)
{
  int      fd = open (path, O_RDONLY | O_CLOEXEC);
  ssize_t  got;

  if (fd < 0) {
    return -1;
  }

  got = read (fd, text, size - 1);
  close (fd);
  if (got < 0) {
    return -1;
  }

  text[got] = '\0';
  return 0;
}

static int
uevent_value (const char *sysname, const char *key, char *value, size_t size)
{
  char    path[PATH_MAX];
  char    text[4096];
  char    *line;
  char    *next;
  size_t  length = strlen (key);

  format_path (path, sizeof (path), SYS_BLOCK "/%s/uevent", sysname);
  if (read_sys (path, text, sizeof (text)) != 0) {
    return -1;
  }

  for (line = strtok_r (text, "\n", &next); line != NULL; line = strtok_r (NULL, "\n", &next)) {
    if ((strncmp (line, key, length) == 0) && (line[length] == '=')) {
      snprintf (value, size, "%s", line + length + 1);
      return 0;
    }
  }

  return -1;
}

static uint64_t
sys_number (const char *sysname, const char *attribute)
{
  char                path[PATH_MAX];
  char                text[64];
  char                *end;
  long long unsigned  value;

  format_path (path, sizeof (path), SYS_BLOCK "/%s/%s", sysname, attribute);
  if (read_sys (path, text, sizeof (text)) != 0) {
    fail ("%s: %s", path, strerror (errno));
  }

  value = strtoull (text, &end, 10);
  if ((end == text) || ((*end != '\n') && (*end != '\0'))) {
    fail ("%s: not a number", path);
  }

  return value;
}

static bool
is_device (const char *path, const char *sysname)
{
  char         major[16];
  char         minor[16];
  struct stat  info;

  return (uevent_value (sysname, "MAJOR", major, sizeof (major)) == 0) &&
         (uevent_value (sysname, "MINOR", minor, sizeof (minor)) == 0) && (stat (path, &info) == 0) &&
         S_ISBLK (info.st_mode) && (info.st_rdev == makedev (strtoul (major, NULL, 10), strtoul (minor, NULL, 10)));
}

static void
device_node (const char *sysname, char *path, size_t size)
{
  static const char *const  directories[] = { "/dev", "/dev/block" };
  char                      name[NAME_MAX + 1];
  size_t                    index;

  if (uevent_value (sysname, "DEVNAME", name, sizeof (name)) == 0) {
    for (index = 0; index < sizeof (directories) / sizeof (directories[0]); index++) {
      format_path (path, size, "%s/%s", directories[index], name);
      if (is_device (path, sysname)) {
        return;
      }
    }
  }

  fail ("%s: no block device for it in /dev or /dev/block", sysname);
}

static void
parent_disk (const char *sysname, char *disk, size_t size)
{
  char  path[PATH_MAX];
  char  real[PATH_MAX];

  format_path (path, sizeof (path), SYS_BLOCK "/%s", sysname);
  if (realpath (path, real) == NULL) {
    fail ("%s: %s", path, strerror (errno));
  }

  *strrchr (real, '/') = '\0';
  format_path (disk, size, "%s", strrchr (real, '/') + 1);
}

static void
guid_text (const uint8_t *bytes, char text[37])
{
  snprintf (text, 37, "%08llx-%04llx-%04llx-%02x%02x-%02x%02x%02x%02x%02x%02x", (long long unsigned)le32 (bytes),
            (long long unsigned)le16 (bytes + 4), (long long unsigned)le16 (bytes + 6), bytes[8], bytes[9],
            bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
}

static void
check_partition_type (const struct partition *partition)
{
  char      disk[NAME_MAX + 1];
  char      disk_node[PATH_MAX];
  char      name[37];
  char      type[37];
  uint8_t   header[92];
  uint8_t   entry[128];
  uint64_t  number = sys_number (partition->sysname, "partition");
  uint64_t  start = sys_number (partition->sysname, "start");
  uint64_t  block, entries, count, entry_size;
  int       index;
  int       fd;

  parent_disk (partition->sysname, disk, sizeof (disk));
  block = sys_number (disk, "queue/logical_block_size");
  device_node (disk, disk_node, sizeof (disk_node));
  fd = open (disk_node, O_RDONLY | O_CLOEXEC);
  if ((fd < 0) || (pread_full (fd, header, sizeof (header), block) != 0)) {
    fail ("%s: %s", disk_node, strerror (errno));
  }

  entries    = le64 (header + 72);
  count      = le32 (header + 80);
  entry_size = le32 (header + 84);
  if ((memcmp (header, "EFI PART", 8) != 0) || (number < 1) || (number > count) || (entry_size < sizeof (entry))) {
    fail ("%s: no GPT entry for partition %llu", disk_node, (long long unsigned)number);
  }

  if (pread_full (fd, entry, sizeof (entry), entries * block + (number - 1) * entry_size) != 0) {
    fail ("%s: %s", disk_node, strerror (errno));
  }

  close (fd);
  for (index = 0; (index < 36) && (le16 (entry + 56 + 2 * index) != 0); index++) {
    name[index] = le16 (entry + 56 + 2 * index) < 0x80 ? (char)entry[56 + 2 * index] : '?';
  }

  name[index] = '\0';
  guid_text (entry, type);
  if (strcmp (name, partition->label) != 0) {
    fail ("%s: GPT entry %llu is named %s", partition->path, (long long unsigned)number, name);
  }

  if (le64 (entry + 32) * block != start * 512) {
    fail ("%s: GPT entry %llu starts elsewhere", partition->path, (long long unsigned)number);
  }

  if (strcmp (type, partition->type) != 0) {
    fail ("%s (%s): partition type %s, expected %s", partition->path, partition->label, type, partition->type);
  }
}

static void
use_override (struct partition *partition, const char *override)
{
  char  real[PATH_MAX];
  char  path[PATH_MAX];
  char  disk[NAME_MAX + 1];

  if (realpath (override, real) == NULL) {
    fail ("%s: %s", override, strerror (errno));
  }

  format_path (partition->path, sizeof (partition->path), "%s", real);
  format_path (partition->sysname, sizeof (partition->sysname), "%s", strrchr (real, '/') + 1);
  format_path (path, sizeof (path), SYS_BLOCK "/%s/partition", partition->sysname);
  if (access (path, F_OK) == 0) {
    parent_disk (partition->sysname, disk, sizeof (disk));
  } else {
    format_path (disk, sizeof (disk), "%s", partition->sysname);
  }

  format_path (path, sizeof (path), SYS_BLOCK "/%s/loop", disk);
  if ((access (path, F_OK) != 0) || !is_device (real, partition->sysname)) {
    fail ("%s: not a loop device or its partition, the device options are for tests only", override);
  }
}

static void
find_partition (struct partition *partition, const char *override)
{
  char           found[512] = "";
  char           name[256];
  int            count = 0;
  DIR            *directory;
  struct dirent  *entry;
  uint64_t       size;

  if (override != NULL) {
    use_override (partition, override);
  } else {
    directory = opendir (SYS_BLOCK);
    if (directory == NULL) {
      fail ("%s: %s", SYS_BLOCK, strerror (errno));
    }

    while ((entry = readdir (directory)) != NULL) {
      if ((entry->d_name[0] == '.') || (uevent_value (entry->d_name, "PARTNAME", name, sizeof (name)) != 0) ||
          (strcmp (name, partition->label) != 0))
      {
        continue;
      }

      snprintf (found + strlen (found), sizeof (found) - strlen (found), " %s", entry->d_name);
      format_path (partition->sysname, sizeof (partition->sysname), "%s", entry->d_name);
      count++;
    }

    closedir (directory);
    if (count != 1) {
      fail ("partition label %s: expected exactly one device, found %d:%s", partition->label, count, found);
    }

    device_node (partition->sysname, partition->path, sizeof (partition->path));
    if (partition->type != NULL) {
      check_partition_type (partition);
    }
  }

  size = sys_number (partition->sysname, "size") * 512;
  if (size != partition->size) {
    fail ("%s (%s): size %#llx, expected %#llx", partition->path, partition->label, (long long unsigned)size,
          (long long unsigned)partition->size);
  }
}

static bool
storage_host (const char *disk, char host[PATH_MAX])
{
  char  path[PATH_MAX];

  format_path (path, sizeof (path), SYS_BLOCK "/%s/device/../..", disk);
  return realpath (path, host) != NULL;
}

static void
add_candidate (const char *path, const char *sysname)
{
  struct candidate  *candidate;

  if (loader_candidate_count == MAX_CANDIDATES) {
    fail ("more than %d partitions to look for %s on", MAX_CANDIDATES, LOADER_LABEL);
  }

  candidate = &loader_candidates[loader_candidate_count++];
  format_path (candidate->path, sizeof (candidate->path), "%s", path);
  candidate->size = sys_number (sysname, "size") * 512;
}

static void
find_candidates (const char *disk)
{
  char           host[PATH_MAX];
  char           other[PATH_MAX];
  char           parent[NAME_MAX + 1];
  char           path[PATH_MAX];
  DIR            *directory;
  struct dirent  *entry;
  bool           hosted = storage_host (disk, host);

  directory = opendir (SYS_BLOCK);
  if (directory == NULL) {
    fail ("%s: %s", SYS_BLOCK, strerror (errno));
  }

  while ((entry = readdir (directory)) != NULL) {
    format_path (path, sizeof (path), SYS_BLOCK "/%s/partition", entry->d_name);
    if ((entry->d_name[0] == '.') || (access (path, F_OK) != 0)) {
      continue;
    }

    parent_disk (entry->d_name, parent, sizeof (parent));
    if (hosted ? storage_host (parent, other) && (strcmp (other, host) == 0) : (strcmp (parent, disk) == 0)) {
      device_node (entry->d_name, path, sizeof (path));
      add_candidate (path, entry->d_name);
    }
  }

  closedir (directory);
}

static void
find_loader (struct partition *loader, const struct partition *toolsfv, const char *const *overrides, size_t count)
{
  struct partition  test;
  char              disk[NAME_MAX + 1];
  char              path[PATH_MAX];
  char              name[256] = "";
  uint64_t          start;
  uint64_t          last = 0;
  size_t            index;
  DIR               *directory;
  struct dirent     *entry;

  if (count > 0) {
    for (index = 0; index < count; index++) {
      use_override (&test, overrides[index]);
      add_candidate (test.path, test.sysname);
    }

    use_override (loader, overrides[0]);
  } else {
    parent_disk (toolsfv->sysname, disk, sizeof (disk));
    format_path (path, sizeof (path), SYS_BLOCK "/%s", disk);
    directory = opendir (path);
    if (directory == NULL) {
      fail ("%s: %s", path, strerror (errno));
    }

    while ((entry = readdir (directory)) != NULL) {
      format_path (path, sizeof (path), SYS_BLOCK "/%s/%s/partition", disk, entry->d_name);
      if ((entry->d_name[0] == '.') || (access (path, F_OK) != 0)) {
        continue;
      }

      start = sys_number (entry->d_name, "start");
      if (start >= last) {
        last = start;
        format_path (loader->sysname, sizeof (loader->sysname), "%s", entry->d_name);
      }
    }

    closedir (directory);
    if (loader->sysname[0] != '\0') {
      uevent_value (loader->sysname, "PARTNAME", name, sizeof (name));
    }

    find_candidates (disk);
    if (strcmp (name, loader->label) != 0) {
      snprintf (loader_missing, sizeof (loader_missing), "the last partition of %.31s is named \"%.63s\", not %s",
                disk, name, loader->label);
      return;
    }

    device_node (loader->sysname, loader->path, sizeof (loader->path));
  }

  loader->size = sys_number (loader->sysname, "size") * 512;
}

void
find_partitions (const char *const overrides[PARTITIONS], const char *const *loaders, size_t loader_count)
{
  int  index;

  for (index = LOGFS; index < LOADER; index++) {
    find_partition (&partitions[index], overrides[index]);
  }

  find_loader (&partitions[LOADER], &partitions[TOOLSFV], loaders, loader_count);
}

void
read_partition (const char *path, uint64_t offset, void *buffer, size_t size)
{
  int  fd = open (path, O_RDONLY | O_CLOEXEC);

  if ((fd < 0) || (pread_full (fd, buffer, size, offset) != 0)) {
    fail ("read %s at %#llx: %s", path, (long long unsigned)offset, strerror (errno));
  }

  close (fd);
}

void
unused_and_uncached (const char *path)
{
  int  fd = open (path, O_RDONLY | O_EXCL | O_CLOEXEC);

  if (fd < 0) {
    fail ("%s is in use (mounted?): %s", path, strerror (errno));
  }

  if (ioctl (fd, BLKFLSBUF, 0) != 0) {
    fail ("BLKFLSBUF %s: %s", path, strerror (errno));
  }

  close (fd);
}

void
require_writable (const char *path)
{
  int  read_only = 0;
  int  fd = open (path, O_RDWR | O_EXCL | O_CLOEXEC);

  if (fd < 0) {
    fail ("%s can't be opened for writing, nothing written: %s", path, strerror (errno));
  }

  if (ioctl (fd, BLKROGET, &read_only) != 0) {
    fail ("BLKROGET %s: %s", path, strerror (errno));
  }

  close (fd);
  if (read_only) {
    fail ("%s is read-only, nothing written", path);
  }
}

static int
read_at (void *context, void *buffer, size_t size, uint64_t offset)
{
  return pread_full (*(int *)context, buffer, size, offset);
}

void
read_volume (const char *device, struct volume *volume)
{
  static uint8_t     root[MAX_ROOT];
  struct fat_layout  layout;
  uint8_t            boot[FIRST_BLOCK];
  size_t             size = 0;
  const char         *problem;
  off_t              end = -1;
  int                fd = open (device, O_RDONLY | O_CLOEXEC);

  memset (volume, 0, sizeof (*volume));
  if ((fd < 0) || ((end = lseek (fd, 0, SEEK_END)) < 0) || (pread_full (fd, boot, sizeof (boot), 0) != 0) ||
      (fat_parse (boot, sizeof (boot), &layout) && (fat_root (&layout, (uint64_t)end, read_at, &fd, root, &size) != 0)))
  {
    snprintf (volume->error, sizeof (volume->error), "%s", strerror (errno));
  } else {
    fat_label_in (root, size, volume->label);
    problem = fat_mountable (boot, sizeof (boot));
    if ((problem == NULL) && (volume->label[0] == '\0')) {
      problem = "a FAT without a volume label";
    }

    snprintf (volume->problem, sizeof (volume->problem), "%s", problem != NULL ? problem : "");
  }

  if (fd >= 0) {
    close (fd);
  }
}

void
format_marker (uint8_t block[FIRST_BLOCK])
{
  memset (block, 0, FIRST_BLOCK);
  memcpy (block, FORMAT_MARKER, sizeof (FORMAT_MARKER) - 1);
}

int
all_zeros (const char *path, uint64_t offset, uint64_t size)
{
  uint8_t   chunk[CHUNK];
  uint64_t  done;
  size_t    length;
  size_t    index;
  uint8_t   bits = 0;
  int       status = 0;
  int       fd = open (path, O_RDONLY | O_CLOEXEC);

  for (done = 0; (fd >= 0) && (status == 0) && (bits == 0) && (done < size); done += length) {
    length = size - done < CHUNK ? (size_t)(size - done) : CHUNK;
    status = pread_full (fd, chunk, length, offset + done);
    for (index = 0; (status == 0) && (index < length); index++) {
      bits |= chunk[index];
    }
  }

  if (fd >= 0) {
    close (fd);
  }

  return (fd < 0) || (status != 0) ? -1 : bits == 0;
}
