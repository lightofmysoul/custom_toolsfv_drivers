#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "xrboot.h"

static const struct {
  const char  *version;
  const char  *uefi_sha256;
} firmwares[] = {
  { "I610UEU1AYIA", "d65cf173868a4a91faeaeff41fb1948944372557cbd07e8d0ac6991cbbf362ee" },
  { "I610UEU2AZCI", "3cdc4508e1e6f1a8f8828eed32e5e92203a0e2768074f4fa992603cd4ed48650" }
};

const char *
toolsfv_text (enum toolsfv_kind kind)
{
  switch (kind) {
    case TOOLSFV_EMBEDDED:
      return "the launcher of this xrboot";
    case TOOLSFV_NO_FV:
      return "no firmware volume, QcomBds mounts nothing";
    default:
      return "another firmware volume";
  }
}

const char *
payload_text (const struct payload *payload)
{
  static char  texts[2][256];
  static int   next;
  char         *text = texts[next++ % 2];
  char         name[64] = "";

  if (!payload->present) {
    return "none";
  }

  if (payload->embedded) {
    snprintf (name, sizeof (name), "XrBoot %s of this xrboot, ", payload->version);
  } else if (payload->version[0] != '\0') {
    snprintf (name, sizeof (name), "version %s, ", payload->version);
  }

  snprintf (text, sizeof (texts[0]), "%s%llu bytes, sha256 %s, crc32 0x%08X", name,
            (long long unsigned)payload->size, payload->sha256, payload->crc32);
  return text;
}

void
payload_of (const uint8_t *data, size_t size, struct payload *payload)
{
  memset (payload, 0, sizeof (*payload));
  if (data != NULL) {
    payload->present  = true;
    payload->embedded = same (data, size, payload_image, payload_image_size);
    payload->size     = size;
    payload->crc32    = crc32 (0, data, size);
    sha256_hex (data, size, payload->sha256);
    payload_version (data, size, payload->version);
  }
}

void
read_payload (const char *directory, struct payload *payload)
{
  uint8_t        chunk[CHUNK];
  struct sha256  ctx;
  char           path[PATH_MAX];
  ssize_t        got = 0;
  int            fd;

  memset (payload, 0, sizeof (*payload));
  format_path (path, sizeof (path), "%s/%s", directory, PAYLOAD);
  fd = open (path, O_RDONLY | O_CLOEXEC);
  if ((fd < 0) && (errno == ENOENT)) {
    return;
  }

  payload->present  = true;
  payload->embedded = true;
  sha256_init (&ctx);
  while ((fd >= 0) && ((got = read (fd, chunk, sizeof (chunk))) != 0)) {
    if ((got < 0) && (errno == EINTR)) {
      continue;
    }

    if (got < 0) {
      break;
    }

    if (payload->size == 0) {
      payload_version (chunk, (size_t)got, payload->version);
    }

    payload->embedded = payload->embedded && (payload->size + (size_t)got <= payload_image_size) &&
                        (memcmp (chunk, payload_image + payload->size, (size_t)got) == 0);
    payload->crc32    = crc32 (payload->crc32, chunk, (size_t)got);
    payload->size    += (size_t)got;
    sha256_update (&ctx, chunk, (size_t)got);
  }

  if ((fd < 0) || (got < 0)) {
    fail ("read %s: %s", path, strerror (errno));
  }

  close (fd);
  payload->embedded = payload->embedded && (payload->size == payload_image_size);
  sha256_final_hex (&ctx, payload->sha256);
}

bool
read_quest (const char *directory, uint8_t quest[QUEST_SIZE])
{
  char    path[PATH_MAX];
  size_t  size;

  format_path (path, sizeof (path), "%s/%s", directory, QUEST_PARAM);
  if (read_file (path, quest, QUEST_SIZE, &size) == 0) {
    return size == QUEST_SIZE;
  }

  if ((errno != ENOENT) && (errno != EFBIG)) {
    fail ("read %s: %s", path, strerror (errno));
  }

  return false;
}

enum toolsfv_kind
classify (const uint8_t *toolsfv)
{
  if (memcmp (toolsfv, toolsfv_image, TOOLSFV_SIZE) == 0) {
    return TOOLSFV_EMBEDDED;
  }

  return has_fv (toolsfv, TOOLSFV_SIZE) ? TOOLSFV_OTHER_FV : TOOLSFV_NO_FV;
}

bool
armed (const uint8_t *quest)
{
  const char  *state = quest_state (quest);

  return (state != NULL) && (strcmp (state, "armed") == 0);
}

int
loader_blank (const char *path, uint64_t size, bool *unfinished)
{
  static const uint8_t  zero[FIRST_BLOCK];
  uint8_t               marker[FIRST_BLOCK];
  uint8_t               first[FIRST_BLOCK];
  uint64_t              start;
  int                   fd = open (path, O_RDONLY | O_CLOEXEC);
  int                   status = fd < 0 ? -1 : pread_full (fd, first, sizeof (first), 0);

  if (fd >= 0) {
    close (fd);
  }

  if (status != 0) {
    return -1;
  }

  format_marker (marker);
  *unfinished = memcmp (first, marker, sizeof (first)) == 0;
  if ((size <= FORMAT_AREA) || (!*unfinished && (memcmp (first, zero, sizeof (first)) != 0))) {
    return 0;
  }

  start = *unfinished ? FORMAT_AREA : FIRST_BLOCK;
  return all_zeros (path, start, size - start);
}

enum loader_kind
read_pad (char *text, size_t room)
{
  const struct partition  *pad = &partitions[LOADER];
  struct volume           volume;
  bool                    unfinished = false;
  int                     blank;

  if (pad->size <= FORMAT_AREA) {
    snprintf (text, room, "NOT FOUND (no partition is labelled %s, and %.63s is too small to format)", LOADER_LABEL,
              pad->path);
    return LOADER_OTHER;
  }

  read_volume (pad->path, &volume);
  blank = loader_blank (pad->path, pad->size, &unfinished);
  if (blank == 1) {
    snprintf (text, room, "NOT FORMATTED (%.63s %s)", pad->path, unfinished ? "holds an unfinished format" : "is blank");
    return unfinished ? LOADER_UNFINISHED : LOADER_BLANK;
  }

  if (blank < 0) {
    snprintf (text, room, "UNREADABLE (%.63s can't be read: %s)", pad->path, strerror (errno));
    return LOADER_UNKNOWN;
  }

  if (volume.problem[0] != '\0') {
    snprintf (text, room, "NOT EMPTY (%.63s holds data: %s)", pad->path, volume.problem);
  } else {
    snprintf (text, room, "NOT EMPTY (%.63s holds data: a FAT labelled %s)", pad->path, volume.label);
  }

  return LOADER_NOT_EMPTY;
}

static enum loader_kind
read_loader (struct state *state)
{
  struct partition  *loader = &partitions[LOADER];
  char              *text = state->loader_text;
  size_t            room = sizeof (state->loader_text);
  struct volume     volume;
  char              problem[96] = "";
  char              unreadable[192] = "";
  char              error[PATH_MAX + 128];
  char              directory[PATH_MAX];
  char              path[PATH_MAX];
  size_t            found[2] = { 0, 0 };
  size_t            count = 0;
  size_t            index;
  bool              temporary;
  bool              present;

  for (index = 0; index < loader_candidate_count; index++) {
    read_volume (loader_candidates[index].path, &volume);
    if ((volume.error[0] != '\0') && (unreadable[0] == '\0')) {
      snprintf (unreadable, sizeof (unreadable), "%.63s can't be read: %.95s", loader_candidates[index].path,
                volume.error);
    }

    if (strcmp (volume.label, LOADER_LABEL) != 0) {
      continue;
    }

    if (count == 0) {
      snprintf (problem, sizeof (problem), "%s", volume.problem);
    }

    if (count < 2) {
      found[count] = index;
    }

    count++;
  }

  if (count > 1) {
    snprintf (text, room, "SEVERAL (%s and %s%s, XrBoot takes whichever it finds first)",
              loader_candidates[found[0]].path, loader_candidates[found[1]].path, count > 2 ? " and more" : "");
    return LOADER_SEVERAL;
  }

  if (unreadable[0] != '\0') {
    if (count == 1) {
      snprintf (text, room, "UNREADABLE (%s is labelled %s, but %s)", loader_candidates[found[0]].path, LOADER_LABEL,
                unreadable);
    } else {
      snprintf (text, room, "UNREADABLE (%s)", unreadable);
    }

    return LOADER_UNKNOWN;
  }

  if (count == 1) {
    format_path (loader->path, sizeof (loader->path), "%s", loader_candidates[found[0]].path);
    loader->size = loader_candidates[found[0]].size;
    if (problem[0] != '\0') {
      snprintf (text, room, "FAT ERROR (%.63s: %s)", loader->path, problem);
      return LOADER_OTHER;
    }

    temporary = !mount_point (loader->path, directory, sizeof (directory));
    if (temporary && !try_mount_vfat (loader->path, true, directory, error, sizeof (error))) {
      snprintf (text, room, "UNREADABLE (%.63s can't be checked: %.300s)", loader->path, error);
      return LOADER_UNKNOWN;
    }

    format_path (path, sizeof (path), "%s/%s", directory, LOADER_CONF);
    present = access (path, F_OK) == 0;
    if (temporary) {
      umount_vfat (loader->path, directory);
    }

    if (!present) {
      snprintf (text, room, "INCOMPLETE (%.63s has no %s)", loader->path, LOADER_CONF);
      return LOADER_NO_CONF;
    }

    snprintf (text, room, "OK (%.63s)", loader->path);
    return LOADER_READY;
  }

  if (loader->path[0] == '\0') {
    snprintf (text, room, "NOT FOUND (no partition is labelled %s, and %s)", LOADER_LABEL, loader_missing);
    return LOADER_OTHER;
  }

  return read_pad (text, room);
}

static void
firmware_version (const uint8_t *uefi, char version[33])
{
  const uint8_t  *signer = memmem (uefi, UEFI_SIZE, SIGNER, sizeof (SIGNER) - 1);
  size_t         length;

  version[0] = '\0';
  if ((signer == NULL) || (signer + SIGNER_VERSION + 32 > uefi + UEFI_SIZE)) {
    return;
  }

  for (length = 0; (length < 32) && (((signer[SIGNER_VERSION + length] >= 'A') &&
                                      (signer[SIGNER_VERSION + length] <= 'Z')) ||
                                     ((signer[SIGNER_VERSION + length] >= '0') &&
                                      (signer[SIGNER_VERSION + length] <= '9'))); length++) {
  }

  if ((length > 0) && ((length == 32) || (signer[SIGNER_VERSION + length] == '\0'))) {
    memcpy (version, signer + SIGNER_VERSION, length);
    version[length] = '\0';
  }
}

void
read_state (struct state *state)
{
  static uint8_t  uefi[UEFI_SIZE];
  const char      *device = partitions[LOGFS].path;
  char            directory[PATH_MAX];
  char            summary[256];
  struct statvfs  info;
  size_t          index;

  memset (state, 0, sizeof (*state));
  read_partition (partitions[UEFI].path, 0, uefi, UEFI_SIZE);
  sha256_hex (uefi, FIRMWARE_UEFI_SIZE, state->uefi_sha256);
  for (index = 0; index < sizeof (firmwares) / sizeof (firmwares[0]); index++) {
    state->firmware |= strcmp (state->uefi_sha256, firmwares[index].uefi_sha256) == 0;
  }

  firmware_version (uefi, state->version);
  read_partition (partitions[TOOLSFV].path, 0, state->toolsfv, TOOLSFV_SIZE);
  state->kind = classify (state->toolsfv);
  unused_and_uncached (device);
  fsck_logfs (summary, sizeof (summary));
  mount_vfat (device, true, directory);
  if (!read_quest (directory, state->quest)) {
    fail ("logfs:\\%s is missing or not %#x bytes", QUEST_PARAM, QUEST_SIZE);
  }

  read_payload (directory, &state->payload);
  if (statvfs (directory, &info) != 0) {
    fail ("statvfs logfs: %s", strerror (errno));
  }

  state->free_clusters = info.f_bavail;
  state->cluster_size  = info.f_frsize;
  umount_vfat (device, directory);
  read_partition (partitions[PARAM].path, PARAM_COPY_OFFSET, state->param, QUEST_SIZE);
  state->loader = read_loader (state);
}

const char *
firmware_names (void)
{
  static char  names[64];
  size_t       index;

  names[0] = '\0';
  for (index = 0; index < sizeof (firmwares) / sizeof (firmwares[0]); index++) {
    snprintf (names + strlen (names), sizeof (names) - strlen (names), "%s%s", index > 0 ? " or " : "",
              firmwares[index].version);
  }

  return names;
}

const char *
firmware_text (const struct state *state)
{
  static char  text[128];
  size_t       index;

  if (state->firmware) {
    return "OK";
  }

  for (index = 0; index < sizeof (firmwares) / sizeof (firmwares[0]); index++) {
    if (strcmp (state->version, firmwares[index].version) == 0) {
      snprintf (text, sizeof (text), "BAD CHECKSUM (current %.16s, expected %.16s)", state->uefi_sha256,
                firmwares[index].uefi_sha256);
      return text;
    }
  }

  snprintf (text, sizeof (text), "UNTESTED (expected %s, current %s)", firmware_names (),
            state->version[0] != '\0' ? state->version : "unknown");
  return text;
}

[[gnu::format (printf, 2, 3)]] static void
show (const char *name, const char *format, ...)
{
  va_list  args;

  printf ("%-19s:  ", name);
  va_start (args, format);
  vprintf (format, args);
  va_end (args);
  putchar ('\n');
}

void
show_state (const struct state *state)
{
  const char  *quest = quest_state (state->quest);
  char        version[VERSION_SIZE];
  char        expected[65];
  char        hex[65];

  show ("firmware version", "%s", firmware_text (state));
  sha256_hex (toolsfv_image, TOOLSFV_SIZE, expected);
  sha256_hex (state->toolsfv, TOOLSFV_SIZE, hex);
  if (state->kind == TOOLSFV_EMBEDDED) {
    show ("toolsfv launcher", "OK");
  } else if (state->kind == TOOLSFV_NO_FV) {
    show ("toolsfv launcher", "NOT INSTALLED");
  } else {
    show ("toolsfv launcher", "BAD CHECKSUM (current %.16s, expected %.16s)", hex, expected);
  }

  sha256_hex (payload_image, payload_image_size, expected);
  payload_version (payload_image, payload_image_size, version);
  if (state->payload.embedded) {
    show ("XrBoot bootloader", "OK (%s)", version);
  } else if (!state->payload.present) {
    show ("XrBoot bootloader", "NOT INSTALLED");
  } else if ((state->payload.version[0] != '\0') && (strcmp (state->payload.version, version) != 0)) {
    show ("XrBoot bootloader", "OTHER VERSION (current %s, expected %s)", state->payload.version, version);
  } else {
    show ("XrBoot bootloader", "BAD CHECKSUM (current %.16s, expected %.16s)", state->payload.sha256, expected);
  }

  show ("XRBOOT partition", "%s", state->loader_text);
  if (quest == NULL) {
    show ("quest", "UNKNOWN (%s)", quest_text (state->quest));
  } else if (quest_state (state->param) == NULL) {
    show ("quest", "UNKNOWN (param copy: %s)", quest_text (state->param));
  } else if (strcmp (quest, "armed") == 0) {
    show ("quest", "OK");
  } else if (strcmp (quest, "consumed") == 0) {
    show ("quest", "NOT ARMED (the quest boots ran out)");
  } else {
    show ("quest", "NOT ARMED");
  }
}
