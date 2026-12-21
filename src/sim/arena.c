#include "match.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(ctf_fault_v1 *fault, int code, uint32_t tick, ctf_ref actor, const char *reason) {
  if (fault) {
    *fault = (ctf_fault_v1){.code = code, .tick = tick, .actor = actor};
    snprintf(fault->detail, sizeof fault->detail, "Practice: %s", reason);
  }
  return code;
}

static int team_of(const ft_entity *e) {
  const char *team = ft_get(e, "TeamNum");
  if (team && !strcmp(team, "2"))
    return FT_RED;
  return team && !strcmp(team, "3") ? FT_BLUE : 0;
}

static int enabled(const ft_entity *e) {
  const char *disabled = ft_get(e, "StartDisabled");
  return !disabled || !strcmp(disabled, "0");
}

static int load_flag(const ft_entity *e, ft_flag *flag) {
  const char *mode = ft_get(e, "GameType"), *time = ft_get(e, "ReturnTime"), *origin = ft_get(e, "origin");
  if ((mode && strcmp(mode, "0")) || !time || !origin || ft_vec_parse(origin, &flag->home) != CTF_OK)
    return 0;
  char *end;
  float seconds = strtof(time, &end);
  flag->return_ticks = delay_ticks(seconds);
  return !*end && flag->return_ticks != 0;
}

static int load_zone(ft_map *map, const ft_entity *e, ft_flag *flag) {
  const char *model = ft_get(e, "model"), *pos = ft_get(e, "origin"), *rot = ft_get(e, "angles");
  ft_vec origin = {0}, rotation = {0}, lo, hi;
  if (!model || model[0] != '*' || model[1] < '0' || model[1] > '9' ||
      (pos && ft_vec_parse(pos, &origin) != CTF_OK) ||
      (rot && (ft_vec_parse(rot, &rotation) != CTF_OK || dot(rotation, rotation) != 0)))
    return 0;
  char *end;
  unsigned long id = strtoul(model + 1, &end, 10);
  if (*end || !id || id > UINT_MAX || ft_model_bounds(map, (unsigned)id, &lo, &hi) != CTF_OK)
    return 0;
  flag->zone_min = lo = add(lo, origin);
  flag->zone_max = hi = add(hi, origin);
  return finite_vec(lo) && finite_vec(hi) && lo.x < hi.x && lo.y < hi.y && lo.z < hi.z;
}

static int load_entities(ft_arena *a, ctf_fault_v1 *fault) {
  static const struct {
    const char *name;
    int ammo;
    float fraction;
  } items[] = {
      {"item_healthkit_small", 0, .2f}, {"item_healthkit_medium", 0, .5f}, {"item_healthkit_full", 0, 1},
      {"item_ammopack_small", 1, .2f},  {"item_ammopack_medium", 1, .5f},  {"item_ammopack_full", 1, 1},
  };
  int flags[2] = {0}, zones[2] = {0};
  size_t count = ft_map_stats(a->map)->entities;
  for (size_t i = 0; i < count; ++i) {
    const ft_entity *e = ft_map_entity(a->map, i);
    const char *name = ft_get(e, "classname");
    if (!name || !enabled(e))
      continue;
    int slot = team_of(e) - FT_RED;
    if (!strcmp(name, "item_teamflag")) {
      if (slot < 0 || flags[slot] || !load_flag(e, &a->flags[slot]))
        return fail(fault, CTF_UNSUPPORTED, 0, (ctf_ref){0}, "invalid or duplicate CTF flag");
      flags[slot] = 1;
    } else if (!strcmp(name, "func_capturezone")) {
      if (slot < 0 || zones[slot] || !load_zone(a->map, e, &a->flags[slot]))
        return fail(fault, CTF_UNSUPPORTED, 0, (ctf_ref){0}, "invalid or duplicate capture brush");
      zones[slot] = 1;
    } else {
      for (size_t j = 0; j < sizeof items / sizeof items[0]; ++j) {
        if (strcmp(name, items[j].name))
          continue;
        if (a->pickup_count == FT_PICKUPS)
          return fail(fault, CTF_CAPACITY, 0, (ctf_ref){0}, "too many pickups");
        const char *origin = ft_get(e, "origin");
        ft_pickup *item = &a->pickups[a->pickup_count++];
        if (!origin || ft_vec_parse(origin, &item->pos) != CTF_OK)
          return fail(fault, CTF_UNSUPPORTED, 0, (ctf_ref){0}, "missing pickup position");
        item->ammo = items[j].ammo;
        item->fraction = items[j].fraction;
        break;
      }
    }
  }
  if (!flags[0] || !flags[1] || !zones[0] || !zones[1])
    return fail(fault, CTF_UNSUPPORTED, 0, (ctf_ref){0}, "both teams need enabled flags and capture brushes");
  return CTF_OK;
}

typedef struct { ft_vec pos; float yaw; } spawn_point;
struct ft_spawns { size_t count[2]; spawn_point points[]; };

/* Retain original entity order. The map and collision scene are immutable
   across resets, so only the spawn ordinal depends on this match. */
static int plan_spawns(ft_arena *a, ctf_fault_v1 *fault) {
  size_t count = ft_map_stats(a->map)->entities, capacity = 0;
  for (size_t i = 0; i < count; ++i) {
    const char *name = ft_get(ft_map_entity(a->map, i), "classname");
    if (name && !strcmp(name, "info_player_teamspawn")) ++capacity;
  }
  a->spawns = calloc(1, sizeof(*a->spawns) + capacity * sizeof(spawn_point));
  if (!a->spawns) return fail(fault, CTF_CAPACITY, 0, (ctf_ref){0}, "cannot allocate spawn plan");
  size_t used = 0;
  for (int team = FT_RED; team <= FT_BLUE; ++team) {
    for (size_t i = 0; i < count; ++i) {
      const ft_entity *e = ft_map_entity(a->map, i);
      const char *name = ft_get(e, "classname");
      if (!name || strcmp(name, "info_player_teamspawn") || team_of(e) != team || !enabled(e)) continue;
      const char *pos = ft_get(e, "origin"), *rot = ft_get(e, "angles");
      ft_vec origin, angles;
      if (!pos || !rot || ft_vec_parse(pos, &origin) != CTF_OK || ft_vec_parse(rot, &angles) != CTF_OK ||
          fabsf(angles.y) > 3600) continue;
      ft_vec down = sub(origin, (ft_vec){0, 0, 256});
      ft_hit hit = ft_trace(a->scene, origin, down, hull_min(), hull_max(0), FT_PLAYER_MASK);
      if (hit.startsolid || hit.allsolid || hit.fraction >= 1 || hit.normal.z < .7f || !finite_vec(hit.end)) continue;
      a->spawns->points[used++] = (spawn_point){hit.end, angles.y};
      ++a->spawns->count[team - FT_RED];
    }
  }
  return CTF_OK;
}

static int spawn(ft_arena *a, ft_player *p, ctf_fault_v1 *fault) {
  size_t ordinal = 0, count = a->spawns->count[p->team - FT_RED];
  if (!count) return fail(fault, CTF_UNSUPPORTED, a->tick, p->ref, "no valid enabled team spawn");
  for (int i = 0; i < a->count; ++i) {
    const ft_player *other = &a->players[i];
    if (other->team == p->team) ordinal += other->deaths + (other->health > 0);
  }
  size_t base = p->team == FT_RED ? 0 : a->spawns->count[0];
  spawn_point at = a->spawns->points[base + ordinal % count];
  *p = (ft_player){.ref = p->ref, .team = p->team, .klass = p->klass,
                   .kills = p->kills, .deaths = p->deaths, .captures = p->captures,
                   .body = {.pos = at.pos, .ground = 1}, .yaw = at.yaw,
                   .health = MAX_HEALTH, .clip = PISTOL_CLIP, .reserve = reserve_limit(p), .weapon = FT_PISTOL};
  return CTF_OK;
}

static void return_flag(ft_flag *f) {
  f->pos = f->home;
  f->carrier = -1;
  f->return_at = 0;
}

static int start_round(ft_arena *a, ctf_fault_v1 *fault) {
  ++a->round;
  a->winner = a->score[0] = a->score[1] = 0;
  a->reset_at = a->message_until = 0;
  a->message[0] = '\0';
  for (int i = 0; i < 2; ++i)
    return_flag(&a->flags[i]);
  for (int i = 0; i < a->pickup_count; ++i)
    a->pickups[i].ready_at = 0;
  for (int i = 0; i < a->count; ++i) {
    ft_player *p = &a->players[i];
    p->kills = p->deaths = p->captures = p->health = 0;
  }
  for (int i = 0; i < a->count; ++i) {
    int status = spawn(a, &a->players[i], fault);
    if (status != CTF_OK)
      return status;
  }
  return CTF_OK;
}

void ft_arena_destroy(ft_arena *a) {
  if (a) {
    free(a->spawns);
    ctf_destroy(a->commands);
    if (!a->borrowed_scene)
      ft_collision_free(a->scene);
    *a = (ft_arena){0};
  }
}

int ft_arena_init(ft_arena *a, ft_map *map, int count, int local_team, int local_class, ctf_fault_v1 *fault) {
  return ft_arena_init_shared(a, map, NULL, count, local_team, local_class, fault);
}

int ft_arena_init_shared(ft_arena *a, ft_map *map, ft_collision *scene, int count, int local_team,
                         int local_class, ctf_fault_v1 *fault) {
  if (fault)
    *fault = (ctf_fault_v1){0};
  if (a)
    *a = (ft_arena){0};
  if (!a || !map || count < 1 || count > FT_PLAYERS || (local_team != FT_RED && local_team != FT_BLUE) ||
      (local_class != SCOUT && local_class != ENGINEER))
    return fail(fault, CTF_INVALID, 0, (ctf_ref){0}, "invalid map, roster, team or class");
  a->map = map;
  a->count = count;
  a->limit = 3;
  int status = load_entities(a, fault);
  a->scene = scene;
  a->borrowed_scene = scene != NULL;
  if (!status && !scene)
    status = ft_collision_create(map, &a->scene, fault);
  if (!status) status = plan_spawns(a, fault);
  if (!status && count == 1) {
    ft_player opposite = {.team = FT_RED + FT_BLUE - local_team};
    status = spawn(a, &opposite, fault);
  }
  ctf_config_v1 config = {.abi = CTF_ABI, .capacity = (uint32_t)count};
  if (!status)
    status = ctf_create(&config, &a->commands, fault);
  for (int i = 0; !status && i < count; ++i) {
    ft_player *p = &a->players[i];
    p->team = i % 2 ? FT_RED + FT_BLUE - local_team : local_team;
    p->klass = (i + 1) / 2 % 2 ? SCOUT + ENGINEER - local_class : local_class;
    status = ctf_join(a->commands, &p->ref, fault);
  }
  if (!status)
    status = start_round(a, fault);
  if (status)
    ft_arena_destroy(a);
  return status;
}

void ft_match_event(ft_arena *a, int team, const char *event) {
  snprintf(a->message, sizeof a->message, "%s %s", team == FT_RED ? "RED" : "BLU", event);
  a->message_until = deadline(a->tick, delay_ticks(3));
}

static int overlaps(const ft_body *body, ft_vec lo, ft_vec hi) {
  ft_vec min = add(body->pos, hull_min()), max = add(body->pos, hull_max(body->duck));
  return min.x <= hi.x && min.y <= hi.y && min.z <= hi.z && max.x >= lo.x && max.y >= lo.y && max.z >= lo.z;
}

static int touches(const ft_player *p, ft_vec pos) {
  ft_vec extent = {16, 16, 16};
  return p->health > 0 && overlaps(&p->body, sub(pos, extent), add(pos, extent));
}

static void pickups(ft_arena *a) {
  for (int i = 0; i < a->pickup_count; ++i) {
    ft_pickup *item = &a->pickups[i];
    if (a->tick < item->ready_at)
      continue;
    item->ready_at = 0;
    float left = item->pos.x - 16, right = item->pos.x + 16;
    for (int j = 0; j < a->count; ++j) {
      ft_player *p = &a->players[j];
      if (p->body.pos.x + 24 < left || p->body.pos.x - 24 > right || !touches(p, item->pos)) continue;
      int *value = item->ammo ? &p->reserve : &p->health;
      int limit = item->ammo ? reserve_limit(p) : MAX_HEALTH;
      if (*value >= limit)
        continue;
      *value += (int)(limit * item->fraction);
      if (*value > limit)
        *value = limit;
      item->ready_at = deadline(a->tick, delay_ticks(10));
      break;
    }
  }
}

/* Practice ordering: resolve combat before touches and return before repickup.
   Update both carriers before deciding a winner, even on simultaneous deaths. */
static void flag_step(ft_arena *a, int slot) {
  ft_flag *flag = &a->flags[slot];
  if (flag->return_at && a->tick >= flag->return_at) {
    return_flag(flag);
    ft_match_event(a, slot + FT_RED, "intelligence returned");
  }
  if (flag->carrier < 0) {
    for (int i = 0; i < a->count; ++i) {
      ft_player *p = &a->players[i];
      if (p->team != slot + FT_RED && touches(p, flag->pos)) {
        flag->carrier = i;
        flag->return_at = 0;
        ft_match_event(a, p->team, "took the intelligence");
        break;
      }
    }
    if (flag->carrier < 0)
      return;
  }
  ft_player *p = &a->players[flag->carrier];
  flag->pos = p->body.pos;
  if (!p->health) {
    flag->carrier = -1;
    flag->return_at = deadline(a->tick, flag->return_ticks);
    ft_match_event(a, p->team, "dropped the intelligence");
  }
}

static void try_capture(ft_arena *a, ft_flag *flag) {
  if (flag->carrier < 0)
    return;
  ft_player *p = &a->players[flag->carrier];
  int team = p->team - FT_RED;
  const ft_flag *own = &a->flags[team];
  if (!overlaps(&p->body, own->zone_min, own->zone_max))
    return;
  return_flag(flag);
  ++p->captures;
  if (++a->score[team] >= a->limit) {
    a->winner = p->team;
    a->reset_at = deadline(a->tick, delay_ticks(5));
    ft_match_event(a, p->team, "wins the round!");
    a->message_until = a->reset_at;
  } else {
    ft_match_event(a, p->team, "captured the intelligence");
  }
}

/* Explicit class rejoin, before any commands of the tick are built. The dead
   body stays in place until the standard spawn; there is no instant heal. */
int ft_arena_rejoin(ft_arena *a, ctf_ref actor, int klass, ctf_fault_v1 *fault) {
  if (fault)
    *fault = (ctf_fault_v1){0};
  if (!a || !a->commands || (klass != SCOUT && klass != ENGINEER))
    return fail(fault, CTF_INVALID, a ? a->tick : 0, actor, "invalid rejoin class or arena");
  if (a->winner)
    return fail(fault, CTF_INVALID, a->tick, actor, "no rejoin after the round is decided");
  if (actor.index >= (uint32_t)a->count)
    return fail(fault, CTF_STALE, a->tick, actor, "actor outside the fixed roster");
  ft_player *p = &a->players[actor.index];
  if (p->ref.generation != actor.generation)
    return fail(fault, CTF_STALE, a->tick, actor, "stale rejoin handle");
  int index = (int)actor.index;
  int status = ctf_leave(a->commands, p->ref, fault);
  if (status)
    return status;
  ctf_ref joined = {0, 0};
  status = ctf_join(a->commands, &joined, fault);
  if (status)
    return status;
  if (joined.index != actor.index)
    return fail(fault, CTF_MISMATCH, a->tick, joined, "rejoin must keep the roster slot");
  for (int slot = 0; slot < 2; ++slot) {
    ft_flag *flag = &a->flags[slot];
    if (flag->carrier == index) {
      flag->pos = p->body.pos;
      flag->carrier = -1;
      flag->return_at = deadline(a->tick, flag->return_ticks);
    }
  }
  if (p->health)
    ++p->deaths;
  uint32_t respawn_at = !p->health && p->respawn_at ? p->respawn_at : deadline(a->tick, delay_ticks(5));
  ft_vec pos = p->body.pos;
  float yaw = p->yaw, pitch = p->pitch;
  int team = p->team, kills = p->kills, deaths = p->deaths, captures = p->captures;
  *p = (ft_player){.ref = joined, .team = team, .klass = klass, .kills = kills, .deaths = deaths,
                   .captures = captures, .respawn_at = respawn_at,
                   .body = {.pos = pos}, .yaw = yaw, .pitch = pitch, .weapon = FT_PISTOL};
  ft_match_event(a, team, klass == SCOUT ? "rejoined as scout" : "rejoined as engineer");
  return CTF_OK;
}

int ft_arena_step(ft_arena *a, const ctf_cmd_v1 *cmds, ctf_fault_v1 *fault) {
  return ft_arena_advance(a, cmds, fault, NULL);
}

int ft_arena_advance(ft_arena *a, const ctf_cmd_v1 *cmds, ctf_fault_v1 *fault, ft_nearby *nearby) {
  if (fault)
    *fault = (ctf_fault_v1){0};
  if (!a || !a->map || !a->scene || !a->commands || !cmds || a->count < 1 || a->count > FT_PLAYERS)
    return fail(fault, CTF_INVALID, 0, (ctf_ref){0}, "missing arena or commands");
  for (int i = 0; i < a->count; ++i) {
    const ctf_cmd_v1 *cmd = &cmds[i];
    ctf_ref ref = a->players[i].ref;
    if (cmd->actor.index != ref.index || cmd->actor.generation != ref.generation)
      return fail(fault, CTF_STALE, a->tick, cmd->actor, "expected commands in roster order");
    for (int axis = 0; axis < 3; ++axis) {
      if (!isfinite(cmd->angles[axis]) || fabsf(cmd->angles[axis]) > (axis == 0 ? 90 : 3600) ||
          !isfinite(cmd->move[axis]) || fabsf(cmd->move[axis]) > 1000)
        return fail(fault, CTF_INVALID, a->tick, cmd->actor, "out-of-range view or movement");
    }
    if (!ft_valid_slot(cmd->weapon) || cmd->subtype != 0)
      return fail(fault, CTF_INVALID, a->tick, cmd->actor, "unknown weapon slot or subtype");
  }
  int status = ctf_step(a->commands, cmds, (uint32_t)a->count, fault);
  if (status)
    return status;
  a->tick = ctf_tick(a->commands);
  if (a->winner)
    return a->tick >= a->reset_at ? start_round(a, fault) : CTF_OK;
  if (a->message_until && a->tick >= a->message_until) {
    a->message_until = 0;
    a->message[0] = '\0';
  }
  for (int i = 0; i < a->count; ++i) {
    ft_player *p = &a->players[i];
    if (!p->health) {
      if (p->respawn_at && a->tick >= p->respawn_at) {
        status = spawn(a, p, fault);
        if (status)
          return status;
      }
      continue;
    }
    ctf_snapshot_v1 snap;
    status = ctf_observe(a->commands, p->ref, &snap, fault);
    if (status)
      return status;
    p->pitch = snap.last.angles[0];
    p->yaw = snap.last.angles[1];
    ft_move_cached(a->scene, &p->body, &snap.last, snap.pressed, p->klass == SCOUT ? 400 : 300,
                   p->klass == SCOUT, nearby ? &nearby[i] : NULL);
    ft_weapon_step(a, p, &snap);
  }
  pickups(a);
  for (int i = 0; i < 2; ++i)
    flag_step(a, i);
  for (int i = 0; i < 2 && !a->winner; ++i)
    try_capture(a, &a->flags[i]);
  return CTF_OK;
}
