#include <stdio.h>
#include <string.h>

#include "xrboot.h"

static const uint32_t  sha256_constants[64] = {
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t
rotate (uint32_t value, int bits)
{
  return (value >> bits) | (value << (32 - bits));
}

static void
sha256_block (struct sha256 *ctx, const uint8_t *block)
{
  uint32_t  w[64];
  uint32_t  v[8];
  int       index;

  for (index = 0; index < 16; index++) {
    w[index] = (uint32_t)block[4 * index] << 24 | (uint32_t)block[4 * index + 1] << 16 |
               (uint32_t)block[4 * index + 2] << 8 | block[4 * index + 3];
  }

  for (index = 16; index < 64; index++) {
    w[index] = w[index - 16] + w[index - 7] +
               (rotate (w[index - 15], 7) ^ rotate (w[index - 15], 18) ^ (w[index - 15] >> 3)) +
               (rotate (w[index - 2], 17) ^ rotate (w[index - 2], 19) ^ (w[index - 2] >> 10));
  }

  memcpy (v, ctx->state, sizeof (v));
  for (index = 0; index < 64; index++) {
    uint32_t  t1 = v[7] + (rotate (v[4], 6) ^ rotate (v[4], 11) ^ rotate (v[4], 25)) +
                   ((v[4] & v[5]) ^ (~v[4] & v[6])) + sha256_constants[index] + w[index];
    uint32_t  t2 = (rotate (v[0], 2) ^ rotate (v[0], 13) ^ rotate (v[0], 22)) +
                   ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));

    memmove (v + 1, v, 7 * sizeof (v[0]));
    v[4] += t1;
    v[0]  = t1 + t2;
  }

  for (index = 0; index < 8; index++) {
    ctx->state[index] += v[index];
  }
}

void
sha256_init (struct sha256 *ctx)
{
  static const uint32_t  initial[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
  };

  memcpy (ctx->state, initial, sizeof (initial));
  ctx->length = 0;
  ctx->used   = 0;
}

void
sha256_update (struct sha256 *ctx, const void *data, size_t size)
{
  const uint8_t  *bytes = data;

  ctx->length += size;
  if (ctx->used > 0) {
    size_t  take = 64 - ctx->used < size ? 64 - ctx->used : size;

    memcpy (ctx->block + ctx->used, bytes, take);
    ctx->used += take;
    bytes     += take;
    size      -= take;
    if (ctx->used < 64) {
      return;
    }

    sha256_block (ctx, ctx->block);
    ctx->used = 0;
  }

  for ( ; size >= 64; bytes += 64, size -= 64) {
    sha256_block (ctx, bytes);
  }

  memcpy (ctx->block, bytes, size);
  ctx->used = size;
}

void
sha256_final (struct sha256 *ctx, uint8_t digest[32])
{
  uint64_t  bits = ctx->length * 8;
  int       index;

  ctx->block[ctx->used++] = 0x80;
  if (ctx->used > 56) {
    memset (ctx->block + ctx->used, 0, 64 - ctx->used);
    sha256_block (ctx, ctx->block);
    ctx->used = 0;
  }

  memset (ctx->block + ctx->used, 0, 56 - ctx->used);
  for (index = 0; index < 8; index++) {
    ctx->block[56 + index] = (uint8_t)(bits >> (56 - 8 * index));
  }

  sha256_block (ctx, ctx->block);
  for (index = 0; index < 32; index++) {
    digest[index] = (uint8_t)(ctx->state[index / 4] >> (24 - 8 * (index % 4)));
  }
}

void
sha256_final_hex (struct sha256 *ctx, char hex[65])
{
  uint8_t  digest[32];
  int      index;

  sha256_final (ctx, digest);
  for (index = 0; index < 32; index++) {
    snprintf (hex + 2 * index, 3, "%02x", digest[index]);
  }
}

void
sha256_hex (const void *data, size_t size, char hex[65])
{
  struct sha256  ctx;

  sha256_init (&ctx);
  sha256_update (&ctx, data, size);
  sha256_final_hex (&ctx, hex);
}

uint32_t
crc32 (uint32_t crc, const void *data, size_t size)
{
  static uint32_t  table[256];
  const uint8_t    *bytes = data;
  size_t           index;

  if (table[1] == 0) {
    for (index = 0; index < 256; index++) {
      uint32_t  value = (uint32_t)index;
      int       bit;

      for (bit = 0; bit < 8; bit++) {
        value = (value >> 1) ^ (value & 1 ? 0xEDB88320 : 0);
      }

      table[index] = value;
    }
  }

  crc = ~crc;
  for (index = 0; index < size; index++) {
    crc = (crc >> 8) ^ table[(crc ^ bytes[index]) & 0xFF];
  }

  return ~crc;
}
