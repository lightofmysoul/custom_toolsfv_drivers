#ifndef XRBOOT_H_
#define XRBOOT_H_

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define LOGFS_SIZE          (64u << 20)
#define PARAM_SIZE          (10u << 20)
#define TOOLSFV_SIZE        (2u << 20)
#define TOOLSFV_TYPE        "97745aba-135a-44c3-9adc-05616173c24c"
#define UEFI_SIZE           (5u << 20)
#define FIRST_BLOCK         4096

#define FIRMWARE            "I610UEU2AZCI"
#define FIRMWARE_UEFI_SIZE  2933048
#define FIRMWARE_UEFI       "3cdc4508e1e6f1a8f8828eed32e5e92203a0e2768074f4fa992603cd4ed48650"
#define SIGNER              "SignerVer02"
#define SIGNER_VERSION      32

#define QUEST_PARAM         "quest_param"
#define QUEST_SIZE          0x1E8
#define PARAM_COPY_OFFSET   0x800000
#define LAUNCHER_BOOTS      3

#define PAYLOAD             "payload.efi"
#define VERSION_SIZE        12
#define FREE_RESERVE        (64u << 10)

#define LOADER_LABEL        "XRBOOT"
#define LOADER_CONF         "loader/loader.conf"
#define FORMAT_AREA         (1u << 20)
#define FORMAT_MARKER       "xrboot: this XRBOOT format did not finish, xrboot --install finishes it\n"
#define MAX_CANDIDATES      256
#define MAX_LOADER_DEVICES  8
#define MAX_ROOT            (2u << 20)
#define CHUNK               (64u << 10)

enum action {
  ACTION_NONE,
  ACTION_STATUS,
  ACTION_CHECK,
  ACTION_INSTALL,
  ACTION_MAKE_XRBOOT,
  ACTION_TOOLSFV,
  ACTION_PAYLOAD,
  ACTION_ARM,
  ACTION_DISARM,
  ACTION_UNINSTALL
};

enum {
  LOGFS,
  PARAM,
  TOOLSFV,
  UEFI,
  LOADER,
  PARTITIONS
};

enum quest_field {
  QUEST_VERSION,
  QUEST_STEP,
  QUEST_HLOS,
  QUEST_QUEFI,
  QUEST_SUEFI,
  QUEST_DDRSCAN,
  QUEST_IMPORT,
  QUEST_FIELDS
};

enum toolsfv_kind {
  TOOLSFV_EMBEDDED,
  TOOLSFV_NO_FV,
  TOOLSFV_OTHER_FV
};

enum loader_kind {
  LOADER_READY,
  LOADER_NO_CONF,
  LOADER_BLANK,
  LOADER_UNFINISHED,
  LOADER_NOT_EMPTY,
  LOADER_OTHER,
  LOADER_SEVERAL,
  LOADER_UNKNOWN
};

struct partition {
  const char  *label;
  uint64_t    size;
  const char  *type;
  char        sysname[NAME_MAX + 1];
  char        path[PATH_MAX];
};

struct volume {
  char  label[12];
  char  problem[96];
  char  error[96];
};

struct candidate {
  char      path[64];
  uint64_t  size;
};

struct payload {
  bool      present;
  bool      embedded;
  uint64_t  size;
  uint32_t  crc32;
  char      sha256[65];
  char      version[VERSION_SIZE];
};

struct state {
  uint8_t            toolsfv[TOOLSFV_SIZE];
  enum toolsfv_kind  kind;
  bool               firmware;
  char               uefi_sha256[65];
  char               version[33];
  uint8_t            quest[QUEST_SIZE];
  uint8_t            param[QUEST_SIZE];
  struct payload     payload;
  uint64_t           free_clusters;
  uint64_t           cluster_size;
  enum loader_kind   loader;
  char               loader_text[512];
};

struct plan {
  bool           format;
  bool           loader_conf;
  bool           flash;
  bool           erase;
  bool           payload_changes;
  const uint8_t  *payload;
  size_t         payload_size;
  uint8_t        quest[QUEST_SIZE];
};

struct fat_layout {
  bool      fat32;
  uint32_t  sector;
  uint32_t  per_cluster;
  uint32_t  reserved;
  uint32_t  copies;
  uint32_t  root_entries;
  uint32_t  fat_size;
  uint32_t  root_cluster;
  uint64_t  sectors;
  uint64_t  first_cluster;
  uint64_t  clusters;
};

struct sha256 {
  uint32_t  state[8];
  uint64_t  length;
  uint8_t   block[64];
  size_t    used;
};

extern const uint8_t     toolsfv_image[];
extern const uint8_t     payload_image[];
extern const size_t      payload_image_size;
extern struct partition  partitions[PARTITIONS];
extern struct candidate  loader_candidates[MAX_CANDIDATES];
extern size_t            loader_candidate_count;
extern char              loader_missing[160];
extern const char        *written;

[[noreturn, gnu::format (printf, 1, 2)]] void fail (const char *format, ...);
[[gnu::format (printf, 3, 4)]] void format_path (char *path, size_t size, const char *format, ...);
int pread_full (int fd, void *buffer, size_t size, uint64_t offset);
int pwrite_full (int fd, const void *buffer, size_t size, uint64_t offset);
int read_file (const char *path, void *buffer, size_t capacity, size_t *size);
void hash_file (const char *path, uint64_t offset, uint64_t size, char hex[65]);
int fsync_directory (const char *path);
bool same (const uint8_t *left, size_t left_size, const uint8_t *right, size_t right_size);

void sha256_init (struct sha256 *ctx);
void sha256_update (struct sha256 *ctx, const void *data, size_t size);
void sha256_final (struct sha256 *ctx, uint8_t digest[32]);
void sha256_final_hex (struct sha256 *ctx, char hex[65]);
void sha256_hex (const void *data, size_t size, char hex[65]);
uint32_t crc32 (uint32_t crc, const void *data, size_t size);

void find_partitions (const char *const overrides[PARTITIONS], const char *const *loaders, size_t loader_count);
void read_partition (const char *path, uint64_t offset, void *buffer, size_t size);
void unused_and_uncached (const char *path);
void require_writable (const char *path);
void read_volume (const char *device, struct volume *volume);
int all_zeros (const char *path, uint64_t offset, uint64_t size);
void format_marker (uint8_t block[FIRST_BLOCK]);

void private_mount_namespace (void);
const char *temp_directory (void);
bool try_mount_vfat (const char *device, bool read_only, char directory[PATH_MAX], char *error, size_t size);
void mount_vfat (const char *device, bool read_only, char directory[PATH_MAX]);
void umount_vfat (const char *device, const char *directory);
bool mount_point (const char *device, char *path, size_t size);

void fsck_logfs (char *summary, size_t size);
void fsck_clean (const char *device, char *summary, size_t size);
void mkfs_xrboot (const char *device);

typedef int (*fat_reader) (void *context, void *buffer, size_t size, uint64_t offset);

bool fat_parse (const uint8_t *boot, size_t size, struct fat_layout *layout);
int fat_root (const struct fat_layout *layout, uint64_t end, fat_reader read, void *context, uint8_t root[MAX_ROOT],
              size_t *size);
const char *fat_mountable (const uint8_t *boot, size_t size);
bool fat_label_in (const uint8_t *directory, size_t size, char label[12]);

void quest_read (const uint8_t *block, uint32_t fields[QUEST_FIELDS]);
void quest_disarmed (uint32_t fields[QUEST_FIELDS]);
void quest_armed (uint32_t fields[QUEST_FIELDS], uint32_t boots);
void quest_patch (const uint8_t *old, uint8_t *patched, const uint32_t fields[QUEST_FIELDS]);
const char *quest_state (const uint8_t *block);
const char *quest_text (const uint8_t *block);
bool has_fv (const uint8_t *toolsfv, size_t size);
void payload_version (const uint8_t *data, size_t size, char version[VERSION_SIZE]);

const char *firmware_text (const struct state *state);
const char *toolsfv_text (enum toolsfv_kind kind);
const char *payload_text (const struct payload *payload);
void payload_of (const uint8_t *data, size_t size, struct payload *payload);
void read_payload (const char *directory, struct payload *payload);
bool read_quest (const char *directory, uint8_t quest[QUEST_SIZE]);
enum toolsfv_kind classify (const uint8_t *toolsfv);
bool armed (const uint8_t *quest);
int loader_blank (const char *path, uint64_t size, bool *unfinished);
enum loader_kind read_pad (char *text, size_t room);
void read_state (struct state *state);
void show_state (const struct state *state);

bool plan_changes (enum action action, const struct state *state, struct plan *plan);
void execute (enum action action, const struct state *state, const struct plan *plan);

#endif
