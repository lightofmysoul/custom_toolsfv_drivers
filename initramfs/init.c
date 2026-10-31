#if defined (__aarch64__)
#define SYS_MKNODAT        33
#define SYS_UMOUNT2        39
#define SYS_MOUNT          40
#define SYS_FSTATFS        44
#define SYS_OPENAT         56
#define SYS_CLOSE          57
#define SYS_GETDENTS64     61
#define SYS_READ           63
#define SYS_WRITE          64
#define SYS_SYNC           81
#define SYS_FSYNC          82
#define SYS_EXIT_GROUP     94
#define SYS_CLOCK_GETTIME  113
#define SYS_SYSLOG         116
#define SYS_SCHED_YIELD    124
#define SYS_REBOOT         142
#define SYS_GETPID         172
#define SYS_EXECVE         221
#define SYS_FINIT_MODULE   273
#elif defined (__x86_64__)
#define SYS_READ           0
#define SYS_WRITE          1
#define SYS_CLOSE          3
#define SYS_SCHED_YIELD    24
#define SYS_GETPID         39
#define SYS_EXECVE         59
#define SYS_FSYNC          74
#define SYS_FSTATFS        138
#define SYS_SYSLOG         103
#define SYS_SYNC           162
#define SYS_MOUNT          165
#define SYS_UMOUNT2        166
#define SYS_REBOOT         169
#define SYS_GETDENTS64     217
#define SYS_CLOCK_GETTIME  228
#define SYS_EXIT_GROUP     231
#define SYS_OPENAT         257
#define SYS_MKNODAT        259
#define SYS_FINIT_MODULE   313
#endif

#define AT_FDCWD           -100
#define O_RDONLY           0
#define O_WRONLY           1
#define O_CREAT            0100
#define O_TRUNC            01000
#define O_APPEND           02000
#define O_CLOEXEC          02000000
#define S_IFBLK            0060000
#define EEXIST             17
#define CLOCK_MONOTONIC    1
#define SYSLOG_READ_ALL    3
#define REBOOT_MAGIC1      0xfee1deadL
#define REBOOT_MAGIC2      672274793L
#define REBOOT_RESTART     0x01234567L
#define LINE_SIZE          160
#define LINE_TEXT          (LINE_SIZE - 24)
#define LOG_PARTITION      "logfs"
#define LOG_FILE           "/mnt/kernel.log"
#define LOG_RESERVE        (128 << 10)
#define MODULE_LIST        "/toolsfv/modules"
#define KERNEL_CMDLINE     "/proc/cmdline"
#define MODULE_DIR         "/lib/modules/"
#define BLOCK_CLASS        "/sys/class/block/"
#define BUSYBOX            "/bin/busybox"

#ifndef LOGFS_WAIT_SECONDS
#define LOGFS_WAIT_SECONDS  30
#endif

struct timespec {
  long    tv_sec;
  long    tv_nsec;
};

struct statfs {
  long    f_type;
  long    f_bsize;
  long    f_blocks;
  long    f_bfree;
  long    f_bavail;
  long    f_files;
  long    f_ffree;
  long    f_fsid;
  long    f_namelen;
  long    f_frsize;
  long    f_flags;
  long    f_spare[4];
};

struct dirent64 {
  unsigned long     d_ino;
  long              d_off;
  unsigned short    d_reclen;
  unsigned char     d_type;
  char              d_name[];
};

static char *const  init_argv[] = { "init", 0 };
static char *const  init_envp[] = { "PATH=/bin", 0 };
static char         module_list[16384];
static char         command_line[4096];
static char         module_options[2048];
static char         log_text[4 << 20];

static long
sys (long number, long a, long b, long c, long d, long e)
{
#if defined (__aarch64__)
  register long  x8 __asm__ ("x8") = number;
  register long  x0 __asm__ ("x0") = a;
  register long  x1 __asm__ ("x1") = b;
  register long  x2 __asm__ ("x2") = c;
  register long  x3 __asm__ ("x3") = d;
  register long  x4 __asm__ ("x4") = e;

  __asm__ volatile ("svc #0" : "+r" (x0) : "r" (x8), "r" (x1), "r" (x2), "r" (x3), "r" (x4) : "memory");
  return x0;
#else
  register long  r10 __asm__ ("r10") = d;
  register long  r8 __asm__ ("r8") = e;
  long           result;

  __asm__ volatile (
    "syscall"
    : "=a" (result)
    : "a" (number), "D" (a), "S" (b), "d" (c), "r" (r10), "r" (r8)
    : "rcx", "r11", "memory"
    );
  return result;
#endif
}

static long
open_file (const char *path, long flags, long mode)
{
  return sys (SYS_OPENAT, AT_FDCWD, (long)path, flags | O_CLOEXEC, mode, 0);
}

static void
close_file (long fd)
{
  sys (SYS_CLOSE, fd, 0, 0, 0, 0);
}

static long
seconds (void)
{
  struct timespec  now = { 0, 0 };

  sys (SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, (long)&now, 0, 0, 0);
  return now.tv_sec;
}

static unsigned long
append (char *line, unsigned long used, const char *text)
{
  while ((*text != 0) && (used < LINE_TEXT)) {
    line[used++] = *text++;
  }

  return used;
}

static unsigned long
append_number (char *line, unsigned long used, long value)
{
  char           digits[24];
  unsigned long  count     = 0;
  unsigned long  magnitude = value < 0 ? -(unsigned long)value : (unsigned long)value;

  if (value < 0) {
    line[used++] = '-';
  }

  do {
    digits[count++] = (char)('0' + magnitude % 10);
    magnitude      /= 10;
  } while (magnitude != 0);

  while (count != 0) {
    line[used++] = digits[--count];
  }

  return used;
}

static void
report (const char *label, const char *name, long value)
{
  char           line[LINE_SIZE];
  unsigned long  used;
  long           kmsg;

  used         = append (line, 0, "<2>toolsfv init: ");
  used         = append (line, used, label);
  used         = append (line, used, name);
  line[used++] = ' ';
  used         = append_number (line, used, value);
  line[used++] = '\n';
  /* /dev/kmsg rate-limits each open file to 10 lines in 5 s */
  kmsg = open_file ("/dev/kmsg", O_WRONLY | O_APPEND, 0);
  if (kmsg >= 0) {
    sys (SYS_WRITE, kmsg, (long)line, (long)used, 0, 0);
    close_file (kmsg);
  }
}

static long
read_file (const char *path, char *buffer, long size)
{
  long  fd;
  long  used = 0;
  long  count;

  fd = open_file (path, O_RDONLY, 0);
  if (fd < 0) {
    return fd;
  }

  do {
    count = sys (SYS_READ, fd, (long)(buffer + used), size - 1 - used, 0, 0);
    used += count > 0 ? count : 0;
  } while ((count > 0) && (used < size - 1));

  close_file (fd);
  buffer[used] = 0;
  return count < 0 ? count : used;
}

static long
write_all (long fd, const char *data, long size)
{
  long  done = 0;
  long  count;

  while (done < size) {
    count = sys (SYS_WRITE, fd, (long)(data + done), size - done, 0, 0);
    if (count <= 0) {
      return count < 0 ? count : -1;
    }

    done += count;
  }

  return size < 0 ? size : 0;
}

static int
same_module (const char *file, const char *name, unsigned long size)
{
  unsigned long  index;

  for (index = 0; index < size; index++) {
    char  a = file[index] == '-' ? '_' : file[index];
    char  b = name[index] == '-' ? '_' : name[index];

    if ((a == 0) || (a != b)) {
      return 0;
    }
  }

  return (file[size] == '.') && (file[size + 1] == 'k') && (file[size + 2] == 'o') && (file[size + 3] == 0);
}

static int
is_space (char c)
{
  return (c == ' ') || ((c >= '\t') && (c <= '\r')) || ((unsigned char)c == 0xa0);
}

static const char *
next_arg (const char *args, const char **token, const char **param, unsigned long *param_size, int *has_value)
{
  unsigned long  size;
  unsigned long  equals = 0;
  int            quoted;
  int            in_quote;

  while (is_space (*args)) {
    args++;
  }

  *token   = args;
  quoted   = *args == '"';
  args    += quoted;
  in_quote = quoted;
  for (size = 0; (args[size] != 0) && (in_quote || !is_space (args[size])); size++) {
    if ((equals == 0) && (args[size] == '=')) {
      equals = size;
    }

    if (args[size] == '"') {
      in_quote = !in_quote;
    }
  }

  *param      = args;
  *has_value  = equals != 0;
  *param_size = equals != 0 ? equals : size - (quoted && (size > 0) && (args[size - 1] == '"'));
  return args + size;
}

static int
is_separator (const char *param, unsigned long size, int has_value)
{
  return !has_value && (size == 2) && (param[0] == '-') && (param[1] == '-');
}

static const char *
module_dot (const char *param, unsigned long size)
{
  const char     *dot = 0;
  unsigned long  index;

  for (index = 0; index < size; index++) {
    if (param[index] == '"') {
      return 0;
    }

    if ((param[index] == '.') && (dot == 0)) {
      dot = param + index;
    }
  }

  return (dot != 0) && (dot > param) && (dot + 1 < param + size) ? dot : 0;
}

static long
options_for (const char *file)
{
  const char     *cursor = command_line;
  const char     *token;
  const char     *param;
  const char     *dot;
  const char     *end;
  unsigned long  size;
  unsigned long  used  = 0;
  long           count = 0;
  int            has_value;

  for ( ; ; cursor = end) {
    end = next_arg (cursor, &token, &param, &size, &has_value);
    if ((end == token) || is_separator (param, size, has_value)) {
      break;
    }

    dot = module_dot (param, size);
    if ((dot != 0) && same_module (file, param, dot - param) && !is_separator (dot + 1, param + size - dot - 1, has_value) &&
        (used + (param - token) + (end - dot) < sizeof (module_options)))
    {
      if (used != 0) {
        module_options[used++] = ' ';
      }

      if (param != token) {
        module_options[used++] = '"';
      }

      for (cursor = dot + 1; cursor < end; cursor++) {
        module_options[used++] = *cursor;
      }

      count++;
    }
  }

  module_options[used] = 0;
  return count;
}

static int
same_text (const char *a, const char *b)
{
  while ((*a != 0) && (*a == *b)) {
    a++;
    b++;
  }

  return *a == *b;
}

static int
same_param (const char *param, unsigned long size, const char *name)
{
  unsigned long  index;

  for (index = 0; index < size; index++) {
    char  a = param[index] == '-' ? '_' : param[index];
    char  b = name[index] == '-' ? '_' : name[index];

    if ((b == 0) || (a != b)) {
      return 0;
    }
  }

  return name[size] == 0;
}

static long
print_option (const char *name)
{
  const char     *cursor = command_line;
  const char     *token;
  const char     *param;
  const char     *end;
  const char     *value = 0;
  const char     *value_end = 0;
  unsigned long  size;
  int            has_value;
  int            quoted;

  for ( ; ; cursor = end) {
    end = next_arg (cursor, &token, &param, &size, &has_value);
    if ((end == token) || is_separator (param, size, has_value)) {
      break;
    }

    if (same_param (param, size, name)) {
      value     = has_value ? param + size + 1 : end;
      value_end = end;
      quoted    = param != token;
      if ((value < value_end) && (*value == '"')) {
        value++;
        quoted = 1;
      }

      if (quoted && (value_end > value) && (value_end[-1] == '"')) {
        value_end--;
      }
    }
  }

  if (value == 0) {
    return 1;
  }

  write_all (1, value, value_end - value);
  write_all (1, "\n", 1);
  return 0;
}

static long
read_command_line (void)
{
  long  size;

  size = read_file (KERNEL_CMDLINE, command_line, sizeof (command_line));
  if ((size > 0) && (command_line[size - 1] == '\n')) {
    command_line[size - 1] = 0;
  }

  return size;
}

static long
load_modules (const char *list)
{
  char           path[LINE_SIZE];
  char           *name;
  char           *next;
  unsigned long  used;
  long           size;
  long           fd;
  long           result;
  long           options;
  long           loaded = 0;
  long           failed = 0;

  size = read_file (list, module_list, sizeof (module_list));
  if ((size <= 0) || (size == sizeof (module_list) - 1)) {
    report ("module list", "", size);
    return 1;
  }

  for (name = module_list; *name != 0; name = next) {
    for (next = name; (*next != 0) && (*next != '\n'); next++) {
    }

    if (*next != 0) {
      *next++ = 0;
    }

    if (*name == 0) {
      continue;
    }

    used       = append (path, 0, MODULE_DIR);
    used       = append (path, used, name);
    path[used] = 0;
    options    = options_for (name);
    if (options != 0) {
      report ("module options ", name, options);
    }

    fd     = open_file (path, O_RDONLY, 0);
    result = fd < 0 ? fd : sys (SYS_FINIT_MODULE, fd, (long)module_options, 0, 0, 0);
    if (fd >= 0) {
      close_file (fd);
    }

    if ((result == 0) || (result == -EEXIST)) {
      loaded++;
    } else {
      failed++;
      report ("module ", name, result);
    }
  }

  report ("modules loaded", "", loaded);
  report ("modules failed", "", failed);
  return failed;
}

static const char *
field (const char *text, const char *key)
{
  unsigned long  size;

  for (size = 0; key[size] != 0; size++) {
  }

  while (*text != 0) {
    unsigned long  index;

    for (index = 0; (index < size) && (text[index] == key[index]); index++) {
    }

    if ((index == size) && (text[size] == '=')) {
      return text + size + 1;
    }

    while ((*text != 0) && (*text != '\n')) {
      text++;
    }

    if (*text != 0) {
      text++;
    }
  }

  return 0;
}

static int
field_is (const char *text, const char *key, const char *value)
{
  text = field (text, key);
  if (text == 0) {
    return 0;
  }

  while ((*value != 0) && (*text == *value)) {
    text++;
    value++;
  }

  return (*value == 0) && ((*text == '\n') || (*text == 0));
}

static long
field_number (const char *text, const char *key)
{
  long  value = 0;

  text = field (text, key);
  if ((text == 0) || (*text < '0') || (*text > '9')) {
    return -1;
  }

  while ((*text >= '0') && (*text <= '9')) {
    value = value * 10 + (*text++ - '0');
  }

  return value;
}

static long
find_partition (const char *name, unsigned long *device)
{
  char             entries[4096];
  char             path[LINE_SIZE];
  char             uevent[1024];
  struct dirent64  *entry;
  unsigned long    used;
  long             directory;
  long             count;
  long             offset;
  long             major;
  long             minor;
  long             matches = 0;

  directory = open_file (BLOCK_CLASS, O_RDONLY, 0);
  if (directory < 0) {
    return directory;
  }

  while ((count = sys (SYS_GETDENTS64, directory, (long)entries, sizeof (entries), 0, 0)) > 0) {
    for (offset = 0; offset < count; offset += entry->d_reclen) {
      entry = (struct dirent64 *)(entries + offset);
      if (entry->d_name[0] == '.') {
        continue;
      }

      used       = append (path, 0, BLOCK_CLASS);
      used       = append (path, used, entry->d_name);
      used       = append (path, used, "/uevent");
      path[used] = 0;
      if ((read_file (path, uevent, sizeof (uevent)) <= 0) || !field_is (uevent, "PARTNAME", name)) {
        continue;
      }

      major = field_number (uevent, "MAJOR");
      minor = field_number (uevent, "MINOR");
      if ((major >= 0) && (minor >= 0)) {
        *device = (minor & 0xff) | (major << 8) | ((minor & ~0xffL) << 12);
        matches++;
      }
    }
  }

  close_file (directory);
  return count < 0 ? count : matches;
}

static long
wait_for_partition (const char *name, unsigned long *device)
{
  long  deadline;
  long  matches;

  deadline = seconds () + LOGFS_WAIT_SECONDS;
  do {
    matches = find_partition (name, device);
    if (matches != 0) {
      return matches;
    }

    sys (SYS_SCHED_YIELD, 0, 0, 0, 0, 0);
  } while (seconds () < deadline);

  return 0;
}

static long
log_tail (long fd, long size)
{
  struct statfs  fs;
  long           room;
  long           start;

  if (sys (SYS_FSTATFS, fd, (long)&fs, 0, 0, 0) != 0) {
    return size;
  }

  room = fs.f_bavail * fs.f_bsize - LOG_RESERVE;
  if (room >= size) {
    return 0;
  }

  for (start = size - (room > 0 ? room : 0); (start < size) && (log_text[start - 1] != '\n'); start++) {
  }

  return start;
}

static void
save_log (unsigned long device)
{
  long  result;
  long  size;
  long  start = 0;
  long  fd;

  result = sys (SYS_MKNODAT, AT_FDCWD, (long)"/dev/" LOG_PARTITION, S_IFBLK | 0600, (long)device, 0);
  if (result == 0) {
    result = sys (SYS_MOUNT, (long)"/dev/" LOG_PARTITION, (long)"/mnt", (long)"vfat", 0, 0);
  }

  report (LOG_PARTITION " mount", "", result);
  if (result != 0) {
    return;
  }

  size   = sys (SYS_SYSLOG, SYSLOG_READ_ALL, (long)log_text, sizeof (log_text), 0, 0);
  fd     = open_file (LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  result = fd < 0 ? fd : size;
  if ((fd >= 0) && (size > 0)) {
    start  = log_tail (fd, size);
    result = write_all (fd, log_text + start, size - start);
  }

  if (fd >= 0) {
    sys (SYS_FSYNC, fd, 0, 0, 0, 0);
    close_file (fd);
  }

  sys (SYS_UMOUNT2, (long)"/mnt", 0, 0, 0, 0);
  report ("kernel log bytes", "", size);
  report ("kernel log bytes dropped for space", "", start);
  report (LOG_FILE " write", "", result);
}

__attribute__ ((noreturn)) void
start (long *stack)
{
  char           **argv = (char **)(stack + 1);
  unsigned long  device = 0;
  long           matches;
  long           busybox;

  if ((stack[0] > 1) && (sys (SYS_GETPID, 0, 0, 0, 0, 0) != 1)) {
    read_command_line ();
    if ((stack[0] == 3) && same_text (argv[1], "--option")) {
      sys (SYS_EXIT_GROUP, print_option (argv[2]), 0, 0, 0, 0);
    }

    sys (SYS_EXIT_GROUP, load_modules (argv[1]) != 0, 0, 0, 0, 0);
  }

  report ("started at second", "", seconds ());
  report ("sysfs mount", "", sys (SYS_MOUNT, (long)"sysfs", (long)"/sys", (long)"sysfs", 0, 0));
  report ("proc mount", "", sys (SYS_MOUNT, (long)"proc", (long)"/proc", (long)"proc", 0, 0));
  report ("kernel command line bytes", "", read_command_line ());
  sys (SYS_UMOUNT2, (long)"/proc", 0, 0, 0, 0);
  load_modules (MODULE_LIST);
  busybox = open_file (BUSYBOX, O_RDONLY, 0);
  if (busybox >= 0) {
    close_file (busybox);
  } else {
    matches = wait_for_partition (LOG_PARTITION, &device);
    report (LOG_PARTITION " partitions", "", matches);
    if (matches == 1) {
      save_log (device);
    }
  }

  sys (SYS_SYNC, 0, 0, 0, 0, 0);
  report ("busybox init", "", sys (SYS_EXECVE, (long)BUSYBOX, (long)init_argv, (long)init_envp, 0, 0));
  report ("rebooting at second", "", seconds ());
  sys (SYS_REBOOT, REBOOT_MAGIC1, REBOOT_MAGIC2, REBOOT_RESTART, 0, 0);
  for ( ; ; ) {
    sys (SYS_SCHED_YIELD, 0, 0, 0, 0, 0);
  }
}

__attribute__ ((naked)) void
_start (void)
{
#if defined (__aarch64__)
  __asm__ ("mov x0, sp\n b start\n");
#else
  __asm__ ("mov %rsp, %rdi\n and $-16, %rsp\n call start\n");
#endif
}
