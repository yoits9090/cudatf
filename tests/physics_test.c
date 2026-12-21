#include "ctf/arena.h"
#include "../src/sim/match.h"

#include <math.h>
#include <stdio.h>

#define CHECK(condition)                                                                                     \
  do {                                                                                                       \
    if (!(condition)) {                                                                                      \
      fprintf(stderr, "physics_test:%d: failed: %s\n", __LINE__, #condition);                                 \
      return 0;                                                                                              \
    }                                                                                                        \
  } while (0)

static const ft_vec mins = {-24, -24, 0}, maxs = {24, 24, 82}, point = {0};
static const ft_vec spawn = {1888, 1368, 276};
static const float epsilon = 1.0f / 32;

static int equal(ft_vec a, ft_vec b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

static int same_hit(ft_hit a, ft_hit b) {
  return a.fraction == b.fraction && a.left_solid == b.left_solid && equal(a.end, b.end) &&
         equal(a.normal, b.normal) && a.startsolid == b.startsolid && a.allsolid == b.allsolid &&
         a.brush == b.brush && a.contents == b.contents;
}

static int wall_rays(const ft_collision *scene) {
  ft_vec east = {2400, spawn.y, spawn.z};
  ft_hit ray = ft_trace(scene, spawn, east, point, point, FT_PLAYER_MASK);
  CHECK(!ray.startsolid && ray.normal.x == -1 && ray.end.x == 1984 - epsilon);
  ft_vec lo = {-0.00025f, -0.00025f, -0.00025f}, hi = {0.00025f, 0.00025f, 0.00025f};
  CHECK(same_hit(ray, ft_trace(scene, spawn, east, lo, hi, FT_PLAYER_MASK)));

  /* Both offset hulls trace the shifted point, but report the caller's origin. */
  ft_vec a = spawn, b = east, offset = {1, 0, 0};
  a.x += 1;
  b.x += 1;
  ft_hit shifted = ft_trace(scene, a, b, point, point, FT_PLAYER_MASK);
  CHECK(shifted.fraction < ray.fraction && shifted.end.x == ray.end.x);
  shifted.end.x -= 1;
  CHECK(same_hit(shifted, ft_trace(scene, spawn, east, offset, offset, FT_PLAYER_MASK)));
  lo.x += 1;
  hi.x += 1;
  CHECK(same_hit(shifted, ft_trace(scene, spawn, east, lo, hi, FT_PLAYER_MASK)));

  lo = (ft_vec){-0.01f, -0.01f, -0.01f};
  hi = (ft_vec){0.01f, 0.01f, 0.01f};
  ft_hit box = ft_trace(scene, spawn, east, lo, hi, FT_PLAYER_MASK);
  CHECK(!box.startsolid && box.brush == ray.brush && box.normal.x == -1 && box.fraction < ray.fraction);
  return 1;
}

static int traces(const ft_collision *scene, ft_vec *ground) {
  ft_vec down = {1888, 1368, 20};
  ft_hit floor = ft_trace(scene, spawn, down, mins, maxs, FT_PLAYER_MASK);
  CHECK(!floor.startsolid && !floor.allsolid && floor.fraction > 0 && floor.fraction < 1);
  CHECK(floor.normal.z == 1 && floor.end.z == 256 + epsilon && floor.brush >= 0);
  CHECK((floor.contents & FT_PLAYER_MASK) != 0);
  *ground = floor.end;
  ft_hit miss = ft_trace(scene, spawn, down, mins, maxs, 0);
  CHECK(miss.fraction == 1 && miss.brush == -1 && equal(miss.end, down));
  ft_vec up = {1888, 1368, 512};
  ft_hit ceiling = ft_trace(scene, *ground, up, mins, maxs, FT_PLAYER_MASK);
  CHECK(ceiling.normal.z == -1 && ceiling.end.z == 436 - 82 - epsilon);

  ft_vec east = {2400, 1368, ground->z};
  ft_hit wall = ft_trace(scene, *ground, east, mins, maxs, FT_PLAYER_MASK);
  CHECK(!wall.startsolid && wall.normal.x == -1 && wall.end.x == 1984 - 24 - epsilon);
  ft_vec inside = {1964, 1368, ground->z};
  ft_hit stuck = ft_trace(scene, inside, inside, mins, maxs, FT_PLAYER_MASK);
  CHECK(stuck.startsolid && stuck.allsolid && stuck.fraction == 0 && stuck.left_solid == 1);
  ft_hit exit = ft_trace(scene, inside, *ground, mins, maxs, FT_PLAYER_MASK);
  CHECK(exit.startsolid && !exit.allsolid && exit.fraction == 1 && equal(exit.end, *ground));
  CHECK(exit.left_solid == (4 - epsilon) / 76 && exit.brush == wall.brush);
  /* A parallel sweep one float outside the wall must not stick. */
  ft_vec a = {nextafterf(1960, 0), ground->y, ground->z}, b = a;
  b.y += 8;
  ft_hit parallel = ft_trace(scene, a, b, mins, maxs, FT_PLAYER_MASK);
  CHECK(!parallel.startsolid && parallel.fraction == 1);
  a.x = b.x = nextafterf(1960, 2000);
  CHECK(ft_trace(scene, b, a, mins, maxs, FT_PLAYER_MASK).allsolid);

  /* A translated func_brush, an open door and the capture trigger. */
  ft_vec sign = {1160, 1648.5f, 458}, door = {-912, -1440, 320}, zone = {-500, 3366, -98};
  CHECK(ft_trace(scene, sign, sign, point, point, FT_PLAYER_MASK).allsolid);
  CHECK(!ft_trace(scene, door, door, point, point, FT_PLAYER_MASK).startsolid);
  CHECK(!ft_trace(scene, zone, zone, point, point, FT_PLAYER_MASK).startsolid);

  /* Player clip above the bridge does not stop a shot. */
  ft_vec top = {100, 0, 512}, bottom = {100, 0, -500};
  ft_hit player = ft_trace(scene, top, bottom, mins, maxs, FT_PLAYER_MASK);
  ft_hit shot = ft_trace(scene, top, bottom, mins, maxs, FT_SHOT_MASK);
  CHECK(player.end.z == 183 + epsilon && shot.end.z == 12 + epsilon);
  /* Reconstructing this endpoint as start + delta rounds it onto the bridge. */
  ft_vec above = {100, 0, nextafterf(12, 13)};
  ft_hit short_shot = ft_trace(scene, top, above, mins, maxs, FT_SHOT_MASK);
  CHECK(short_shot.fraction == 1 && equal(short_shot.end, above));
  /* The river bed is a displacement, not the backing brush. */
  top.x = bottom.x = -400;
  ft_hit bed = ft_trace(scene, top, bottom, mins, maxs, FT_PLAYER_MASK);
  shot = ft_trace(scene, top, bottom, point, point, FT_SHOT_MASK);
  CHECK(bed.brush == -1 && !bed.startsolid && bed.normal.z > 0.95f && bed.end.z > -295 && bed.end.z < -294);
  CHECK(shot.brush == -1 && shot.normal.z > 0.95f && shot.end.z > -297 && shot.end.z < bed.end.z);
  top.y = bottom.y = -0.0f;
  ft_hit signed_zero = ft_trace(scene, top, bottom, point, point, FT_SHOT_MASK);
  CHECK(same_hit(shot, signed_zero) && signbit(signed_zero.end.y));
  return 1;
}

static int jumping(const ft_collision *scene, ft_vec ground) {
  ft_body body = {.pos = spawn};
  ctf_cmd_v1 cmd = {0};
  for (int i = 0; i < 20; ++i)
    ft_move(scene, &body, &cmd, 0, 400, 1);
  CHECK(body.ground && equal(body.pos, ground));
  cmd.buttons = CTF_JUMP;
  ft_move(scene, &body, &cmd, CTF_JUMP, 400, 1);
  CHECK(!body.ground && !body.air_jump && body.vel.z == 289 - 800 * CTF_DT);
  for (int i = 1; i < 24; ++i)
    ft_move(scene, &body, &cmd, 0, 400, 1);
  CHECK(!body.air_jump && body.pos.z > ground.z + 51 && body.pos.z < ground.z + 53);
  ft_body scout = body;
  for (int i = 0; i < 40; ++i)
    ft_move(scene, &body, &cmd, 0, 400, 1);
  CHECK(body.ground && equal(body.pos, ground) && body.vel.z == 0);

  cmd.buttons = 0;
  ft_move(scene, &scout, &cmd, 0, 400, 1);
  ft_body engineer = scout;
  cmd.buttons = CTF_JUMP;
  cmd.move[1] = 100;
  ft_move(scene, &engineer, &cmd, CTF_JUMP, 300, 0);
  ft_move(scene, &scout, &cmd, CTF_JUMP, 400, 1);
  CHECK(!engineer.air_jump && engineer.vel.z < 0 && engineer.vel.y == -15);
  CHECK(scout.air_jump && scout.vel.z > 250 && scout.vel.y == -100);
  float z = scout.vel.z;
  ft_move(scene, &scout, &cmd, CTF_JUMP, 400, 1);
  CHECK(scout.vel.z < z);
  for (int i = 0; i < 80; ++i)
    ft_move(scene, &scout, &cmd, 0, 400, 1);
  CHECK(scout.ground && !scout.air_jump);
  return 1;
}

static int walking(const ft_collision *scene, ft_vec ground) {
  ft_body a = {.pos = ground, .ground = 1}, b = a;
  ft_nearby nearby = {0};
  ctf_cmd_v1 cmd = {.angles = {50, 0, 0}, .move = {450}};
  for (int i = 0; i < 40; ++i) {
    ft_move(scene, &a, &cmd, 0, 300, 0);
    ft_move_cached(scene, &b, &cmd, 0, 300, 0, &nearby);
    CHECK(equal(a.pos, b.pos) && equal(a.vel, b.vel) && a.ground && b.ground);
    if (i == 0)
      CHECK(a.vel.x == 45 && a.vel.y == 0);
  }
  CHECK(a.pos.x == 1960 - epsilon && a.vel.x == 0);
  cmd.angles[1] = 45;
  for (int i = 0; i < 12; ++i)
    ft_move(scene, &a, &cmd, 0, 300, 0);
  CHECK(a.pos.x < 1960 && a.pos.y > ground.y + 10 && a.vel.y > 0);

  cmd = (ctf_cmd_v1){0};
  b = (ft_body){.pos = ground, .vel = {0, -50, 0}, .ground = 1};
  ft_move(scene, &b, &cmd, 0, 300, 0);
  CHECK(b.vel.y == -44); /* 4 * stopspeed * dt */

  cmd = (ctf_cmd_v1){.buttons = CTF_DUCK};
  b = (ft_body){.pos = ground, .ground = 1};
  ft_move(scene, &b, &cmd, CTF_DUCK, 300, 0);
  CHECK(b.duck);
  b.pos.z = 360; /* The ceiling at 436 clears only the 62-unit hull. */
  b.ground = 0;
  cmd.buttons = 0;
  ft_move(scene, &b, &cmd, 0, 300, 0);
  CHECK(b.duck && b.vel.z < 0);
  for (int i = 0; i < 12; ++i)
    ft_move(scene, &b, &cmd, 0, 300, 0);
  CHECK(!b.duck);

  ft_vec start = {-704, 896, 128}, end = {-704, 896, -256};
  ft_hit floor = ft_trace(scene, start, end, mins, maxs, FT_PLAYER_MASK);
  a = (ft_body){.pos = floor.end, .ground = 1};
  cmd.move[0] = 300;
  b = a;
  for (int i = 0; i < 5; ++i) {
    ft_move(scene, &a, &cmd, 0, 300, 0);
    ft_move_cached(scene, &b, &cmd, 0, 300, 0, &nearby);
    CHECK(equal(a.pos, b.pos) && equal(a.vel, b.vel) && a.ground == b.ground);
  }
  CHECK(a.ground && a.pos.x > -696 && a.pos.z > floor.end.z + 7 && a.pos.z < floor.end.z + 9);
  return 1;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s TF_DIRECTORY\n", argv[0]);
    return 2;
  }
  ft_map *map = NULL;
  ft_collision *scene = NULL;
  ctf_fault_v1 fault = {0};
  if (ft_map_open(argv[1], "ctf_2fort", &map, &fault) || ft_collision_create(map, &scene, &fault)) {
    fprintf(stderr, "ctf_2fort: %s\n", fault.detail);
    ft_map_close(map);
    return 1;
  }
  ft_vec ground;
  int ok = traces(scene, &ground) && wall_rays(scene) && jumping(scene, ground) && walking(scene, ground);
  ft_collision_free(scene);
  ft_map_close(map);
  if (ok)
    printf("ctf_2fort: ground z=%.5f; brush, displacement, wall, jump, duck and step checks passed\n", ground.z);
  return !ok;
}
