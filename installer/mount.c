#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include "xrboot.h"

#define MOUNTINFO  "/proc/self/mountinfo"

void
private_mount_namespace (void)
{
  if (unshare (CLONE_NEWNS) != 0) {
    fail ("unshare (CLONE_NEWNS): %s", strerror (errno));
  }

  if (mount ("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
    fail ("mount --make-rprivate /: %s", strerror (errno));
  }
}

const char *
temp_directory (void)
{
  static const char *const  parents[] = { "/tmp", "/data/local/tmp", "/dev" };
  const char                *parent = getenv ("TMPDIR");
  struct stat               info;
  size_t                    index;

  for (index = 0; ((parent == NULL) || (stat (parent, &info) != 0) || !S_ISDIR (info.st_mode)) &&
       (index < sizeof (parents) / sizeof (parents[0])); index++)
  {
    parent = parents[index];
  }

  return parent;
}

bool
try_mount_vfat (const char *device, bool read_only, char directory[PATH_MAX], char *error, size_t size)
{
  int  fd = open (device, O_RDONLY | O_EXCL | O_CLOEXEC);
  int  saved;

  if ((fd < 0) || (ioctl (fd, BLKFLSBUF, 0) != 0)) {
    snprintf (error, size, "%s is in use (mounted?): %s", device, strerror (errno));
    if (fd >= 0) {
      close (fd);
    }

    return false;
  }

  close (fd);
  format_path (directory, PATH_MAX, "%s/xrboot.XXXXXX", temp_directory ());
  if (mkdtemp (directory) == NULL) {
    fail ("mkdtemp %s: %s", directory, strerror (errno));
  }

  if (mount (device, directory, "vfat", MS_NOATIME | MS_NODEV | MS_NOSUID | MS_NOEXEC | (read_only ? MS_RDONLY : 0),
             NULL) != 0)
  {
    saved = errno;
    rmdir (directory);
    snprintf (error, size, "mount -o %s %s failed: %s", read_only ? "ro" : "rw", device, strerror (saved));
    return false;
  }

  return true;
}

void
mount_vfat (const char *device, bool read_only, char directory[PATH_MAX])
{
  char  error[PATH_MAX + 128];

  if (!try_mount_vfat (device, read_only, directory, error, sizeof (error))) {
    fail ("%s", error);
  }
}

void
umount_vfat (const char *device, const char *directory)
{
  if (umount (directory) != 0) {
    fail ("umount %s failed: %s", directory, strerror (errno));
  }

  rmdir (directory);
  unused_and_uncached (device);
}

bool
mount_point (const char *device, char *path, size_t size)
{
  struct stat  info;
  char         line[3 * PATH_MAX];
  char         root[PATH_MAX];
  char         point[PATH_MAX];
  char         *separator;
  unsigned     major, minor;
  size_t       used, index;
  FILE         *mounts;

  if (stat (device, &info) != 0) {
    fail ("%s: %s", device, strerror (errno));
  }

  mounts = fopen (MOUNTINFO, "re");
  if (mounts == NULL) {
    fail ("%s: %s", MOUNTINFO, strerror (errno));
  }

  while (fgets (line, sizeof (line), mounts) != NULL) {
    separator = strstr (line, " - ");
    if ((sscanf (line, "%*u %*u %u:%u %4095s %4095s", &major, &minor, root, point) != 4) ||
        (makedev (major, minor) != info.st_rdev) || (strcmp (root, "/") != 0) || (separator == NULL) ||
        (strncmp (separator + 3, "vfat ", 5) != 0))
    {
      continue;
    }

    for (used = index = 0; (point[index] != '\0') && (used + 1 < size); used++) {
      if ((point[index] == '\\') && (strlen (point + index) >= 4)) {
        path[used] = (char)strtoul ((char[4]){ point[index + 1], point[index + 2], point[index + 3], 0 }, NULL, 8);
        index     += 4;
      } else {
        path[used] = point[index++];
      }
    }

    path[used] = '\0';
    fclose (mounts);
    return true;
  }

  fclose (mounts);
  return false;
}
