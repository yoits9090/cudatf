#include "codec.h"

#include <float.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128,
               "command v1 requires binary32 floats");

static void put_float(uint8_t *p, float value) {
  uint32_t bits;
  memcpy(&bits, &value, sizeof(bits));
  put_le32(p, bits);
}

static float get_float(const uint8_t *p) {
  uint32_t bits = get_le32(p);
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

/* Copy exact-width two's-complement bits instead of narrowing out-of-range unsigned values. */
static int32_t get_i32(const uint8_t *p) {
  uint32_t bits = get_le32(p);
  int32_t value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static int16_t get_i16(const uint8_t *p) {
  uint16_t bits = get_le16(p);
  int16_t value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

int ctf_cmd_write(uint8_t dst[CTF_CMD_BYTES], const ctf_cmd_v1 *cmd) {
  if (!dst || !cmd || !valid_payload(cmd))
    return CTF_INVALID;

  put_le32(dst, cmd->actor.index);
  put_le32(dst + 4, cmd->actor.generation);
  put_le32(dst + 8, (uint32_t)cmd->number);
  put_le32(dst + 12, (uint32_t)cmd->client_tick);
  for (unsigned i = 0; i < 3; ++i) {
    put_float(dst + 16 + 4 * i, cmd->angles[i]);
    put_float(dst + 28 + 4 * i, cmd->move[i]);
  }
  put_le32(dst + 40, cmd->buttons);
  put_le32(dst + 44, (uint32_t)cmd->weapon);
  put_le32(dst + 48, (uint32_t)cmd->subtype);
  put_le32(dst + 52, (uint32_t)cmd->shared_seed);
  put_le16(dst + 56, (uint16_t)cmd->dx);
  put_le16(dst + 58, (uint16_t)cmd->dy);
  dst[60] = cmd->impulse;
  memset(dst + 61, 0, 3);
  return CTF_OK;
}

int ctf_cmd_read(ctf_cmd_v1 *cmd, const uint8_t src[CTF_CMD_BYTES]) {
  if (!cmd || !src)
    return CTF_INVALID;

  ctf_cmd_v1 next = {0};
  next.actor.index = get_le32(src);
  next.actor.generation = get_le32(src + 4);
  next.number = get_i32(src + 8);
  next.client_tick = get_i32(src + 12);
  for (unsigned i = 0; i < 3; ++i) {
    next.angles[i] = get_float(src + 16 + 4 * i);
    next.move[i] = get_float(src + 28 + 4 * i);
  }
  next.buttons = get_le32(src + 40);
  next.weapon = get_i32(src + 44);
  next.subtype = get_i32(src + 48);
  next.shared_seed = get_i32(src + 52);
  next.dx = get_i16(src + 56);
  next.dy = get_i16(src + 58);
  next.impulse = src[60];
  memcpy(next.reserved, src + 61, sizeof(next.reserved));
  if (!valid_payload(&next))
    return CTF_INVALID;
  *cmd = next;
  return CTF_OK;
}
