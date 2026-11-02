#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "xrboot.h"

#define MAX_OUTPUT  (64u << 10)

int mkfs_fat_main (int argc, char **argv);
int fsck_fat_main (int argc, char **argv);

static const char *const  logfs_notes[] = {
  "There is no label in boot sector, but there is volume label 'LOGFS' stored in root directory",
  "Auto-copying volume label from root directory to boot sector.",
  "Dirty bit is set. Fs was not properly unmounted and some data may be corrupt.",
  "Automatically removing dirty bit.",
  "Leaving filesystem unchanged.",
  NULL
};

static char  output[MAX_OUTPUT];
static char  lines[MAX_OUTPUT];

static int
run_tool (int (*tool) (int, char **), char **argv)
{
  size_t   used = 0;
  ssize_t  got;
  pid_t    child;
  int      pipes[2];
  int      status;
  int      argc;

  for (argc = 0; argv[argc] != NULL; argc++) {
  }

  fflush (stdout);
  fflush (stderr);
  if (pipe2 (pipes, O_CLOEXEC) != 0) {
    fail ("pipe: %s", strerror (errno));
  }

  child = fork ();
  if (child < 0) {
    fail ("fork: %s", strerror (errno));
  }

  if (child == 0) {
    status = open ("/dev/null", O_RDONLY);
    if ((status < 0) || (dup2 (status, STDIN_FILENO) < 0) || (dup2 (pipes[1], STDOUT_FILENO) < 0) ||
        (dup2 (pipes[1], STDERR_FILENO) < 0))
    {
      _exit (127);
    }

    close (status);
    close (pipes[0]);
    close (pipes[1]);
    optind = 0;
    exit (tool (argc, argv));
  }

  close (pipes[1]);
  while ((got = read (pipes[0], output + used, sizeof (output) - 1 - used)) != 0) {
    if ((got < 0) && (errno == EINTR)) {
      continue;
    }

    if (got < 0) {
      fail ("read %s's output: %s", argv[0], strerror (errno));
    }

    used += (size_t)got;
    if (used == sizeof (output) - 1) {
      char  rest[4096];

      while (read (pipes[0], rest, sizeof (rest)) > 0) {
      }

      break;
    }
  }

  output[used] = '\0';
  close (pipes[0]);
  while (waitpid (child, &status, 0) < 0) {
    if (errno != EINTR) {
      fail ("waitpid: %s", strerror (errno));
    }
  }

  return WIFEXITED (status) ? WEXITSTATUS (status) : -1;
}

static bool
known_note (const char *line, const char *const *notes)
{
  for ( ; (notes != NULL) && (*notes != NULL); notes++) {
    if (strcmp (line, *notes) == 0) {
      return true;
    }
  }

  return false;
}

static void
fsck (const char *device, const char *const *notes, char *summary, size_t size)
{
  char    *line;
  char    *next;
  char    *found = NULL;
  size_t  device_length = strlen (device);
  size_t  length;
  bool    noted = false;
  bool    unknown = false;
  int     status;

  status = run_tool (fsck_fat_main, (char *[]){ "fsck.fat", "-n", (char *)device, NULL });
  memcpy (lines, output, strlen (output) + 1);
  for (line = strtok_r (lines, "\n", &next); line != NULL; line = strtok_r (NULL, "\n", &next)) {
    line  += strspn (line, " \t");
    length = strcspn (line, "\r");
    while ((length > 0) && (line[length - 1] == ' ')) {
      length--;
    }

    line[length] = '\0';
    if ((length == 0) || (strncmp (line, "fsck.fat ", 9) == 0)) {
      continue;
    }

    if ((found == NULL) && (strncmp (line, device, device_length) == 0) &&
        (strncmp (line + device_length, ": ", 2) == 0) && (strstr (line, " clusters") != NULL))
    {
      found = line + device_length + 2;
    } else if (known_note (line, notes)) {
      noted = true;
    } else {
      unknown = true;
    }
  }

  if (unknown || (found == NULL) || ((status != 0) && ((status != 1) || !noted))) {
    fail ("fsck.fat -n %s (exit %d):\n%s", device, status, output);
  }

  snprintf (summary, size, "%s", found);
}

void
fsck_logfs (char *summary, size_t size)
{
  fsck (partitions[LOGFS].path, logfs_notes, summary, size);
}

void
fsck_clean (const char *device, char *summary, size_t size)
{
  fsck (device, NULL, summary, size);
}

void
mkfs_xrboot (const char *device)
{
  int  status;

  status = run_tool (mkfs_fat_main, (char *[]){ "mkfs.fat", "-F", "16", "-S", "4096", "-s", "1", "-n", LOADER_LABEL,
                                                 (char *)device, NULL });
  if (status != 0) {
    fail ("mkfs.fat %s (exit %d):\n%s", device, status, output);
  }
}
