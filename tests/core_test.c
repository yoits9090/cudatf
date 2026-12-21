#include "ctf/ctf.h"
#include "../src/core/codec.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
  if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    exit(EXIT_FAILURE); \
  } \
} while (0)

enum { HEADER = 28, SLOT = 88, MAX_IMAGE = HEADER + SLOT * CTF_MAX_ACTORS + 4 };

static ctf_world *create(uint32_t capacity, uint64_t seed) {
  ctf_world *world = NULL;
  ctf_config_v1 config = {CTF_ABI, capacity, seed};
  CHECK(ctf_create(&config, &world, NULL) == CTF_OK && world);
  return world;
}

static ctf_ref join(ctf_world *world) {
  ctf_ref ref;
  CHECK(ctf_join(world, &ref, NULL) == CTF_OK);
  return ref;
}

static ctf_snapshot_v1 observe(const ctf_world *world, ctf_ref ref) {
  ctf_snapshot_v1 s;
  CHECK(ctf_observe(world, ref, &s, NULL) == CTF_OK);
  CHECK(s.last.actor.index == ref.index && s.last.actor.generation == ref.generation);
  return s;
}

static size_t save(const ctf_world *world, uint8_t *bytes) {
  size_t n, used;
  CHECK(ctf_save(world, NULL, 0, &n) == CTF_OK && n <= MAX_IMAGE);
  CHECK(ctf_save(world, bytes, n, &used) == CTF_OK && used == n);
  return n;
}

static void check_image(const ctf_world *world, const uint8_t *expected, size_t n) {
  uint8_t actual[MAX_IMAGE];
  CHECK(save(world, actual) == n && memcmp(actual, expected, n) == 0);
}

static void test_clock(void) {
  uint32_t ticks;
  CHECK(ctf_time(0) == 0 && ctf_time(1) == 0.015f && ctf_time(10) == 10 * CTF_DT);
  CHECK(ctf_ticks(-0.0f, &ticks) == CTF_OK && ticks == 0);
  CHECK(ctf_ticks(0.499f * CTF_DT, &ticks) == CTF_OK && ticks == 0);
  CHECK(ctf_ticks(0.5f * CTF_DT, &ticks) == CTF_OK && ticks == 1);
  CHECK(ctf_ticks(1.5f * CTF_DT, &ticks) == CTF_OK && ticks == 2);
  CHECK(ctf_ticks(ctf_time(750000), &ticks) == CTF_OK && ticks == 750000);
  float limit = 0x1p32f * CTF_DT;
  CHECK(ctf_ticks(nextafterf(limit, 0.0f), &ticks) == CTF_OK && ticks == UINT32_MAX - 255);
  float invalid[] = {-0.001f, -INFINITY, INFINITY, NAN, limit, FLT_MAX};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
    ticks = 42;
    CHECK(ctf_ticks(invalid[i], &ticks) == CTF_INVALID && ticks == 42);
  }
  CHECK(ctf_ticks(0, NULL) == CTF_INVALID);
}

static void test_wire(void) {
  const uint8_t golden[CTF_CMD_BYTES] = {
      0x78, 0x56, 0x34, 0x12, 0xef, 0xcd, 0xab, 0x90, 0xfe, 0xff, 0xff, 0xff, 0, 0, 0, 0x80,
      0, 0, 0x80, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0, 0x80, 0, 0, 0xc0, 0xbf,
      0, 0, 0, 0, 0, 0, 0x80, 0x40, 1, 0x20, 0, 0x80, 0xf9, 0xff, 0xff, 0xff,
      0xff, 0xff, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xff, 0, 0x80, 0xfe, 0xff, 0xfb, 0, 0, 0};
  ctf_cmd_v1 cmd = {.actor = {0x12345678, 0x90abcdef}, .number = -2, .client_tick = INT32_MIN,
                    .angles = {1, -2, -0.0f}, .move = {-1.5f, 0, 4}, .buttons = 0x80002001,
                    .weapon = -7, .subtype = INT32_MAX, .shared_seed = -1,
                    .dx = INT16_MIN, .dy = -2, .impulse = 0xfb};
  uint8_t wire[CTF_CMD_BYTES], bad[CTF_CMD_BYTES];
  memset(wire, 0xff, sizeof(wire));
  CHECK(ctf_cmd_write(wire, &cmd) == CTF_OK && !memcmp(wire, golden, sizeof(wire)));
  ctf_cmd_v1 read;
  CHECK(ctf_cmd_read(&read, golden) == CTF_OK);
  CHECK(read.number == -2 && read.client_tick == INT32_MIN && signbit(read.angles[2]));
  CHECK(read.dx == INT16_MIN && read.dy == -2 && read.shared_seed == -1 && read.weapon == -7);
  CHECK(ctf_cmd_write(wire, &read) == CTF_OK && !memcmp(wire, golden, sizeof(wire)));
  cmd.actor.index = 0;
  for (unsigned i = 0; i < 3; ++i) {
    memcpy(bad, golden, sizeof(bad));
    bad[0] = 0;
    bad[61 + i] = 1;
    CHECK(ctf_cmd_read(&read, bad) == CTF_INVALID);
    cmd.reserved[i] = 1;
    CHECK(ctf_cmd_write(wire, &cmd) == CTF_INVALID);
    cmd.reserved[i] = 0;
  }
  memcpy(bad, golden, sizeof(bad));
  put_le32(bad + 16, 0x7f800000);
  CHECK(ctf_cmd_read(&read, bad) == CTF_INVALID);
  cmd.move[2] = NAN;
  CHECK(ctf_cmd_write(wire, &cmd) == CTF_INVALID && !memcmp(wire, golden, sizeof(wire)));
  CHECK(ctf_cmd_write(wire, &read) == CTF_OK && !memcmp(wire, golden, sizeof(wire)));
  CHECK(ctf_cmd_read(NULL, wire) == CTF_INVALID && ctf_cmd_write(NULL, &read) == CTF_INVALID);
}

static void test_slots(void) {
  ctf_fault_v1 fault;
  ctf_config_v1 config = {CTF_ABI, 0, 0};
  ctf_world *world = NULL;
  CHECK(ctf_create(&config, &world, &fault) == CTF_INVALID && fault.code == CTF_INVALID && fault.detail[0]);
  config.capacity = CTF_MAX_ACTORS + 1;
  CHECK(ctf_create(&config, &world, NULL) != CTF_OK);
  config.capacity = 1;
  config.abi = 0;
  CHECK(ctf_create(&config, &world, NULL) != CTF_OK);
  CHECK(ctf_step(NULL, NULL, 0, &fault) == CTF_INVALID && fault.tick == 0);
  ctf_destroy(NULL);

  world = create(CTF_MAX_ACTORS, 0);
  ctf_ref refs[CTF_MAX_ACTORS], extra;
  for (uint32_t i = 0; i < CTF_MAX_ACTORS; ++i) {
    refs[i] = join(world);
    CHECK(refs[i].index == i && refs[i].generation == 1);
  }
  CHECK(ctf_join(world, &extra, &fault) == CTF_CAPACITY && fault.code == CTF_CAPACITY);
  ctf_cmd_v1 cmd = {.actor = refs[0], .number = INT32_MAX, .buttons = CTF_ATTACK};
  CHECK(ctf_step(world, &cmd, 1, NULL) == CTF_OK);
  CHECK(ctf_leave(world, refs[7], NULL) == CTF_OK && ctf_leave(world, refs[0], NULL) == CTF_OK);
  ctf_snapshot_v1 s;
  CHECK(ctf_observe(world, refs[0], &s, &fault) == CTF_STALE && fault.tick == 1);
  extra = join(world);
  CHECK(extra.index == 0 && extra.generation == 2);
  s = observe(world, extra);
  CHECK(s.tick == 1 && !s.tickbase && !s.last.number && !s.last.buttons && !s.pressed && !s.released && !s.server_seed);
  CHECK(ctf_step(world, &cmd, 1, NULL) == CTF_STALE && ctf_tick(world) == 1);
  CHECK(ctf_leave(world, refs[0], NULL) == CTF_STALE);
  CHECK(ctf_observe(world, (ctf_ref){UINT32_MAX, 1}, &s, NULL) == CTF_STALE);
  extra = join(world);
  CHECK(extra.index == 7 && extra.generation == 2);
  ctf_destroy(world);
}

static void test_batches(void) {
  ctf_world *world = create(2, UINT64_C(0xf00dcafe12345678));
  ctf_ref a = join(world);
  ctf_ref b = join(world);
  ctf_cmd_v1 zero = {.actor = a};
  CHECK(ctf_step(world, &zero, 1, NULL) == CTF_INVALID && ctf_tick(world) == 0);
  ctf_cmd_v1 first[] = {{.actor = a, .number = 1, .buttons = CTF_ATTACK},
                        {.actor = b, .number = 1, .buttons = CTF_DUCK},
                        {.actor = a, .number = 3, .buttons = CTF_JUMP, .shared_seed = -35}};
  CHECK(ctf_step(world, first, 3, NULL) == CTF_OK);
  ctf_snapshot_v1 s = observe(world, a);
  CHECK(s.tick == 1 && s.tickbase == 2 && s.last.number == 3 && s.last.shared_seed == -35);
  CHECK(s.pressed == (CTF_ATTACK | CTF_JUMP) && s.released == CTF_ATTACK && s.server_seed == 816009055);
  s = observe(world, b);
  CHECK(s.tickbase == 1 && s.pressed == CTF_DUCK && !s.released && s.server_seed == 1558207632);

  uint8_t before[MAX_IMAGE];
  size_t n = save(world, before);
  CHECK(ctf_step(world, first + 2, 1, NULL) == CTF_INVALID);
  check_image(world, before, n);
  ctf_cmd_v1 batch[3] = {{.actor = a, .number = 4, .buttons = CTF_ATTACK}, {.actor = b, .number = 2}};
  ctf_cmd_v1 invalid[] = {{.actor = a, .number = 4}, {.actor = a, .number = 3},
                          {.actor = b, .number = 0}, {.actor = a, .number = -1},
                          {.actor = a, .number = 5, .angles = {0, NAN}},
                          {.actor = b, .number = 3, .move = {0, 0, INFINITY}},
                          {.actor = b, .number = 3, .reserved = {0, 1}},
                          {.actor = {0, 2}, .number = 5}};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
    batch[2] = invalid[i];
    ctf_fault_v1 fault = {0};
    int rc = ctf_step(world, batch, 3, &fault);
    CHECK(rc != CTF_OK && fault.code == rc && fault.tick == 1 && fault.detail[0]);
    CHECK(fault.actor.index == invalid[i].actor.index && fault.actor.generation == invalid[i].actor.generation);
    check_image(world, before, n);
  }
  CHECK(ctf_step(world, NULL, 1, NULL) == CTF_INVALID);
  check_image(world, before, n);
  CHECK(ctf_step(world, NULL, 0, NULL) == CTF_OK);
  s = observe(world, a);
  CHECK(s.tick == 2 && s.tickbase == 2 && !s.pressed && !s.released && s.last.buttons == CTF_JUMP);
  CHECK(ctf_step(world, batch, 1, NULL) == CTF_OK);
  s = observe(world, a);
  CHECK(s.tick == 3 && s.tickbase == 3 && s.pressed == CTF_ATTACK && s.released == CTF_JUMP);
  CHECK(s.server_seed == 1156807721);
  s = observe(world, b);
  CHECK(s.tick == 3 && s.tickbase == 1 && !s.pressed && !s.released && s.last.buttons == CTF_DUCK);
  ctf_destroy(world);
}

static void reject_load(ctf_world *world, const uint8_t *src, size_t length) {
  uint8_t before[MAX_IMAGE];
  size_t n = save(world, before);
  uint32_t tick = ctf_tick(world);
  ctf_fault_v1 fault = {0};
  int rc = ctf_load(world, src, length, &fault);
  CHECK(rc != CTF_OK && fault.code == rc && fault.tick == tick && fault.detail[0]);
  check_image(world, before, n);
}

static void seal(uint8_t *bytes, size_t n) {
  put_le32(bytes + n - 4, snapshot_crc32(bytes, n - 4));
}

static void test_snapshots(void) {
  CHECK(snapshot_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926);
  ctf_world *world = create(3, 22), *copy = create(3, 99), *small = create(1, 0);
  ctf_ref a = join(world);
  ctf_ref b = join(world);
  join(world);
  CHECK(ctf_leave(world, b, NULL) == CTF_OK);
  ctf_cmd_v1 cmds[] = {{.actor = a, .number = 1, .buttons = CTF_ATTACK},
                       {.actor = a, .number = 5, .buttons = CTF_JUMP, .move = {-0.0f, -2}, .dx = -17}};
  CHECK(ctf_step(world, cmds, 2, NULL) == CTF_OK);
  uint8_t saved[MAX_IMAGE], bad[MAX_IMAGE] = {0};
  size_t n = save(world, saved), needed;
  CHECK(n == HEADER + 3 * SLOT + 4 && !memcmp(saved, "FSNP", 4));
  CHECK(ctf_save(world, bad, n - 1, &needed) == CTF_CAPACITY && needed == n && !bad[0]);
  reject_load(small, saved, n);
  reject_load(copy, NULL, 0);
  reject_load(copy, saved, 4);
  reject_load(copy, saved, n - 1);
  reject_load(copy, saved, n + 1);
  memcpy(bad, saved, n);
  bad[n - 1] ^= 1;
  reject_load(copy, bad, n);
  memcpy(bad, saved, n);
  bad[20] ^= 1;
  reject_load(copy, bad, n);

  /* Recompute the CRC to exercise structure checks, including the final slot. */
  const struct { size_t pos; uint32_t value; } changes[] = {
      {0, 0}, {4, 2}, {8, 0}, {12, 2}, {16, 0}, {HEADER, 0}, {HEADER + 4, 2},
      {HEADER + 8, 6}, {HEADER + 12, 0}, {HEADER + 20, 0x80000000},
      {HEADER + 24, 1}, {HEADER + 28, 2}, {HEADER + 32, 0}, {HEADER + 40, 0x7fc00000},
      {HEADER + 84, 0x100}, {HEADER + SLOT + 8, 1}, {HEADER + 2 * SLOT + 32, 1}};
  for (size_t i = 0; i < sizeof(changes) / sizeof(*changes); ++i) {
    memcpy(bad, saved, n);
    put_le32(bad + changes[i].pos, changes[i].value);
    seal(bad, n);
    reject_load(copy, bad, n);
  }
  CHECK(ctf_load(copy, saved, n, NULL) == CTF_OK);
  check_image(copy, saved, n);
  CHECK(ctf_leave(copy, b, NULL) == CTF_STALE);
  ctf_ref next = join(copy), original = join(world);
  CHECK(next.index == 1 && next.generation == 2 && original.index == 1 && original.generation == 2);
  ctf_cmd_v1 future[] = {{.actor = next, .number = 1, .buttons = CTF_RELOAD},
                         {.actor = a, .number = 6}, {.actor = a, .number = 7, .buttons = CTF_JUMP}};
  CHECK(ctf_step(world, future, 3, NULL) == CTF_OK && ctf_step(copy, future, 3, NULL) == CTF_OK);
  n = save(world, saved);
  check_image(copy, saved, n);
  ctf_snapshot_v1 s = observe(copy, a);
  CHECK(s.pressed == CTF_JUMP && s.released == CTF_JUMP && s.tickbase == 4);

  /* The last representable clock and generation may not wrap. */
  join(small);
  n = save(small, saved);
  put_le32(saved + 16, UINT32_MAX);
  put_le32(saved + HEADER, UINT32_MAX);
  put_le32(saved + HEADER + 28, UINT32_MAX);
  seal(saved, n);
  CHECK(ctf_load(small, saved, n, NULL) == CTF_OK);
  CHECK(ctf_step(small, NULL, 0, NULL) == CTF_CAPACITY);
  CHECK(ctf_leave(small, (ctf_ref){0, UINT32_MAX}, NULL) == CTF_CAPACITY);
  check_image(small, saved, n);
  ctf_destroy(small);
  ctf_destroy(copy);
  ctf_destroy(world);
}

int main(void) {
  test_clock();
  test_wire();
  test_slots();
  test_batches();
  test_snapshots();
  puts("core tests passed");
  return 0;
}
