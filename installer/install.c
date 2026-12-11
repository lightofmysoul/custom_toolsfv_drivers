#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "xrboot.h"

#define LOADER_DIR    "loader"
#define MAX_NOTE      512

static const char *const  action_names[] = {
  "", "status", "check", "install", "make-xrboot", "toolsfv", "payload", "arm", "disarm", "uninstall"
};

static uint8_t        zeros[TOOLSFV_SIZE];
static char           note[MAX_NOTE];

static const char *
pad_text (enum loader_kind kind)
{
  switch (kind) {
    case LOADER_UNFINISHED:
      return "unfinished format";
    case LOADER_NOT_EMPTY:
      return "not empty, its data is erased";
    default:
      return "blank";
  }
}

static void
plan_payload (const struct state *state, struct plan *plan)
{
  int64_t  reclaimed;
  int64_t  needed;
  int64_t  free_after;

  if (state->payload.embedded) {
    return;
  }

  plan->payload_changes = true;
  plan->payload         = payload_image;
  plan->payload_size    = payload_image_size;
  reclaimed             = (int64_t)((state->payload.size + state->cluster_size - 1) / state->cluster_size);
  needed                = (int64_t)((plan->payload_size + state->cluster_size - 1) / state->cluster_size);
  free_after            = ((int64_t)state->free_clusters + reclaimed - needed) * (int64_t)state->cluster_size;
  if (free_after < FREE_RESERVE) {
    fail ("only %lld bytes of logfs would stay free, keep at least %u", (long long)free_after, FREE_RESERVE);
  }
}

static void
plan_arm (const struct state *state, struct plan *plan)
{
  uint32_t  target[QUEST_FIELDS];

  if (!plan->flash && (state->kind != TOOLSFV_EMBEDDED)) {
    fail ("toolsfv is not the launcher of this xrboot: run --toolsfv or --install first");
  }

  if (!plan->payload_changes && !state->payload.present) {
    fail ("logfs:\\%s is missing: run --payload or --install first", PAYLOAD);
  }

  if (plan->payload_changes || !armed (state->quest)) {
    quest_armed (target, 1);
    quest_patch (state->quest, plan->quest, target);
  }
}

bool
plan_changes (enum action action, const struct state *state, struct plan *plan)
{
  uint32_t        target[QUEST_FIELDS];
  struct payload  next;
  struct statvfs  mount;
  char            point[PATH_MAX];
  bool            install = (action == ACTION_INSTALL) || (action == ACTION_CHECK);
  bool            payload = install || (action == ACTION_PAYLOAD);
  bool            arm = install || (action == ACTION_ARM);
  bool            disarm = (action == ACTION_DISARM) || (action == ACTION_UNINSTALL);

  memset (plan, 0, sizeof (*plan));
  memcpy (plan->quest, state->quest, QUEST_SIZE);
  if ((arm || (action == ACTION_TOOLSFV)) && !state->firmware) {
    printf ("WARNING: firmware version: %s\n", firmware_text (state));
  }

  if (install || (action == ACTION_MAKE_XRBOOT)) {
    if ((state->loader == LOADER_OTHER) || (state->loader == LOADER_SEVERAL) || (state->loader == LOADER_UNKNOWN)) {
      fail ("%s partition: %s", LOADER_LABEL, state->loader_text);
    }

    if (install && (state->loader == LOADER_NOT_EMPTY)) {
      fail ("%s partition: %s: run --make-xrboot first, it erases the partition and formats it", LOADER_LABEL,
            state->loader_text);
    }

    plan->format      = (state->loader == LOADER_BLANK) || (state->loader == LOADER_UNFINISHED) ||
                        (state->loader == LOADER_NOT_EMPTY);
    plan->loader_conf = state->loader != LOADER_READY;
  }

  if (install || (action == ACTION_TOOLSFV)) {
    plan->flash = state->kind != TOOLSFV_EMBEDDED;
  }

  if (payload || arm || disarm) {
    if (quest_state (state->quest) == NULL) {
      fail ("logfs:\\%s is not a known quest state: %s", QUEST_PARAM, quest_text (state->quest));
    }

    if (quest_state (state->param) == NULL) {
      fail ("param copy is not a known quest state with ParamImportRequest 0: %s", quest_text (state->param));
    }
  }

  if (payload) {
    plan_payload (state, plan);
  }

  if ((action == ACTION_PAYLOAD) && plan->payload_changes && armed (state->quest)) {
    fail ("logfs:\\%s is armed, %s can't change under it: run --disarm first", QUEST_PARAM, PAYLOAD);
  }

  if (arm) {
    plan_arm (state, plan);
  }

  if (disarm) {
    quest_disarmed (target);
    quest_patch (state->quest, plan->quest, target);
    plan->payload_changes = (action == ACTION_UNINSTALL) && state->payload.present;
  }

  plan->erase = (action == ACTION_UNINSTALL) && (memcmp (state->toolsfv, zeros, TOOLSFV_SIZE) != 0);

  if (plan->format) {
    printf ("change: %s: %s -> FAT16 labelled %s\n", partitions[LOADER].path, pad_text (state->loader), LOADER_LABEL);
  }

  if (plan->loader_conf) {
    printf ("change: %s %s: %s created\n", LOADER_LABEL, partitions[LOADER].path, LOADER_CONF);
  }

  if (plan->flash) {
    printf ("change: toolsfv: %s -> %s\n", toolsfv_text (state->kind), toolsfv_text (TOOLSFV_EMBEDDED));
  }

  if (plan->payload_changes) {
    payload_of (plan->payload, plan->payload_size, &next);
    printf ("change: logfs:\\%s: %s -> %s\n", PAYLOAD, payload_text (&state->payload),
            next.present ? payload_text (&next) : "removed");
  }

  if (memcmp (plan->quest, state->quest, QUEST_SIZE) != 0) {
    printf ("change: logfs:\\%s: %s -> %s\n", QUEST_PARAM, quest_text (state->quest), quest_text (plan->quest));
  }

  if (plan->erase) {
    printf ("change: toolsfv: %s -> zeros\n", toolsfv_text (state->kind));
  }

  if (plan->flash || plan->erase) {
    require_writable (partitions[TOOLSFV].path);
  }

  if (plan->payload_changes || (memcmp (plan->quest, state->quest, QUEST_SIZE) != 0)) {
    require_writable (partitions[LOGFS].path);
  }

  if (plan->loader_conf && !plan->format && mount_point (partitions[LOADER].path, point, sizeof (point))) {
    if ((statvfs (point, &mount) != 0) || ((mount.f_flag & ST_RDONLY) != 0)) {
      fail ("%s is mounted read-only at %s, nothing written", partitions[LOADER].path, point);
    }
  } else if (plan->format || plan->loader_conf) {
    require_writable (partitions[LOADER].path);
  }

  return plan->format || plan->loader_conf || plan->flash || plan->erase || plan->payload_changes ||
         (memcmp (plan->quest, state->quest, QUEST_SIZE) != 0);
}

static void
write_toolsfv (const uint8_t *image)
{
  const char  *device = partitions[TOOLSFV].path;
  char        expected[65];
  char        hex[65];
  int         fd = open (device, O_RDWR | O_EXCL | O_CLOEXEC);

  if (fd < 0) {
    fail ("%s is in use, nothing written: %s", device, strerror (errno));
  }

  written = note;
  if ((pwrite_full (fd, zeros, FIRST_BLOCK, 0) != 0) || (fsync (fd) != 0) ||
      (pwrite_full (fd, image + FIRST_BLOCK, TOOLSFV_SIZE - FIRST_BLOCK, FIRST_BLOCK) != 0) || (fsync (fd) != 0) ||
      (pwrite_full (fd, image, FIRST_BLOCK, 0) != 0) || (fsync (fd) != 0) || (close (fd) != 0))
  {
    fail ("write %s: %s", device, strerror (errno));
  }

  unused_and_uncached (device);
  hash_file (device, 0, TOOLSFV_SIZE, hex);
  sha256_hex (image, TOOLSFV_SIZE, expected);
  if (strcmp (hex, expected) != 0) {
    fail ("%s reads back with sha256 %s, written %s", device, hex, expected);
  }

  printf ("toolsfv %s: written, sha256 %s\n", device, hex);
}

static void
erase_loader (int fd)
{
  const char  *device = partitions[LOADER].path;
  uint64_t    size = partitions[LOADER].size;
  uint64_t    done;
  size_t      length;
  bool        unfinished;

  for (done = 0; done < size; done += length) {
    length = size - done < sizeof (zeros) ? (size_t)(size - done) : sizeof (zeros);
    if (pwrite_full (fd, zeros, length, done) != 0) {
      fail ("erase %s: %s", device, strerror (errno));
    }
  }

  if ((fsync (fd) != 0) || (ioctl (fd, BLKFLSBUF, 0) != 0)) {
    fail ("erase %s: %s", device, strerror (errno));
  }

  if (loader_blank (device, size, &unfinished) != 1) {
    fail ("%s does not read back blank after the erase", device);
  }
}

static void
format_loader (const struct state *state)
{
  static uint8_t  area[FORMAT_AREA];
  const char      *device = partitions[LOADER].path;
  uint64_t        size = partitions[LOADER].size;
  char            text[sizeof (state->loader_text)];
  char            path[64];
  uint8_t         marker[FIRST_BLOCK];
  int             fd = open (temp_directory (), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);

  if ((fd < 0) || (ftruncate (fd, (off_t)size) != 0)) {
    fail ("image in %s: %s", temp_directory (), strerror (errno));
  }

  format_path (path, sizeof (path), "/proc/self/fd/%d", fd);
  mkfs_xrboot (path);
  if (all_zeros (path, FORMAT_AREA, size - FORMAT_AREA) != 1) {
    fail ("mkfs.fat wrote past the first %u bytes, or the image can't be read", FORMAT_AREA);
  }

  read_partition (path, 0, area, FORMAT_AREA);
  close (fd);
  unused_and_uncached (device);
  fd = open (device, O_RDWR | O_EXCL | O_CLOEXEC);
  if (fd < 0) {
    fail ("%s is in use, nothing written: %s", device, strerror (errno));
  }

  if ((read_pad (text, sizeof (text)) != state->loader) || (strcmp (text, state->loader_text) != 0)) {
    fail ("%s changed since it was read, nothing written", device);
  }

  format_marker (marker);
  written = note;
  if (state->loader == LOADER_NOT_EMPTY) {
    erase_loader (fd);
  }

  if ((pwrite_full (fd, marker, FIRST_BLOCK, 0) != 0) || (fsync (fd) != 0) ||
      (pwrite_full (fd, area + FIRST_BLOCK, FORMAT_AREA - FIRST_BLOCK, FIRST_BLOCK) != 0) || (fsync (fd) != 0) ||
      (pwrite_full (fd, area, FIRST_BLOCK, 0) != 0) || (fsync (fd) != 0) || (close (fd) != 0))
  {
    fail ("write %s: %s", device, strerror (errno));
  }
}

static void
prepare_loader (const struct state *state, const struct plan *plan)
{
  const char  *device = partitions[LOADER].path;
  char        root[PATH_MAX];
  char        path[PATH_MAX];
  char        summary[256];
  bool        temporary;
  int         fd;

  if (plan->format) {
    format_loader (state);
  }

  if (plan->loader_conf) {
    written   = note;
    temporary = !mount_point (device, root, sizeof (root));
    if (temporary) {
      mount_vfat (device, false, root);
    }

    format_path (path, sizeof (path), "%s/%s", root, LOADER_DIR);
    if ((mkdir (path, 0755) != 0) && (errno != EEXIST)) {
      fail ("mkdir %s: %s", path, strerror (errno));
    }

    format_path (path, sizeof (path), "%s/%s", root, LOADER_CONF);
    fd = open (path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if ((fd < 0) || (fsync (fd) != 0) || (close (fd) != 0)) {
      fail ("create %s: %s", path, strerror (errno));
    }

    format_path (path, sizeof (path), "%s/%s", root, LOADER_DIR);
    if ((fsync_directory (path) != 0) || (fsync_directory (root) != 0)) {
      fail ("fsync %s: %s", path, strerror (errno));
    }

    if (temporary) {
      umount_vfat (device, root);
    }
  }

  if (plan->format) {
    fsck_clean (device, summary, sizeof (summary));
    printf ("%s %s: formatted, %s\n", LOADER_LABEL, device, summary);
  } else {
    printf ("%s %s: %s created\n", LOADER_LABEL, device, LOADER_CONF);
  }
}

static void
write_quest (const char *directory, const uint8_t *old, const uint8_t *quest)
{
  char     path[PATH_MAX];
  uint8_t  current[QUEST_SIZE + 1];
  ssize_t  got;
  int      fd;

  format_path (path, sizeof (path), "%s/%s", directory, QUEST_PARAM);
  fd = open (path, O_RDWR | O_CLOEXEC);
  if ((fd < 0) || ((got = pread (fd, current, sizeof (current), 0)) < 0)) {
    fail ("read logfs:\\%s: %s", QUEST_PARAM, strerror (errno));
  }

  if ((got != QUEST_SIZE) || (memcmp (current, old, QUEST_SIZE) != 0)) {
    fail ("logfs:\\%s changed since it was read", QUEST_PARAM);
  }

  if ((pwrite_full (fd, quest, QUEST_SIZE, 0) != 0) || (fsync (fd) != 0) || (close (fd) != 0)) {
    fail ("write logfs:\\%s: %s", QUEST_PARAM, strerror (errno));
  }
}

static void
write_logfs (const struct state *state, const struct plan *plan)
{
  const char     *device = partitions[LOGFS].path;
  const uint8_t  *quest = state->quest;
  uint8_t        disarmed[QUEST_SIZE];
  uint32_t       target[QUEST_FIELDS];
  char           directory[PATH_MAX];
  char           path[PATH_MAX];
  int            fd;

  mount_vfat (device, false, directory);
  written = note;
  if (plan->payload_changes) {
    if (armed (quest)) {
      quest_disarmed (target);
      quest_patch (quest, disarmed, target);
      write_quest (directory, quest, disarmed);
      quest = disarmed;
    }

    format_path (path, sizeof (path), "%s/%s", directory, PAYLOAD);
    if ((unlink (path) != 0) && (errno != ENOENT)) {
      fail ("unlink logfs:\\%s: %s", PAYLOAD, strerror (errno));
    }

    if (plan->payload != NULL) {
      fd = open (path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
      if ((fd < 0) || (pwrite_full (fd, plan->payload, plan->payload_size, 0) != 0) || (fsync (fd) != 0) ||
          (close (fd) != 0))
      {
        fail ("write logfs:\\%s: %s", PAYLOAD, strerror (errno));
      }
    }

    if (fsync_directory (directory) != 0) {
      fail ("fsync %s: %s", directory, strerror (errno));
    }
  }

  if (memcmp (plan->quest, quest, QUEST_SIZE) != 0) {
    write_quest (directory, quest, plan->quest);
  }

  umount_vfat (device, directory);
}

static void
verify_logfs (const struct state *state, const struct plan *plan)
{
  const char      *device = partitions[LOGFS].path;
  struct payload  expected = state->payload;
  struct payload  back;
  uint8_t         quest[QUEST_SIZE];
  char            directory[PATH_MAX];
  char            summary[256];

  if (plan->payload_changes) {
    payload_of (plan->payload, plan->payload_size, &expected);
  }

  fsck_logfs (summary, sizeof (summary));
  mount_vfat (device, true, directory);
  read_payload (directory, &back);
  if ((back.present != expected.present) || (back.size != expected.size) ||
      (strcmp (back.sha256, expected.sha256) != 0))
  {
    fail ("logfs:\\%s reads back %s", PAYLOAD, back.present ? "with other content" : "missing");
  }

  if (!read_quest (directory, quest) || (memcmp (quest, plan->quest, QUEST_SIZE) != 0)) {
    fail ("logfs:\\%s reads back with other bytes", QUEST_PARAM);
  }

  umount_vfat (device, directory);
  printf ("logfs %s: written, %s\n", device, summary);
}

void
execute (enum action action, const struct state *state, const struct plan *plan)
{
  if (plan->format || plan->loader_conf) {
    snprintf (note, sizeof (note), "!!! %s WAS WRITTEN and may be half done: run --%s again.\n", LOADER_LABEL,
              action_names[action]);
    prepare_loader (state, plan);
  }

  if (plan->flash) {
    snprintf (note, sizeof (note), "!!! toolsfv WAS WRITTEN and may hold anything. Do not reboot before --toolsfv "
              "or --install wrote it again.\n");
    write_toolsfv (toolsfv_image);
  }

  if (plan->payload_changes || (memcmp (plan->quest, state->quest, QUEST_SIZE) != 0)) {
    if (armed (state->quest) || armed (plan->quest)) {
      snprintf (note, sizeof (note), "!!! logfs WAS WRITTEN (%s) and may be armed. Do not reboot until --status "
                "looks right.\n", action_names[action]);
    } else {
      snprintf (note, sizeof (note), "!!! logfs WAS WRITTEN (%s) and may be half done: run --%s again.\n",
                action_names[action], action_names[action]);
    }

    write_logfs (state, plan);
    verify_logfs (state, plan);
  }

  if (plan->erase) {
    snprintf (note, sizeof (note), "!!! toolsfv WAS WRITTEN and may hold anything. Do not reboot before --uninstall "
              "zeroed it.\n");
    write_toolsfv (zeros);
  }

  written = NULL;
}
