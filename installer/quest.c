#include <stdio.h>
#include <string.h>

#include "xrboot.h"

#define PE_POINTER        0x3C
#define PE_IMAGE_VERSION  (24 + 44)

static const uint32_t     field_offsets[QUEST_FIELDS] = { 0x00, 0x28, 0x30, 0x34, 0x38, 0x3C, 0xE8 };
static const char *const  field_names[QUEST_FIELDS] = {
  "Version", "CurrStep", "HlosRemainedCount", "QuefiRemainedCount", "SuefiRemainedCount",
  "DdrscanRemainedCount", "ParamImportRequest"
};

static uint32_t
le32 (const uint8_t *bytes)
{
  return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

void
quest_read (const uint8_t *block, uint32_t fields[QUEST_FIELDS])
{
  int  index;

  for (index = 0; index < QUEST_FIELDS; index++) {
    fields[index] = le32 (block + field_offsets[index]);
  }
}

void
quest_disarmed (uint32_t fields[QUEST_FIELDS])
{
  memset (fields, 0, QUEST_FIELDS * sizeof (fields[0]));
  fields[QUEST_VERSION] = 1;
}

void
quest_armed (uint32_t fields[QUEST_FIELDS], uint32_t boots)
{
  quest_disarmed (fields);
  fields[QUEST_STEP]  = 3;
  fields[QUEST_QUEFI] = boots;
}

void
quest_patch (const uint8_t *old, uint8_t *patched, const uint32_t fields[QUEST_FIELDS])
{
  int  index;
  int  byte;

  memmove (patched, old, QUEST_SIZE);
  for (index = 0; index < QUEST_FIELDS; index++) {
    for (byte = 0; byte < 4; byte++) {
      patched[field_offsets[index] + byte] = (uint8_t)(fields[index] >> (8 * byte));
    }
  }
}

const char *
quest_state (const uint8_t *block)
{
  uint32_t  current[QUEST_FIELDS];
  uint32_t  target[QUEST_FIELDS];

  quest_read (block, current);
  quest_armed (target, current[QUEST_QUEFI]);
  if ((current[QUEST_QUEFI] >= 1) && (current[QUEST_QUEFI] <= LAUNCHER_BOOTS) &&
      (memcmp (current, target, sizeof (target)) == 0))
  {
    return "armed";
  }

  quest_disarmed (target);
  if (memcmp (current, target, sizeof (target)) == 0) {
    return "disarmed";
  }

  target[QUEST_STEP] = 3;
  return memcmp (current, target, sizeof (target)) == 0 ? "consumed" : NULL;
}

const char *
quest_text (const uint8_t *block)
{
  static char  texts[4][256];
  static int   next;
  char         *text = texts[next++ % 4];
  const char   *state = quest_state (block);
  uint32_t     fields[QUEST_FIELDS];
  size_t       used = 0;
  int          index;

  quest_read (block, fields);
  if ((state != NULL) && (strcmp (state, "armed") == 0)) {
    snprintf (text, sizeof (texts[0]), "armed, %u quest boot%s", fields[QUEST_QUEFI],
              fields[QUEST_QUEFI] > 1 ? "s" : "");
  } else if (state != NULL) {
    snprintf (text, sizeof (texts[0]), "%s", state);
  } else {
    for (index = 0; index < QUEST_FIELDS; index++) {
      used += (size_t)snprintf (text + used, sizeof (texts[0]) - used, "%s%s %u", index ? ", " : "",
                                field_names[index], fields[index]);
    }
  }

  return text;
}

bool
has_fv (const uint8_t *toolsfv, size_t size)
{
  return (size >= 0x2C) && (memcmp (toolsfv + 0x28, "_FVH", 4) == 0);
}

void
payload_version (const uint8_t *data, size_t size, char version[VERSION_SIZE])
{
  uint32_t  pe;
  uint32_t  fields;

  version[0] = '\0';
  if ((size < PE_POINTER + 4) || (memcmp (data, "MZ", 2) != 0)) {
    return;
  }

  pe = le32 (data + PE_POINTER);
  if ((pe > size) || (size - pe < PE_IMAGE_VERSION + 4) || (memcmp (data + pe, "PE\0\0", 4) != 0)) {
    return;
  }

  fields = le32 (data + pe + PE_IMAGE_VERSION);
  if (fields != 0) {
    snprintf (version, VERSION_SIZE, "%u.%u", fields & 0xFFFF, fields >> 16);
  }
}
