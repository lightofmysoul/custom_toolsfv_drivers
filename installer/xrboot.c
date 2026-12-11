#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <unistd.h>

#include "xrboot.h"

#define SELF          "/proc/self/exe"
#define TRAILER       "sha256 "
#define TRAILER_SIZE  (sizeof (TRAILER) - 1 + 64 + 1)

const uint8_t  toolsfv_image[] = {
#embed <toolsfv_launcher.img>
};

const uint8_t  payload_image[] = {
#embed <XrBootPayload.efi>
};

const size_t  payload_image_size = sizeof (payload_image);

static_assert (sizeof (toolsfv_image) == TOOLSFV_SIZE, "the toolsfv image fills the partition");

static enum action  action;
static const char   *device_overrides[PARTITIONS];
static const char   *loader_devices[MAX_LOADER_DEVICES];
static size_t       loader_device_count;
static bool         yes;
static bool         dry_run;

static void
check_self (void)
{
  struct stat  info;
  char         trailer[TRAILER_SIZE];
  char         hex[65];
  int          fd = open (SELF, O_RDONLY | O_CLOEXEC);

  if ((fd < 0) || (fstat (fd, &info) != 0) ||
      ((info.st_size >= (off_t)TRAILER_SIZE) &&
       (pread_full (fd, trailer, TRAILER_SIZE, (uint64_t)info.st_size - TRAILER_SIZE) != 0)))
  {
    fail ("%s: %s", SELF, strerror (errno));
  }

  close (fd);
  if ((info.st_size < (off_t)TRAILER_SIZE) || (memcmp (trailer, TRAILER, sizeof (TRAILER) - 1) != 0) ||
      (trailer[TRAILER_SIZE - 1] != '\n'))
  {
    fail ("xrboot has no checksum at its end, it is not the build's build/xrboot");
  }

  hash_file (SELF, 0, (uint64_t)info.st_size - TRAILER_SIZE, hex);
  if (memcmp (hex, trailer + sizeof (TRAILER) - 1, 64) != 0) {
    fail ("xrboot is damaged: sha256 %s, built as %.64s", hex, trailer + sizeof (TRAILER) - 1);
  }
}

static void
confirm (void)
{
  char  answer[16];

  if (yes) {
    return;
  }

  if (!isatty (STDIN_FILENO)) {
    fail ("no terminal to ask on, nothing written: pass --yes");
  }

  printf ("write these changes? [y/N] ");
  fflush (stdout);
  if ((fgets (answer, sizeof (answer), stdin) == NULL) ||
      ((strcasecmp (answer, "y\n") != 0) && (strcasecmp (answer, "yes\n") != 0)))
  {
    printf ("nothing written\n");
    exit (1);
  }
}

static void
lock_xrboot (void)
{
  struct sockaddr_un  address = { .sun_family = AF_UNIX };
  struct stat         info;
  int                 length;
  int                 fd = socket (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

  if ((fd < 0) || (stat (partitions[TOOLSFV].path, &info) != 0)) {
    fail ("lock: %s", strerror (errno));
  }

  length = snprintf (address.sun_path + 1, sizeof (address.sun_path) - 1, "xrboot %u:%u", major (info.st_rdev),
                     minor (info.st_rdev));
  if (bind (fd, (struct sockaddr *)&address, (socklen_t)(offsetof (struct sockaddr_un, sun_path) + 1 + length)) != 0) {
    fail ("%s", errno == EADDRINUSE ? "another xrboot is running" : strerror (errno));
  }
}

static void
block_signals (void)
{
  sigset_t  signals;

  sigemptyset (&signals);
  sigaddset (&signals, SIGHUP);
  sigaddset (&signals, SIGINT);
  sigaddset (&signals, SIGQUIT);
  sigaddset (&signals, SIGTERM);
  sigaddset (&signals, SIGPIPE);
  if (sigprocmask (SIG_BLOCK, &signals, NULL) != 0) {
    fail ("sigprocmask: %s", strerror (errno));
  }
}

static void
usage (int status)
{
  char  launcher[65];
  char  payload[65];
  char  version[VERSION_SIZE];

  sha256_hex (toolsfv_image, sizeof (toolsfv_image), launcher);
  sha256_hex (payload_image, sizeof (payload_image), payload);
  payload_version (payload_image, sizeof (payload_image), version);
  fprintf (status ? stderr : stdout,
           "usage: xrboot ACTION [-y] [--dry-run]\n"
           "\n"
           "Installs XrBoot on the Samsung Galaxy XR. Run it as root on the headset,\n"
           "from Linux or Android.\n"
           "\n"
           "actions:\n"
           "  --status        show what is installed\n"
           "  --check         same as --install --dry-run\n"
           "  --install       --make-xrboot, --toolsfv, --payload, then --arm\n"
           "  --make-xrboot   format the pad as XRBOOT, add loader/loader.conf; only\n"
           "                  this action erases a pad that holds data\n"
           "  --toolsfv       write the toolsfv launcher\n"
           "  --payload       write the XrBoot bootloader, not while armed\n"
           "  --arm           arm the quest: every boot starts XrBoot\n"
           "  --disarm        disarm the quest: boots are normal again\n"
           "  --uninstall     disarm, remove the launcher and XrBoot, keep XRBOOT\n"
           "\n"
           "options:\n"
           "  -y, --yes       write without asking\n"
           "  --dry-run       show the changes, write nothing\n"
           "  -h, --help      show this help\n"
           "  --version       show the version of this xrboot\n"
           "\n"
           "xrboot             %s\n"
           "tested firmware    %s\n"
           "toolsfv launcher   sha256 %s\n"
           "XrBoot bootloader  %s, sha256 %s\n", INSTALLER_VERSION, firmware_names (), launcher, version, payload);
  exit (status);
}

static void
parse_options (int argc, char **argv)
{
  enum {
    OPTION_DRY_RUN = 256, OPTION_LOGFS, OPTION_PARAM, OPTION_TOOLSFV_DEV, OPTION_UEFI, OPTION_LOADER, OPTION_VERSION
  };
  static const struct option  options[] = {
    { "status",      no_argument,       NULL, ACTION_STATUS      },
    { "check",       no_argument,       NULL, ACTION_CHECK       },
    { "install",     no_argument,       NULL, ACTION_INSTALL     },
    { "make-xrboot", no_argument,       NULL, ACTION_MAKE_XRBOOT },
    { "toolsfv",     no_argument,       NULL, ACTION_TOOLSFV     },
    { "payload",     no_argument,       NULL, ACTION_PAYLOAD     },
    { "arm",         no_argument,       NULL, ACTION_ARM         },
    { "disarm",      no_argument,       NULL, ACTION_DISARM      },
    { "uninstall",   no_argument,       NULL, ACTION_UNINSTALL   },
    { "yes",         no_argument,       NULL, 'y'                },
    { "dry-run",     no_argument,       NULL, OPTION_DRY_RUN     },
    { "logfs-dev",   required_argument, NULL, OPTION_LOGFS       },
    { "param-dev",   required_argument, NULL, OPTION_PARAM       },
    { "toolsfv-dev", required_argument, NULL, OPTION_TOOLSFV_DEV },
    { "uefi-dev",    required_argument, NULL, OPTION_UEFI        },
    { "xrboot-dev",  required_argument, NULL, OPTION_LOADER      },
    { "help",        no_argument,       NULL, 'h'                },
    { "version",     no_argument,       NULL, OPTION_VERSION     },
    { NULL,          0,                 NULL, 0                  }
  };
  int  option;

  while ((option = getopt_long (argc, argv, "yh", options, NULL)) != -1) {
    switch (option) {
      case 'y':
        yes = true;
        break;
      case 'h':
        usage (0);
        break;
      case OPTION_VERSION:
        printf ("xrboot %s\n", INSTALLER_VERSION);
        exit (0);
      case OPTION_DRY_RUN:
        dry_run = true;
        break;
      case OPTION_LOGFS:
      case OPTION_PARAM:
      case OPTION_TOOLSFV_DEV:
      case OPTION_UEFI:
        device_overrides[option - OPTION_LOGFS] = optarg;
        break;
      case OPTION_LOADER:
        if (loader_device_count == MAX_LOADER_DEVICES) {
          usage (2);
        }

        loader_devices[loader_device_count++] = optarg;
        break;
      case ACTION_STATUS:
      case ACTION_CHECK:
      case ACTION_INSTALL:
      case ACTION_MAKE_XRBOOT:
      case ACTION_TOOLSFV:
      case ACTION_PAYLOAD:
      case ACTION_ARM:
      case ACTION_DISARM:
      case ACTION_UNINSTALL:
        if (action != ACTION_NONE) {
          fprintf (stderr, "xrboot: one action at a time\n");
          usage (2);
        }

        action = (enum action)option;
        break;
      default:
        usage (2);
    }
  }

  if ((optind != argc) || (action == ACTION_NONE)) {
    usage (2);
  }

  dry_run |= action == ACTION_CHECK;
}

int
main (int argc, char **argv)
{
  static struct state  state;
  struct plan          plan;

  check_self ();
  parse_options (argc, argv);
  if (geteuid () != 0) {
    fail ("run as root");
  }

  private_mount_namespace ();
  find_partitions (device_overrides, loader_devices, loader_device_count);
  lock_xrboot ();
  read_state (&state);
  show_state (&state);
  if (action == ACTION_STATUS) {
    return 0;
  }

  if (!plan_changes (action, &state, &plan)) {
    printf ("nothing to do\n");
    return 0;
  }

  if (dry_run) {
    printf (action == ACTION_CHECK ? "check passed: --install would make these changes\n" : "dry run: nothing written\n");
    return 0;
  }

  confirm ();
  block_signals ();
  execute (action, &state, &plan);
  printf ("now:\n");
  read_state (&state);
  show_state (&state);
  return 0;
}
