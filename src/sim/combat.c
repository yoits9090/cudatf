#include "match.h"
#include "ctf/random.h"

#define MELEE_MASK 0x0200400bu

ft_vec ft_eye(const ft_player *p) {
  ft_vec eye = p->body.pos;
  eye.z += p->body.duck ? 45 : (p->klass == SCOUT ? 65 : 68);
  return eye;
}

static ft_vec forward_vec(const ft_player *p) {
  const float radians = 0.01745329252f;
  float pitch = p->pitch * radians, yaw = p->yaw * radians;
  float cp = cosf(pitch), sp = sinf(pitch), cy = cosf(yaw), sy = sinf(yaw);
  return (ft_vec){cp * cy, cp * sy, -sp};
}

static ft_vec shot_delta(const ft_player *p, int32_t seed, uint32_t tick) {
  const float radians = 0.01745329252f;
  float pitch = p->pitch * radians, yaw = p->yaw * radians;
  float cp = cosf(pitch), sp = sinf(pitch), cy = cosf(yaw), sy = sinf(yaw);
  ft_vec forward = {cp * cy, cp * sy, -sp}, right = {sy, -cy, 0}, up = {sp * cy, sp * sy, cp};
  float x = 0, y = 0;
  if (p->shot_at)
    ft_spread(seed, ctf_time(tick - p->shot_at), &x, &y);
  ft_vec spread = add(scale(right, .04f * x), scale(up, .04f * y));
  return scale(unit(add(forward, spread)), 4096);
}

/* Clip the swept point's time interval against one slab of a player hull. */
static int slab(float origin, float delta, float lo, float hi, float *enter, float *leave) {
  if (delta == 0)
    return origin >= lo && origin <= hi;
  float t0 = (lo - origin) / delta, t1 = (hi - origin) / delta;
  *enter = fmaxf(*enter, fminf(t0, t1));
  *leave = fminf(*leave, fmaxf(t0, t1));
  return *enter <= *leave;
}

/* Swept attack against the world and live players. The hull and enemy slab
   bounds expand by radius on every axis. Pistol traces (FT_SHOT_MASK) update
   shot_end and skip friendlies; melee traces never damage teammates but they
   block the swing. blocked reports any world or player hit short of the end. */
static ft_player *trace_attack(ft_arena *a, ft_player *p, ft_vec delta, float radius, uint32_t mask,
                               int *blocked) {
  int pistol = mask == FT_SHOT_MASK;
  ft_vec eye = ft_eye(p);
  ft_vec pad = {radius, radius, radius};
  ft_hit map = ft_trace(a->scene, eye, add(eye, delta), sub((ft_vec){0}, pad), pad, mask);
  *blocked = 0;
  if (map.startsolid || map.allsolid) {
    if (pistol)
      p->shot_end = eye;
    *blocked = 1;
    return NULL;
  }
  ft_player *target = NULL;
  float first = map.fraction, cover = 2; /* Sentinel above any fraction: no contact. */
  for (int i = 0; i < a->count; ++i) {
    ft_player *other = &a->players[i];
    if (!other->health || other == p)
      continue;
    if (pistol && other->team == p->team)
      continue;
    ft_vec start = sub(eye, other->body.pos), lo = hull_min(), hi = hull_max(other->body.duck);
    lo = sub(lo, pad);
    hi = add(hi, pad);
    float enter = 0, leave = first;
    if (!(slab(start.x, delta.x, lo.x, hi.x, &enter, &leave) &&
          slab(start.y, delta.y, lo.y, hi.y, &enter, &leave) &&
          slab(start.z, delta.z, lo.z, hi.z, &enter, &leave)))
      continue;
    if (other->team == p->team) {
      if (enter <= cover)
        cover = enter;
      continue;
    }
    if (enter < first) {
      target = other;
      first = enter;
    }
  }
  if (pistol)
    p->shot_end = target ? add(eye, scale(delta, first)) : map.end;
  if ((!target && map.fraction < 1) || cover <= first)
    *blocked = 1;
  return target;
}

static void damage(ft_arena *a, ft_player *p, ft_player *target, int amount) {
  p->hit_at = target->hurt_at = a->tick;
  target->health -= amount;
  if (target->health <= 0) {
    target->health = 0;
    ++p->kills;
    ++target->deaths;
    target->respawn_at = deadline(a->tick, delay_ticks(5));
    target->fire_at = target->reload_at = 0;
    target->deploy_at = target->swing_at = target->smack_at = target->melee_at = 0;
    target->body.vel = (ft_vec){0};
    ft_match_event(a, p->team, p->weapon == FT_MELEE ? "scored a melee kill" : "scored a pistol kill");
  }
}

static void fire(ft_arena *a, ft_player *p, int32_t seed) {
  ft_vec delta = shot_delta(p, seed, a->tick);
  --p->clip;
  p->shot_at = a->tick;
  p->fire_at = deadline(a->tick, delay_ticks(.15f));
  int blocked;
  ft_player *target = trace_attack(a, p, delta, 0, FT_SHOT_MASK, &blocked);
  if (target)
    damage(a, p, target, 15);
}

static void melee_contact(ft_arena *a, ft_player *p) {
  ft_vec delta = scale(unit(forward_vec(p)), 48);
  int blocked = 0;
  ft_player *target = trace_attack(a, p, delta, 0, MELEE_MASK, &blocked);
  if (!target && !blocked)
    target = trace_attack(a, p, delta, 18, MELEE_MASK, &blocked);
  if (target && !blocked)
    damage(a, p, target, p->klass == SCOUT ? 35 : 65);
}

void ft_weapon_step(ft_arena *a, ft_player *p, const ctf_snapshot_v1 *snap) {
  const ctf_cmd_v1 *cmd = &snap->last;
  if (cmd->weapon && cmd->weapon != p->weapon) {
    p->weapon = cmd->weapon;
    p->reload_at = p->smack_at = p->swing_at = 0;
    p->deploy_at = deadline(a->tick, delay_ticks(.5f));
  }
  if (p->deploy_at > a->tick)
    return;
  p->deploy_at = 0;
  if (p->weapon == FT_MELEE) {
    /* Resolve a prior swing at the current aim before new input. */
    if (p->smack_at && a->tick >= p->smack_at) {
      p->smack_at = 0;
      melee_contact(a, p);
    }
    if (a->tick >= p->melee_at)
      p->melee_at = 0;
    if ((cmd->buttons & CTF_ATTACK) && !p->melee_at) {
      p->swing_at = a->tick;
      p->smack_at = deadline(a->tick, delay_ticks(.2f));
      p->melee_at = deadline(a->tick, delay_ticks(p->klass == SCOUT ? .5f : .8f));
    }
    return;
  }
  if (a->tick >= p->fire_at)
    p->fire_at = 0;
  if (p->reload_at) {
    if (a->tick < p->reload_at)
      return;
    int rounds = PISTOL_CLIP - p->clip;
    if (rounds > p->reserve)
      rounds = p->reserve;
    p->clip += rounds;
    p->reserve -= rounds;
    p->reload_at = 0;
  }
  if ((cmd->buttons & CTF_ATTACK) && p->clip && !p->fire_at)
    fire(a, p, snap->server_seed);
  if ((!p->clip || (cmd->buttons & CTF_RELOAD)) && p->clip < PISTOL_CLIP && p->reserve)
    p->reload_at = deadline(a->tick, delay_ticks(.5f));
}
