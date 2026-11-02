#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "xrboot.h"

const char  *written;

[[noreturn, gnu::format (printf, 1, 2)]] void
fail (const char *format, ...)
{
  va_list  args;

  fflush (stdout);
  va_start (args, format);
  fputs ("ABORT: ", stderr);
  vfprintf (stderr, format, args);
  fputc ('\n', stderr);
  va_end (args);
  if (written != NULL) {
    fputs (written, stderr);
  }

  exit (1);
}

[[gnu::format (printf, 3, 4)]] void
format_path (char *path, size_t size, const char *format, ...)
{
  va_list  args;
  int      length;

  va_start (args, format);
  length = vsnprintf (path, size, format, args);
  va_end (args);
  if ((length < 0) || ((size_t)length >= size)) {
    fail ("path too long: %s...", path);
  }
}

int
pread_full (int fd, void *buffer, size_t size, uint64_t offset)
{
  size_t   done = 0;
  ssize_t  got;

  while (done < size) {
    got = pread (fd, (uint8_t *)buffer + done, size - done, (off_t)(offset + done));
    if ((got < 0) && (errno == EINTR)) {
      continue;
    }

    if (got <= 0) {
      errno = got == 0 ? EIO : errno;
      return -1;
    }

    done += (size_t)got;
  }

  return 0;
}

int
pwrite_full (int fd, const void *buffer, size_t size, uint64_t offset)
{
  size_t   done = 0;
  ssize_t  put;

  while (done < size) {
    put = pwrite (fd, (const uint8_t *)buffer + done, size - done, (off_t)(offset + done));
    if ((put < 0) && (errno == EINTR)) {
      continue;
    }

    if (put <= 0) {
      errno = put == 0 ? EIO : errno;
      return -1;
    }

    done += (size_t)put;
  }

  return 0;
}

int
read_file (const char *path, void *buffer, size_t capacity, size_t *size)
{
  uint8_t  extra;
  ssize_t  got;
  int      saved;
  int      fd = open (path, O_RDONLY | O_CLOEXEC);

  if (fd < 0) {
    return -1;
  }

  *size = 0;
  for ( ; ; ) {
    got = *size < capacity ? read (fd, (uint8_t *)buffer + *size, capacity - *size) : read (fd, &extra, 1);
    if ((got < 0) && (errno == EINTR)) {
      continue;
    }

    if ((got <= 0) || (*size == capacity)) {
      break;
    }

    *size += (size_t)got;
  }

  saved = got < 0 ? errno : EFBIG;
  close (fd);
  if (got != 0) {
    errno = saved;
    return -1;
  }

  return 0;
}

void
hash_file (const char *path, uint64_t offset, uint64_t size, char hex[65])
{
  uint8_t        chunk[CHUNK];
  struct sha256  ctx;
  uint64_t       done;
  size_t         length;
  int            fd = open (path, O_RDONLY | O_CLOEXEC);

  sha256_init (&ctx);
  for (done = 0; (fd >= 0) && (done < size); done += length) {
    length = size - done < CHUNK ? (size_t)(size - done) : CHUNK;
    if (pread_full (fd, chunk, length, offset + done) != 0) {
      break;
    }

    sha256_update (&ctx, chunk, length);
  }

  if ((fd < 0) || (done < size)) {
    fail ("read %s at %#llx: %s", path, (long long unsigned)(offset + done), strerror (errno));
  }

  close (fd);
  sha256_final_hex (&ctx, hex);
}

int
fsync_directory (const char *path)
{
  int  fd = open (path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  int  status;

  if (fd < 0) {
    return -1;
  }

  status = fsync (fd);
  close (fd);
  return status;
}

bool
same (const uint8_t *left, size_t left_size, const uint8_t *right, size_t right_size)
{
  return (left_size == right_size) && ((left_size == 0) || (memcmp (left, right, left_size) == 0));
}
