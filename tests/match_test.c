#include "ctf/arena.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Diagnostic staging on the actual BSP, not an ordinary player route or an
   engine comparison. Only the test moves players directly between scenarios. */
#define CHECK(expr) do { \
  if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
    exit(EXIT_FAILURE); \
  } \
} while (0)

static int same(ft_vec a, ft_vec b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

static void check_status(int status, const ctf_fault_v1 *fault) {
  if (status != CTF_OK) {
    fprintf(stderr, "match error %d at tick %u: %s\n", status, fault->tick, fault->detail);
    exit(EXIT_FAILURE);
  }
}

static void step_seeded(ft_arena *a, uint32_t buttons, int32_t seed_base, int weapon) {
  ctf_cmd_v1 cmds[FT_PLAYERS] = {0};
  for (int i = 0; i < a->count; ++i) {
    ft_player *p = &a->players[i];
    cmds[i] = (ctf_cmd_v1){.actor = p->ref, .number = (int32_t)a->tick + 1, .client_tick = (int32_t)a->tick,
                          .angles = {p->pitch, p->yaw, 0}, .shared_seed = seed_base + i, .weapon = weapon};
  }
  cmds[0].buttons = buttons;
  ctf_fault_v1 fault = {0};
  uint32_t next = a->tick + 1;
  check_status(ft_arena_step(a, cmds, &fault), &fault);
  CHECK(a->tick == next && ctf_tick(a->commands) == next);
}
static void step(ft_arena *a, uint32_t buttons) {
  step_seeded(a, buttons, (int32_t)a->tick, 0);
}

static void advance(ft_arena *a, uint32_t end, uint32_t buttons) {
  CHECK(end >= a->tick && end - a->tick <= 5000);
  while (a->tick < end)
    step(a, buttons);
}

static void place(ft_player *p, ft_vec pos) { p->body = (ft_body){.pos = pos}; }

static void aim(ft_player *p, ft_vec target) {
  ft_vec eye = ft_eye(p);
  float dx = target.x - eye.x, dy = target.y - eye.y;
  p->yaw = atan2f(dy, dx) * 57.2957795f;
  p->pitch = atan2f(eye.z - target.z - 41, hypotf(dx, dy)) * 57.2957795f;
}

/* Check the first two enabled spawns of each team against entities, not
   baked coordinates. Save them to stage adjacent positions in one room. */
static void check_spawns(ft_arena *a, ft_vec positions[2][2]) {
  int found[2] = {0};
  for (size_t i = 0; i < ft_map_stats(a->map)->entities; ++i) {
    const ft_entity *e = ft_map_entity(a->map, i);
    const char *name = ft_get(e, "classname"), *disabled = ft_get(e, "StartDisabled");
    if (!name || strcmp(name, "info_player_teamspawn") || (disabled && strcmp(disabled, "0")))
      continue;
    const char *team = ft_get(e, "TeamNum");
    CHECK(team && (!strcmp(team, "2") || !strcmp(team, "3")));
    int side = *team - '2';
    if (found[side] == 2)
      continue;
    int index = 2 * found[side] + (side == 0); /* Local player is BLU in this roster. */
    ft_player *p = &a->players[index];
    CHECK(p->team == side + FT_RED && p->ref.index == (uint32_t)index && p->ref.generation == 1);
    ft_vec origin, angles;
    CHECK(ft_vec_parse(ft_get(e, "origin"), &origin) == CTF_OK);
    CHECK(ft_vec_parse(ft_get(e, "angles"), &angles) == CTF_OK);
    ft_vec pos = p->body.pos;
    CHECK(p->yaw == angles.y && pos.x == origin.x && pos.y == origin.y && pos.z <= origin.z);
    ft_hit floor = ft_trace(a->scene, pos, (ft_vec){pos.x, pos.y, pos.z - 2},
                            (ft_vec){-24, -24, 0}, (ft_vec){24, 24, 82}, FT_PLAYER_MASK);
    CHECK(p->body.ground && !floor.startsolid && floor.fraction < 1 && floor.normal.z >= .7f);
    positions[side][found[side]++] = pos;
  }
  CHECK(found[0] == 2 && found[1] == 2);
}

static void check_occlusion(ft_arena *a) {
  ft_player *p = a->players;
  CHECK(p->klass == 9 && p->reserve == 200 && ft_eye(p).z == p->body.pos.z + 68);
  ft_vec start = p->body.pos, far = p[2].body.pos;
  aim(p, far);
  step(a, CTF_ATTACK);
  CHECK(p[2].health == 125 && !p->hit_at);
  place(&p[2], p[1].body.pos);
  place(&p[1], far);
  place(&p[3], (ft_vec){(start.x + far.x) / 2, (start.y + far.y) / 2, start.z});
  advance(a, p->fire_at, CTF_ATTACK);
  CHECK(p[3].health == 110 && p[1].health == 125 && p->hit_at == a->tick);
  /* The floor must stop a shot even with an enemy staged directly below it. */
  advance(a, p->fire_at - 1, 0);
  place(&p[1], (ft_vec){start.x, start.y, start.z - 128});
  p->pitch = 90;
  step(a, CTF_ATTACK);
  CHECK(p->shot_at == a->tick && p->hit_at != a->tick && p[1].health == 125);
  CHECK(p->shot_end.z < ft_eye(p).z && p->shot_end.z > start.z - 46);
}

static void check_rejection(ft_arena *a) {
  ctf_cmd_v1 cmds[2] = {{.actor = a->players[0].ref, .number = 1, .buttons = CTF_ATTACK},
                        {.actor = a->players[1].ref, .number = 1}};
  cmds[1].actor.generation++;
  CHECK(ft_arena_step(a, cmds, NULL) == CTF_STALE);
  cmds[1].actor = a->players[1].ref;
  cmds[1].move[1] = NAN;
  CHECK(ft_arena_step(a, cmds, NULL) == CTF_INVALID);
  cmds[1].move[1] = 0;
  cmds[1].angles[0] = 10000;
  CHECK(ft_arena_step(a, cmds, NULL) == CTF_INVALID);
  cmds[1].angles[0] = 0;
  cmds[1].weapon = 4;
  CHECK(ft_arena_step(a, cmds, NULL) == CTF_INVALID);
  cmds[1].weapon = FT_MELEE;
  cmds[1].subtype = 1;
  CHECK(ft_arena_step(a, cmds, NULL) == CTF_INVALID);
  CHECK(!a->tick && !ctf_tick(a->commands) && a->players[0].clip == 12);
}

static void check_pistol_and_drop(ft_arena *a, ft_vec positions[2][2]) {
  ft_player *p = &a->players[0], *victim = &a->players[1];
  ft_flag *flag = &a->flags[0];
  CHECK(p->klass == 1 && p->reserve == 36 && ft_eye(p).z == p->body.pos.z + 65);
  CHECK(same(p->body.pos, positions[0][0]) && same(victim->body.pos, positions[1][0]));
  CHECK(!p->hit_at && !p->shot_at && !victim->hurt_at);
  place(victim, flag->home);
  step(a, CTF_DUCK);
  CHECK(flag->carrier == 1 && !flag->return_at && ft_eye(p).z < p->body.pos.z + 65);
  place(victim, positions[0][1]);
  step(a, 0);
  aim(p, victim->body.pos);
  step(a, CTF_ATTACK);
  CHECK(victim->health == 110 && p->clip == 11 && p->reserve == 36);
  CHECK(p->shot_at == a->tick && p->hit_at == a->tick && victim->hurt_at == a->tick);
  CHECK(p->fire_at == a->tick + 10);
  advance(a, p->fire_at - 1, CTF_ATTACK);
  CHECK(victim->health == 110 && p->clip == 11);
  step(a, CTF_ATTACK);
  CHECK(victim->health == 95 && p->clip == 10);
  step(a, CTF_RELOAD);
  CHECK(p->reload_at == a->tick + 34);
  advance(a, p->reload_at - 1, CTF_ATTACK);
  CHECK(p->clip == 10 && p->reserve == 36 && victim->health == 95);
  step(a, 0);
  CHECK(!p->reload_at && p->clip == 12 && p->reserve == 34);
  advance(a, a->tick + 61, CTF_ATTACK); /* Seven more shots including the first frame. */
  CHECK(!victim->health && victim->respawn_at > a->tick && victim->deaths == 1 && p->kills == 1);
  CHECK(flag->carrier == -1 && flag->return_ticks == 4000 && flag->return_at == a->tick + 4000);
  CHECK(same(flag->pos, victim->body.pos) && a->message[0] && a->message_until > a->tick);
  advance(a, a->tick + 50, CTF_ATTACK);
  CHECK(p->clip == 0 && p->reload_at == a->tick + 34);
  advance(a, p->reload_at, 0);
  CHECK(!p->reload_at && p->clip == 12 && p->reserve == 22);
  advance(a, victim->respawn_at, 0);
  CHECK(victim->health == 125 && victim->clip == 12 && victim->reserve == 200 && victim->deaths == 1);
  CHECK(!victim->respawn_at && !victim->hurt_at && same(victim->body.pos, positions[1][1]));
  CHECK(!a->message_until && !a->message[0]);
  advance(a, flag->return_at - 1, 0);
  CHECK(flag->return_at && !same(flag->pos, flag->home));
  step(a, 0);
  CHECK(!flag->return_at && flag->carrier == -1 && same(flag->pos, flag->home));
}

static void check_pickups(ft_arena *a) {
  ft_player *p = a->players;
  ft_vec start = p->body.pos;
  CHECK(a->pickup_count == 12);
  for (int ammo = 0; ammo <= 1; ++ammo) {
    ft_pickup *item = NULL;
    for (int i = 0; i < a->pickup_count; ++i)
      if (a->pickups[i].ammo == ammo && a->pickups[i].fraction == .5f)
        item = &a->pickups[i];
    CHECK(item && !item->ready_at);
    p->health = 125;
    p->reserve = 36;
    int *value = ammo ? &p->reserve : &p->health;
    *value = 1;
    place(p, item->pos);
    step(a, 0);
    CHECK(*value > 1 && item->ready_at > a->tick);
    int recovered = *value;
    step(a, 0);
    CHECK(*value == recovered);
    place(p, start);
    advance(a, item->ready_at, 0);
    CHECK(!item->ready_at);
  }
}

static void check_round(ft_arena *a, ft_vec initial) {
  ft_player *p = a->players;
  ft_flag *own = &a->flags[0], *enemy = &a->flags[1];
  CHECK(a->round == 1 && !a->winner && a->limit == 3);
  for (int capture = 1; capture <= 3; ++capture) {
    place(p, enemy->home);
    step(a, 0);
    CHECK(enemy->carrier == 0 && same(enemy->pos, p->body.pos));
    /* Feet outside, hull overlapping the real capture brush. */
    place(p, (ft_vec){own->zone_min.x - 12, (own->zone_min.y + own->zone_max.y) / 2, own->zone_min.z + 16});
    step(a, 0);
    CHECK(enemy->carrier == -1 && !enemy->return_at && same(enemy->pos, enemy->home));
    step(a, 0);
    CHECK(a->score[0] == capture && !a->score[1] && p->captures == capture);
  }
  CHECK(a->winner == FT_RED && a->reset_at > a->tick);
  advance(a, a->reset_at - 1, CTF_ATTACK);
  CHECK(a->winner == FT_RED && a->score[0] == 3);
  step(a, 0);
  CHECK(a->round == 2 && !a->winner && !a->score[0] && !a->score[1] && !a->reset_at);
  CHECK(same(p->body.pos, initial) && p->health == 125 && p->clip == 12 && p->reserve == 36);
  CHECK(!p->captures && !p->kills && !p->shot_at && !p->hit_at && !a->players[1].deaths);
}


/* The server seed, not the client-supplied shared_seed, drives spread. */
static ft_vec second_shot_end(ft_map *map, int32_t seed_base) {
  ft_arena a;
  ctf_fault_v1 fault = {0};
  check_status(ft_arena_init(&a, map, 2, FT_RED, 1, &fault), &fault);
  ft_player *p = a.players, *victim = &a.players[1];
  place(victim, (ft_vec){p->body.pos.x + 200, p->body.pos.y, p->body.pos.z});
  aim(p, victim->body.pos);
  step_seeded(&a, CTF_ATTACK, seed_base, 0);
  CHECK(p->shot_at == a.tick);
  advance(&a, p->fire_at, 0);
  step_seeded(&a, CTF_ATTACK, seed_base + 977, 0);
  CHECK(p->shot_end.x != 0 || p->shot_end.y != 0);
  ft_vec end = p->shot_end;
  ft_arena_destroy(&a);
  return end;
}

static void check_seed_independence(ft_map *map) {
  ft_vec first = second_shot_end(map, 1111);
  ft_vec second = second_shot_end(map, -987654);
  CHECK(same(first, second));
}

static void check_switch(ft_map *map) {
  ft_arena a;
  ctf_fault_v1 fault = {0};
  check_status(ft_arena_init(&a, map, 2, FT_RED, 1, &fault), &fault);
  ft_player *p = a.players, *victim = &a.players[1];
  place(victim, (ft_vec){p->body.pos.x + 200, p->body.pos.y, p->body.pos.z});
  aim(p, victim->body.pos);
  step(&a, CTF_ATTACK);
  CHECK(p->clip == 11 && p->reserve == 36);
  step(&a, CTF_RELOAD);
  CHECK(p->reload_at == a.tick + 34);
  /* Switching away mid-reload transfers nothing and cancels the reload. */
  step_seeded(&a, 0, 0, FT_MELEE);
  CHECK(p->weapon == FT_MELEE && !p->reload_at && p->clip == 11 && p->reserve == 36);
  CHECK(p->deploy_at == a.tick + 34);
  /* Repeating the active slot leaves the original deploy deadline unchanged. */
  uint32_t deploy = p->deploy_at;
  advance(&a, a.tick + 10, 0);
  step_seeded(&a, 0, 0, FT_MELEE);
  CHECK(p->deploy_at == deploy && p->weapon == FT_MELEE);
  /* Attacks are not resolved while the deploy is still pending. */
  uint32_t prior_shot = p->shot_at;
  step_seeded(&a, CTF_ATTACK, 0, FT_PISTOL);
  CHECK(p->weapon == FT_PISTOL && p->deploy_at > a.tick && p->clip == 11 && p->shot_at == prior_shot);
  advance(&a, a.tick + 40, 0);
  CHECK(p->clip == 11 && p->reserve == 36 && victim->health == 125);
  ft_arena_destroy(&a);
}

static void check_melee(ft_map *map) {
  ft_arena a;
  ctf_fault_v1 fault = {0};
  check_status(ft_arena_init(&a, map, 2, FT_RED, 1, &fault), &fault);
  ft_player *p = a.players, *victim = &a.players[1];
  ft_vec base = {p->body.pos.x + 60, p->body.pos.y, p->body.pos.z};
  ft_vec far = {p->body.pos.x + 800, p->body.pos.y, p->body.pos.z};
  place(victim, base);
  aim(p, victim->body.pos);
  step_seeded(&a, 0, 0, FT_MELEE);
  CHECK(p->weapon == FT_MELEE && p->deploy_at == a.tick + 34);
  /* No swing before the deploy deadline. */
  advance(&a, p->deploy_at - 1, CTF_ATTACK);
  CHECK(!p->swing_at && !p->smack_at && victim->health == 125);
  step(&a, CTF_ATTACK);
  uint32_t swing = a.tick;
  CHECK(p->swing_at == swing && p->smack_at == swing + 14 && p->melee_at == swing + 34);
  advance(&a, swing + 13, 0);
  CHECK(victim->health == 125 && !p->hit_at);
  step(&a, 0);
  CHECK(a.tick == swing + 14 && victim->health == 90 && p->hit_at == a.tick);
  /* Cadence blocks an immediate second swing even with attack held. */
  step(&a, CTF_ATTACK);
  CHECK(p->swing_at == swing);
  advance(&a, swing + 34, CTF_ATTACK);
  CHECK(p->swing_at > swing);
  uint32_t second = p->swing_at;
  CHECK(p->smack_at == second + 14);
  /* Moving the target away before contact misses. */
  place(victim, far);
  advance(&a, second + 14, 0);
  CHECK(victim->health == 90 && p->hit_at != a.tick);
  /* Holstering cancels the pending impact. */
  advance(&a, p->melee_at, 0);
  victim->health = 125;
  place(victim, base);
  aim(p, victim->body.pos);
  step(&a, CTF_ATTACK);
  uint32_t third = p->swing_at;
  CHECK(third == a.tick && p->smack_at > a.tick);
  step_seeded(&a, 0, 0, FT_PISTOL);
  CHECK(p->weapon == FT_PISTOL && !p->smack_at && !p->swing_at);
  advance(&a, third + 15, 0);
  CHECK(victim->health == 125);
  ft_arena_destroy(&a);

  /* Engineer wrench: 65 damage, 54 tick cadence. */
  check_status(ft_arena_init(&a, map, 2, FT_BLUE, 9, &fault), &fault);
  p = a.players;
  victim = &a.players[1];
  place(victim, (ft_vec){p->body.pos.x + 60, p->body.pos.y, p->body.pos.z});
  aim(p, victim->body.pos);
  step_seeded(&a, 0, 0, FT_MELEE);
  advance(&a, p->deploy_at, 0);
  step(&a, CTF_ATTACK);
  CHECK(p->smack_at == a.tick + 14 && p->melee_at == a.tick + 54);
  advance(&a, p->smack_at, 0);
  CHECK(victim->health == 60);
  ft_arena_destroy(&a);
}


/* Off-axis victim: outside the radius-0 line but inside the 18-unit expanded
   hull, so only the fallback trace can connect. */
static void check_melee_offaxis(ft_map *map) {
  ft_arena a;
  ctf_fault_v1 fault = {0};
  check_status(ft_arena_init(&a, map, 3, FT_RED, 1, &fault), &fault);
  ft_player *p = a.players, *victim = &a.players[1], *ally = &a.players[2];
  CHECK(p->team != victim->team && p->team == ally->team);
  ft_vec base = {p->body.pos.x + 60, p->body.pos.y + 32, p->body.pos.z};
  place(ally, (ft_vec){p->body.pos.x - 400, p->body.pos.y, p->body.pos.z});
  place(victim, base);
  p->pitch = p->yaw = 0;
  step_seeded(&a, 0, 0, FT_MELEE);
  advance(&a, p->deploy_at, 0);
  step(&a, CTF_ATTACK);
  CHECK(p->smack_at == a.tick + 14);
  advance(&a, p->smack_at - 1, 0);
  CHECK(victim->health == 125);
  step(&a, 0);
  CHECK(victim->health == 90 && p->hit_at == a.tick);
  ft_arena_destroy(&a);

  /* A live friendly on the path blocks the swing without taking damage. */
  check_status(ft_arena_init(&a, map, 3, FT_RED, 1, &fault), &fault);
  p = a.players;
  victim = &a.players[1];
  ally = &a.players[2];
  place(victim, (ft_vec){p->body.pos.x + 60, p->body.pos.y + 32, p->body.pos.z});
  place(ally, (ft_vec){p->body.pos.x + 40, p->body.pos.y, p->body.pos.z});
  p->pitch = p->yaw = 0;
  step_seeded(&a, 0, 0, FT_MELEE);
  advance(&a, p->deploy_at, 0);
  step(&a, CTF_ATTACK);
  advance(&a, p->smack_at, 0);
  CHECK(victim->health == 125 && ally->health == 125 && p->hit_at != a.tick);
  ft_arena_destroy(&a);
}

static void check_rejoin(ft_map *map) {
  ft_arena a;
  ctf_fault_v1 fault = {0};
  check_status(ft_arena_init(&a, map, 2, FT_RED, 1, &fault), &fault);
  ft_player *p = a.players;
  ft_flag *flag = &a.flags[1];
  place(p, flag->home);
  step(&a, 0);
  CHECK(flag->carrier == 0);
  uint32_t tick = a.tick;
  ctf_ref old = p->ref;
  CHECK(ft_arena_rejoin(&a, old, 7, &fault) == CTF_INVALID);
  CHECK(ft_arena_rejoin(&a, old, 9, &fault) == CTF_OK);
  CHECK(a.tick == tick);
  CHECK(p->ref.index == old.index && p->ref.generation == old.generation + 1);
  CHECK(p->klass == 9 && !p->health && p->deaths == 1 && p->respawn_at == tick + 334);
  CHECK(flag->carrier == -1 && flag->return_at == a.tick + flag->return_ticks);
  CHECK(same(flag->pos, p->body.pos) && a.message[0]);
  /* The old handle is stale and must not step or rejoin again. */
  ctf_cmd_v1 stale = {.actor = old, .number = (int32_t)a.tick + 1, .client_tick = (int32_t)a.tick};
  ctf_cmd_v1 pair[2] = {stale, {.actor = a.players[1].ref, .number = (int32_t)a.tick + 1}};
  CHECK(ft_arena_step(&a, pair, &fault) == CTF_STALE);
  CHECK(ft_arena_rejoin(&a, old, 1, &fault) == CTF_STALE);
  /* No free instant heal: still dead shortly before the deadline. */
  advance(&a, p->respawn_at - 1, 0);
  CHECK(!p->health);
  step(&a, 0);
  CHECK(p->health == 125 && p->klass == 9 && p->reserve == 200 && p->weapon == FT_PISTOL);
  CHECK(p->kills == 0 && p->deaths == 1);
  ft_arena_destroy(&a);
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s TF_DIRECTORY\n", argv[0]);
    return 2;
  }
  ft_map *map = NULL;
  ft_arena a;
  ctf_fault_v1 fault = {0};
  ft_vec positions[2][2];
  check_status(ft_map_open(argv[1], "ctf_2fort", &map, &fault), &fault);
  CHECK(ft_arena_init(&a, map, FT_PLAYERS + 1, FT_RED, 1, &fault) == CTF_INVALID);
  CHECK(!a.commands && !a.scene);
  check_status(ft_arena_init(&a, map, 4, FT_BLUE, 9, &fault), &fault);
  check_spawns(&a, positions);
  check_occlusion(&a);
  ft_arena_destroy(&a);
  check_status(ft_arena_init(&a, map, 2, FT_RED, 1, &fault), &fault);
  check_rejection(&a);
  check_pistol_and_drop(&a, positions);
  check_pickups(&a);
  check_round(&a, positions[0][0]);
  ft_arena_destroy(&a);
  check_seed_independence(map);
  check_switch(map);
  check_melee(map);
  check_melee_offaxis(map);
  check_rejoin(map);
  ft_map_close(map);
  puts("ctf_2fort: staged practice checks passed (not player acceptance)");
  return 0;
}
