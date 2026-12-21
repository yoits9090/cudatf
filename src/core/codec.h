#ifndef CTF_CORE_CODEC_H
#define CTF_CORE_CODEC_H

#include "ctf/ctf.h"

#include <math.h>

static inline uint16_t get_le16(const uint8_t *p) {
  return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t get_le32(const uint8_t *p) {
  return (uint32_t)get_le16(p) | ((uint32_t)get_le16(p + 2) << 16);
}

static inline uint64_t get_le64(const uint8_t *p) {
  return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

static inline void put_le16(uint8_t *p, uint16_t value) {
  p[0] = (uint8_t)value;
  p[1] = (uint8_t)(value >> 8);
}

static inline void put_le32(uint8_t *p, uint32_t value) {
  put_le16(p, (uint16_t)value);
  put_le16(p + 2, (uint16_t)(value >> 16));
}

static inline void put_le64(uint8_t *p, uint64_t value) {
  put_le32(p, (uint32_t)value);
  put_le32(p + 4, (uint32_t)(value >> 32));
}

/* Sequence and handle checks belong to admission, not the wire codec. */
static inline int valid_payload(const ctf_cmd_v1 *cmd) {
  for (unsigned i = 0; i < 3; ++i) {
    if (cmd->reserved[i] || !isfinite(cmd->angles[i]) || !isfinite(cmd->move[i]))
      return 0;
  }
  return 1;
}

/* IEEE CRC-32, for the bounded FSNP record only. */
static inline uint32_t snapshot_crc32(const uint8_t *p, size_t length) {
  uint32_t crc = UINT32_MAX;
  for (size_t i = 0; i < length; ++i) {
    crc ^= p[i];
    for (unsigned j = 0; j < 8; ++j)
      crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0u);
  }
  return ~crc;
}

#endif
