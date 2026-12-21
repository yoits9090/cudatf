#ifndef CTF_CTF_H
#define CTF_CTF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CTF_ABI 1u
#define CTF_DT 0.015f
#define CTF_MAX_ACTORS 32u
#define CTF_CMD_BYTES 64u

enum {
  CTF_OK = 0,
  CTF_INVALID = 1,
  CTF_STALE = 2,
  CTF_CAPACITY = 3,
  CTF_MISMATCH = 4,
  CTF_IO = 5,
  CTF_UNSUPPORTED = 6
};

enum { CTF_ATTACK = 1u, CTF_JUMP = 2u, CTF_DUCK = 4u, CTF_RELOAD = 8192u };

typedef struct ctf_world ctf_world;
typedef struct {
  uint32_t index, generation;
} ctf_ref;
typedef struct {
  uint32_t abi, capacity;
  uint64_t seed;
} ctf_config_v1;
typedef struct {
  int code;
  uint32_t tick;
  ctf_ref actor;
  char detail[192];
} ctf_fault_v1;
typedef struct {
  ctf_ref actor;
  int32_t number, client_tick;
  float angles[3], move[3];
  uint32_t buttons;
  int32_t weapon, subtype, shared_seed;
  int16_t dx, dy;
  uint8_t impulse, reserved[3];
} ctf_cmd_v1;
typedef struct {
  uint32_t tick, tickbase, pressed, released;
  int32_t server_seed;
  ctf_cmd_v1 last;
} ctf_snapshot_v1;

int ctf_create(const ctf_config_v1 *, ctf_world **, ctf_fault_v1 *);
int ctf_join(ctf_world *, ctf_ref *, ctf_fault_v1 *);
int ctf_leave(ctf_world *, ctf_ref, ctf_fault_v1 *);
int ctf_step(ctf_world *, const ctf_cmd_v1 *, uint32_t, ctf_fault_v1 *);
int ctf_observe(const ctf_world *, ctf_ref, ctf_snapshot_v1 *, ctf_fault_v1 *);
uint32_t ctf_tick(const ctf_world *);
int ctf_save(const ctf_world *, uint8_t *, size_t, size_t *);
int ctf_load(ctf_world *, const uint8_t *, size_t, ctf_fault_v1 *);
void ctf_destroy(ctf_world *);
int ctf_cmd_write(uint8_t dst[CTF_CMD_BYTES], const ctf_cmd_v1 *cmd);
int ctf_cmd_read(ctf_cmd_v1 *cmd, const uint8_t src[CTF_CMD_BYTES]);
float ctf_time(uint32_t ticks);
int ctf_ticks(float seconds, uint32_t *out);

typedef struct {
  float start[3], delta[3], offset[3], extents[3];
  int ray, swept;
} ctf_ray;
void ctf_ray_init(ctf_ray *out, const float start[3], const float delta[3], const float mins[3],
                  const float maxs[3], int hull);

#ifdef __cplusplus
}
#endif

#endif
