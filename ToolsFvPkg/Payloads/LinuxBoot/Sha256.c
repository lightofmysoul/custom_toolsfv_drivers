#include "LinuxBoot.h"

#define ROTR(Value, Bits)  (((Value) >> (Bits)) | ((Value) << (32 - (Bits))))

STATIC CONST UINT32  mRoundConstants[64] = {
  0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
  0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
  0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
  0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
  0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
  0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
  0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
  0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2
};

STATIC
VOID
Sha256Block (
  IN OUT SHA256_CONTEXT  *Context,
  IN     CONST UINT8     *Block
  )
{
  UINT32  Words[64];
  UINT32  State[8];
  UINT32  Sum1;
  UINT32  Sum0;
  UINTN   Index;

  for (Index = 0; Index < 16; Index++) {
    Words[Index] = SwapBytes32 (ReadUnaligned32 ((CONST UINT32 *)(Block + Index * 4)));
  }

  for (Index = 16; Index < 64; Index++) {
    Words[Index] = Words[Index - 16] + Words[Index - 7] +
                   (ROTR (Words[Index - 15], 7) ^ ROTR (Words[Index - 15], 18) ^ (Words[Index - 15] >> 3)) +
                   (ROTR (Words[Index - 2], 17) ^ ROTR (Words[Index - 2], 19) ^ (Words[Index - 2] >> 10));
  }

  CopyMem (State, Context->State, sizeof (State));
  for (Index = 0; Index < 64; Index++) {
    Sum1 = State[7] + (ROTR (State[4], 6) ^ ROTR (State[4], 11) ^ ROTR (State[4], 25)) +
           ((State[4] & State[5]) ^ (~State[4] & State[6])) + mRoundConstants[Index] + Words[Index];
    Sum0 = (ROTR (State[0], 2) ^ ROTR (State[0], 13) ^ ROTR (State[0], 22)) +
           ((State[0] & State[1]) ^ (State[0] & State[2]) ^ (State[1] & State[2]));
    State[7] = State[6];
    State[6] = State[5];
    State[5] = State[4];
    State[4] = State[3] + Sum1;
    State[3] = State[2];
    State[2] = State[1];
    State[1] = State[0];
    State[0] = Sum1 + Sum0;
  }

  for (Index = 0; Index < 8; Index++) {
    Context->State[Index] += State[Index];
  }
}

VOID
Sha256Init (
  OUT SHA256_CONTEXT  *Context
  )
{
  STATIC CONST UINT32  Initial[8] = {
    0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19
  };

  CopyMem (Context->State, Initial, sizeof (Initial));
  Context->Length = 0;
  Context->Used   = 0;
}

VOID
Sha256Update (
  IN OUT SHA256_CONTEXT  *Context,
  IN     CONST VOID      *Data,
  IN     UINTN           Size
  )
{
  CONST UINT8  *Bytes;
  UINTN        Chunk;

  Bytes            = Data;
  Context->Length += Size;
  while (Size > 0) {
    Chunk = MIN (Size, sizeof (Context->Buffer) - Context->Used);
    CopyMem (Context->Buffer + Context->Used, Bytes, Chunk);
    Context->Used += Chunk;
    Bytes         += Chunk;
    Size          -= Chunk;
    if (Context->Used == sizeof (Context->Buffer)) {
      Sha256Block (Context, Context->Buffer);
      Context->Used = 0;
    }
  }
}

VOID
Sha256Final (
  IN OUT SHA256_CONTEXT  *Context,
  OUT    UINT8           Digest[SHA256_DIGEST_SIZE]
  )
{
  UINT64  Bits;
  UINTN   Index;

  Bits                             = Context->Length * 8;
  Context->Buffer[Context->Used++] = 0x80;
  if (Context->Used > sizeof (Context->Buffer) - sizeof (Bits)) {
    ZeroMem (Context->Buffer + Context->Used, sizeof (Context->Buffer) - Context->Used);
    Sha256Block (Context, Context->Buffer);
    Context->Used = 0;
  }

  ZeroMem (Context->Buffer + Context->Used, sizeof (Context->Buffer) - sizeof (Bits) - Context->Used);
  WriteUnaligned64 ((UINT64 *)(Context->Buffer + sizeof (Context->Buffer) - sizeof (Bits)), SwapBytes64 (Bits));
  Sha256Block (Context, Context->Buffer);
  for (Index = 0; Index < 8; Index++) {
    WriteUnaligned32 ((UINT32 *)(Digest + Index * 4), SwapBytes32 (Context->State[Index]));
  }
}
