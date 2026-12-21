#include "codec.h"
#include "world.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct actor {
  uint32_t generation, active;
  uint32_t tickbase, pressed, released;
  int32_t server_seed;
  ctf_cmd_v1 last;
};

struct ctf_world {
  uint32_t capacity, tick;
  uint64_t rng;
  struct actor actors[CTF_MAX_ACTORS];
};

static const ctf_ref no_actor = {0, 0};

uint32_t ctf_tick(const ctf_world *world) {
  return world ? world->tick : 0;
}

static int fail(ctf_fault_v1 *fault, int code, const ctf_world *world, ctf_ref actor, const char *detail) {
  if (fault) {
    *fault = (ctf_fault_v1){.code = code, .tick = ctf_tick(world), .actor = actor};
    snprintf(fault->detail, sizeof(fault->detail), "%s", detail);
  }
  return code;
}

static int live(const ctf_world *world, ctf_ref ref) {
  return ref.index < world->capacity && world->actors[ref.index].active &&
         world->actors[ref.index].generation == ref.generation;
}

int ctf_create(const ctf_config_v1 *config, ctf_world **out, ctf_fault_v1 *fault) {
  if (!config || !out)
    return fail(fault, CTF_INVALID, NULL, no_actor, "missing config or world output");
  if (config->abi != CTF_ABI)
    return fail(fault, CTF_MISMATCH, NULL, no_actor, "world ABI mismatch");
  if (!config->capacity || config->capacity > CTF_MAX_ACTORS)
    return fail(fault, CTF_INVALID, NULL, no_actor, "invalid actor capacity");

  ctf_world *world = calloc(1, sizeof(*world));
  if (!world)
    return fail(fault, CTF_CAPACITY, NULL, no_actor, "cannot allocate world");
  world->capacity = config->capacity;
  world->rng = config->seed;
  for (uint32_t i = 0; i < world->capacity; ++i)
    world->actors[i].generation = 1;
  *out = world;
  return CTF_OK;
}

void ctf_destroy(ctf_world *world) {
  free(world);
}

void ctf_world_restart(ctf_world *target, const ctf_world *initial, uint64_t seed) {
  *target = *initial;
  target->rng = seed;
}

void ctf_world_copy(ctf_world *target, const ctf_world *source) {
  *target = *source;
}

int ctf_join(ctf_world *world, ctf_ref *out, ctf_fault_v1 *fault) {
  if (!world || !out)
    return fail(fault, CTF_INVALID, world, no_actor, "missing world or handle output");
  for (uint32_t i = 0; i < world->capacity; ++i) {
    struct actor *a = &world->actors[i];
    if (!a->active) {
      a->active = 1;
      a->last.actor = (ctf_ref){i, a->generation};
      *out = a->last.actor;
      return CTF_OK;
    }
  }
  return fail(fault, CTF_CAPACITY, world, no_actor, "actor capacity exhausted");
}

int ctf_leave(ctf_world *world, ctf_ref ref, ctf_fault_v1 *fault) {
  if (!world)
    return fail(fault, CTF_INVALID, world, ref, "missing world");
  if (!live(world, ref))
    return fail(fault, CTF_STALE, world, ref, "stale actor on leave");
  if (ref.generation == UINT32_MAX)
    return fail(fault, CTF_CAPACITY, world, ref, "actor generation exhausted");
  world->actors[ref.index] = (struct actor){.generation = ref.generation + 1};
  return CTF_OK;
}

int ctf_observe(const ctf_world *world, ctf_ref ref, ctf_snapshot_v1 *out, ctf_fault_v1 *fault) {
  if (!world || !out)
    return fail(fault, CTF_INVALID, world, ref, "missing world or observation output");
  if (!live(world, ref))
    return fail(fault, CTF_STALE, world, ref, "stale actor on observe");
  const struct actor *a = &world->actors[ref.index];
  *out = (ctf_snapshot_v1){.tick = world->tick,
                           .tickbase = a->tickbase,
                           .pressed = a->pressed,
                           .released = a->released,
                           .server_seed = a->server_seed,
                           .last = a->last};
  return CTF_OK;
}

int ctf_step(ctf_world *world, const ctf_cmd_v1 *cmds, uint32_t count, ctf_fault_v1 *fault) {
  if (!world || (!cmds && count))
    return fail(fault, CTF_INVALID, world, no_actor, "missing world or command batch");
  if (world->tick == UINT32_MAX)
    return fail(fault, CTF_CAPACITY, world, no_actor, "world clock exhausted");

  /* Validate against earlier entries in this batch before changing even frame-local state.
     Strictly increasing positive numbers bound each tickbase by the last number. */
  int32_t previous[CTF_MAX_ACTORS];
  for (uint32_t i = 0; i < world->capacity; ++i)
    previous[i] = world->actors[i].last.number;
  for (uint32_t i = 0; i < count; ++i) {
    const ctf_cmd_v1 *cmd = &cmds[i];
    if (!live(world, cmd->actor))
      return fail(fault, CTF_STALE, world, cmd->actor, "stale command actor");
    if (cmd->number <= previous[cmd->actor.index])
      return fail(fault, CTF_INVALID, world, cmd->actor, "command number did not increase");
    if (!valid_payload(cmd))
      return fail(fault, CTF_INVALID, world, cmd->actor, "non-finite command or nonzero reserved bytes");
    previous[cmd->actor.index] = cmd->number;
  }

  ++world->tick;
  for (uint32_t i = 0; i < world->capacity; ++i) {
    world->actors[i].pressed = 0;
    world->actors[i].released = 0;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const ctf_cmd_v1 *cmd = &cmds[i];
    struct actor *a = &world->actors[cmd->actor.index];
    a->pressed |= cmd->buttons & ~a->last.buttons;
    a->released |= a->last.buttons & ~cmd->buttons;
    ++a->tickbase;
    a->last = *cmd;
    world->rng = world->rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    a->server_seed = (int32_t)(world->rng >> 33);
  }
  return CTF_OK;
}

/* FSNP v1: magic, version, total bytes, capacity, tick, 64-bit RNG state;
   one record per slot (including free generations), then a CRC of all preceding bytes. */
enum { FSNP_VERSION = 1, HEADER_BYTES = 28, SLOT_BYTES = 24 + CTF_CMD_BYTES, CRC_BYTES = 4 };

static size_t snapshot_size(const ctf_world *world) {
  return HEADER_BYTES + world->capacity * SLOT_BYTES + CRC_BYTES;
}

int ctf_save(const ctf_world *world, uint8_t *dst, size_t capacity, size_t *required) {
  if (!world || !required)
    return CTF_INVALID;
  size_t size = snapshot_size(world);
  *required = size;
  if (!dst)
    return capacity == 0 ? CTF_OK : CTF_INVALID;
  if (capacity < size)
    return CTF_CAPACITY;

  memcpy(dst, "FSNP", 4);
  put_le32(dst + 4, FSNP_VERSION);
  put_le32(dst + 8, (uint32_t)size);
  put_le32(dst + 12, world->capacity);
  put_le32(dst + 16, world->tick);
  put_le64(dst + 20, world->rng);
  for (uint32_t i = 0; i < world->capacity; ++i) {
    const struct actor *a = &world->actors[i];
    uint8_t *p = dst + HEADER_BYTES + i * SLOT_BYTES;
    put_le32(p, a->generation);
    put_le32(p + 4, a->active);
    put_le32(p + 8, a->tickbase);
    put_le32(p + 12, a->pressed);
    put_le32(p + 16, a->released);
    put_le32(p + 20, (uint32_t)a->server_seed);
    if (ctf_cmd_write(p + 24, &a->last) != CTF_OK)
      return CTF_INVALID;
  }
  put_le32(dst + size - CRC_BYTES, snapshot_crc32(dst, size - CRC_BYTES));
  return CTF_OK;
}

static int read_slot(struct actor *a, const uint8_t *p, uint32_t index, uint32_t tick) {
  static const uint8_t zero[SLOT_BYTES] = {0};
  a->generation = get_le32(p);
  a->active = get_le32(p + 4);
  if (!a->generation || a->active > 1)
    return 0;
  if (!a->active)
    return memcmp(p + 8, zero, SLOT_BYTES - 8) == 0;

  a->tickbase = get_le32(p + 8);
  a->pressed = get_le32(p + 12);
  a->released = get_le32(p + 16);
  uint32_t seed = get_le32(p + 20);
  if (seed > INT32_MAX || ctf_cmd_read(&a->last, p + 24) != CTF_OK)
    return 0;
  a->server_seed = (int32_t)seed;
  if (a->last.actor.index != index || a->last.actor.generation != a->generation)
    return 0;
  if (!a->tickbase)
    return !a->pressed && !a->released && !seed && memcmp(p + 32, zero, SLOT_BYTES - 32) == 0;
  if (!tick || a->last.number <= 0 || a->tickbase > (uint32_t)a->last.number)
    return 0;

  /* A single edge must agree with the final held mask. A bit that fell and
     ended held needs at least three commands since joining (down/up/down). */
  uint32_t held = a->last.buttons;
  if ((a->pressed & ~a->released & ~held) || (a->released & ~a->pressed & held))
    return 0;
  if (a->tickbase == 1 && (a->released || (a->pressed && a->pressed != held)))
    return 0;
  if (a->tickbase < 3 && (a->released & held))
    return 0;
  return tick != 1 || a->pressed == (held | a->released);
}

int ctf_load(ctf_world *world, const uint8_t *src, size_t length, ctf_fault_v1 *fault) {
  if (!world || !src || length < HEADER_BYTES)
    return fail(fault, CTF_INVALID, world, no_actor, "missing world or incomplete FSNP header");
  if (memcmp(src, "FSNP", 4) || get_le32(src + 4) != FSNP_VERSION)
    return fail(fault, CTF_MISMATCH, world, no_actor, "FSNP schema mismatch");
  if (get_le32(src + 12) != world->capacity)
    return fail(fault, CTF_MISMATCH, world, no_actor, "FSNP actor capacity mismatch");
  if (length != snapshot_size(world) || get_le32(src + 8) != length)
    return fail(fault, CTF_INVALID, world, no_actor, "wrong FSNP length");
  if (get_le32(src + length - CRC_BYTES) != snapshot_crc32(src, length - CRC_BYTES))
    return fail(fault, CTF_INVALID, world, no_actor, "FSNP checksum mismatch");

  ctf_world next = {.capacity = world->capacity, .tick = get_le32(src + 16), .rng = get_le64(src + 20)};
  for (uint32_t i = 0; i < next.capacity; ++i) {
    const uint8_t *p = src + HEADER_BYTES + i * SLOT_BYTES;
    if (!read_slot(&next.actors[i], p, i, next.tick))
      return fail(fault, CTF_INVALID, world, (ctf_ref){i, next.actors[i].generation}, "invalid FSNP actor");
  }
  *world = next;
  return CTF_OK;
}
