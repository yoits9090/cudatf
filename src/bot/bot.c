#include "nav_internal.h"

#include <float.h>
#include <math.h>
#include <string.h>

static const float radians = 0.01745329252f;

static float clamp(float v, float low, float high) { return fmaxf(low, fminf(v, high)); }

static float distance2(ft_vec a, ft_vec b) {
  float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
  return x * x + y * y + z * z;
}

static float height(const nav_area *a, float x, float y) {
  float w = a->se.x - a->nw.x, h = a->se.y - a->nw.y;
  if (!w || !h) return a->ne_z;
  float u = clamp((x - a->nw.x) / w, 0, 1), v = clamp((y - a->nw.y) / h, 0, 1);
  float north = a->nw.z + u * (a->ne_z - a->nw.z);
  float south = a->sw_z + u * (a->se.z - a->sw_z);
  return north + v * (south - north);
}

static float area_distance2(const nav_area *a, ft_vec pos) {
  float x = clamp(pos.x, a->nw.x, a->se.x), y = clamp(pos.y, a->nw.y, a->se.y);
  return distance2(pos, (ft_vec){x, y, height(a, x, y)});
}

static uint32_t nearest(ft_nav *nav, ft_vec pos) {
  for (uint32_t i = 0; i < nav->nearest_used; ++i) {
    ft_vec v = nav->positions[i];
    if (pos.x == v.x && pos.y == v.y && pos.z == v.z) return nav->nearest_area[i];
  }
  uint32_t best = 0;
  float distance = FLT_MAX;
  for (uint32_t i = 0; i < nav->count; i++) {
    const nav_area *a = &nav->areas[i];
    float x = clamp(pos.x, a->nw.x, a->se.x), y = clamp(pos.y, a->nw.y, a->se.y);
    float dx = pos.x - x, dy = pos.y - y;
    /* Projected distance is a lower bound; ties keep the earlier area. */
    if (dx * dx + dy * dy >= distance) continue;
    float d = distance2(pos, (ft_vec){x, y, height(a, x, y)});
    if (d < distance) {
      best = i;
      distance = d;
      if (d == 0) break;
    }
  }
  unsigned slot = nav->nearest_used < 64 ? nav->nearest_used++ : nav->nearest_cursor++ % 64;
  nav->positions[slot] = pos;
  nav->nearest_area[slot] = best;
  return best;
}

/* North is -Y. Aim through the overlapping interval, not the next area's
   center, which can be behind a wall. Some links span a gap or a drop. */
static ft_vec portal(const nav_area *a, const nav_area *b, uint32_t direction) {
  ft_vec p;
  if (direction == 0 || direction == 2) {
    p.x = (fmaxf(a->nw.x, b->nw.x) + fminf(a->se.x, b->se.x)) * 0.5f;
    p.x = clamp(p.x, b->nw.x, b->se.x);
    p.y = direction == 0 ? b->se.y : b->nw.y;
  } else {
    p.x = direction == 1 ? b->nw.x : b->se.x;
    p.y = (fmaxf(a->nw.y, b->nw.y) + fminf(a->se.y, b->se.y)) * 0.5f;
    p.y = clamp(p.y, b->nw.y, b->se.y);
  }
  p.z = height(b, p.x, p.y);
  return p;
}

/* Rises and portal lengths are immutable; preserve the original addition order. */
void ft_nav_price_edges(ft_nav *nav) {
  for (uint32_t i = 0; i < nav->edge_count; ++i) {
    nav_edge *e = &nav->edges[i];
    const nav_area *a = &nav->areas[e->from], *b = &nav->areas[e->to];
    ft_vec p = portal(a, b, e->direction);
    e->portal = p;
    float span = (e->direction & 1u) ? fminf(a->se.y, b->se.y) - fmaxf(a->nw.y, b->nw.y)
                                     : fminf(a->se.x, b->se.x) - fmaxf(a->nw.x, b->nw.x);
    e->room = clamp(span * .5f - 28, 0, 88);
    float base = sqrtf(distance2(a->center, p)) + sqrtf(distance2(p, b->center)) + 1;
    float rise = p.z - height(a, p.x, p.y);
    e->detour_cost = base + 3000;
    e->cost = rise > 55 ? e->detour_cost : rise > 18 ? base + 60 : base;
  }
}

static int cheaper(const ft_nav *nav, uint32_t x, uint32_t y) {
  float a = nav->nodes[x].cost, b = nav->nodes[y].cost;
  return a < b || (a == b && x < y);
}

static void place(ft_nav *nav, uint32_t slot, uint32_t area) {
  nav->heap[slot] = area;
  nav->nodes[area].slot = slot;
}

static void promote(ft_nav *nav, uint32_t *size, uint32_t area) {
  uint32_t slot = nav->nodes[area].slot;
  if (slot == NAV_NONE) slot = (*size)++;
  while (slot) {
    uint32_t parent = (slot - 1) / 2;
    if (!cheaper(nav, area, nav->heap[parent])) break;
    place(nav, slot, nav->heap[parent]);
    slot = parent;
  }
  place(nav, slot, area);
}

static uint32_t pop(ft_nav *nav, uint32_t *size) {
  uint32_t root = nav->heap[0], last = nav->heap[--*size], slot = 0;
  while (2 * slot + 1 < *size) {
    uint32_t child = 2 * slot + 1;
    if (child + 1 < *size && cheaper(nav, nav->heap[child + 1], nav->heap[child])) child++;
    if (!cheaper(nav, nav->heap[child], last)) break;
    place(nav, slot, nav->heap[child]);
    slot = child;
  }
  if (*size) place(nav, slot, last);
  nav->nodes[root].slot = NAV_NONE;
  return root;
}

/* Reverse Dijkstra over the immutable graph. */
static void route(ft_nav *nav, const bot_state *bot, uint32_t *next) {
  for (uint32_t i = 0; i < nav->count; i++) {
    nav->nodes[i] = (nav_node){FLT_MAX, NAV_NONE};
    next[i] = NAV_NONE;
  }
  uint32_t size = 0;
  nav->nodes[bot->goal].cost = 0;
  promote(nav, &size, bot->goal);
  while (size) {
    uint32_t to = pop(nav, &size);
    const nav_area *b = &nav->areas[to];
    for (uint32_t i = b->incoming; i != NAV_NONE; i = nav->edges[i].next) {
      const nav_edge *e = &nav->edges[i];
      float cost = i == bot->blocked ? e->detour_cost : e->cost;
      cost += nav->nodes[to].cost;
      if (cost < nav->nodes[e->from].cost) {
        next[e->from] = i;
        nav->nodes[e->from].cost = cost;
        promote(nav, &size, e->from);
      }
    }
  }
}

/* A reverse tree depends only on the immutable graph and these two inputs. */
static const uint32_t *routes(ft_nav *nav, const bot_state *bot) {
  for (uint32_t i = 0; i < nav->used; ++i)
    if (nav->goals[i] == bot->goal && nav->blocked[i] == bot->blocked)
      return nav->routes + i * nav->count;
  unsigned slot = nav->used < nav->capacity ? nav->used++ : nav->cursor++ % nav->capacity;
  nav->goals[slot] = bot->goal;
  nav->blocked[slot] = bot->blocked;
  uint32_t *next = nav->routes + slot * nav->count;
  route(nav, bot, next);
  return next;
}

/* A bot often stays on one area for many ticks. Cache an edge ID, never a
   pointer into the worker's evictable trees: branches may migrate workers. */
static uint32_t next_edge(ft_nav *nav, bot_state *bot) {
  if (bot->cached_area != bot->area || bot->cached_goal != bot->goal || bot->cached_blocked != bot->blocked) {
    bot->cached_area = bot->area;
    bot->cached_goal = bot->goal;
    bot->cached_blocked = bot->blocked;
    bot->cached_edge = routes(nav, bot)[bot->area];
  }
  return bot->cached_edge;
}

static ft_vec objective(const ft_arena *arena, int index, const bot_state *bot) {
  int team = arena->players[index].team - FT_RED;
  const ft_flag *enemy = &arena->flags[1 - team], *home = &arena->flags[team];
  if (enemy->carrier != index) {
    if (arena->count < 8 || enemy->carrier < 0) return enemy->pos;
    /* Some screeners run home ahead, others stay near the next steal.
       Others escort until close, then clear the carrier's path to the zone. */
    if (bot->duty >= 6) return enemy->home;
    if (bot->duty >= 2 && distance2(arena->players[index].body.pos, enemy->pos) > 144 * 144)
      return enemy->pos;
  }
  return (ft_vec){(home->zone_min.x + home->zone_max.x) * 0.5f,
                  (home->zone_min.y + home->zone_max.y) * 0.5f,
                  (home->zone_min.z + home->zone_max.z) * 0.5f};
}

static void checkpoint(bot_state *bot, ft_vec pos, uint32_t now) {
  bot->checkpoint = pos;
  bot->check_tick = now + 38;
}

static ft_vec navigate(ft_nav *nav, const ft_arena *arena, int index, ctf_cmd_v1 *cmd) {
  bot_state *bot = &nav->bots[index];
  uint32_t now = arena->tick;
  const ft_body *body = &arena->players[index].body;
  ft_vec pos = body->pos, goal = objective(arena, index, bot);
  const ft_flag *enemy = &arena->flags[1 - (arena->players[index].team - FT_RED)];
  int at_home = enemy->carrier < 0 && !enemy->return_at;
  if (bot->goal == NAV_NONE || distance2(goal, bot->objective) > 32 * 32 || (bot->holding_mid && !at_home)) {
    uint32_t target = nearest(nav, goal);
    bot->objective = goal;
    bot->holding_mid = 0;
    if (target != bot->goal) {
      bot->goal = target;
      bot->blocked = NAV_NONE;
      bot->attempts = 0;
      checkpoint(bot, pos, now);
    }
  }

  if (bot->area == NAV_NONE || (body->ground && area_distance2(&nav->areas[bot->area], pos) > 48 * 48))
    bot->area = nearest(nav, pos);
  uint32_t edge = next_edge(nav, bot);
  /* Disconnected base: contest an existing central NAV area instead. Keep the
     flag as the tracked objective, and resume pursuit as soon as it moves. */
  if (edge == NAV_NONE && bot->area != bot->goal && at_home && !bot->holding_mid) {
    ft_vec a = arena->flags[0].home, b = arena->flags[1].home;
    ft_vec mid = {(a.x + b.x) * .5f, (a.y + b.y) * .5f, (a.z + b.z) * .5f};
    bot->goal = nearest(nav, mid);
    bot->holding_mid = 1;
    bot->blocked = NAV_NONE;
    bot->attempts = 0;
    checkpoint(bot, pos, now);
    edge = next_edge(nav, bot);
  }
  if (bot->holding_mid) goal = nav->areas[bot->goal].center;
  if (edge != NAV_NONE) {
    uint32_t to = nav->edges[edge].to;
    const nav_area *b = &nav->areas[to];
    if (pos.x >= b->nw.x && pos.x <= b->se.x && pos.y >= b->nw.y && pos.y <= b->se.y &&
        fabsf(pos.z - height(b, pos.x, pos.y)) < 56) {
      bot->area = to;
      edge = next_edge(nav, bot);
      bot->attempts = 0;
      checkpoint(bot, pos, now);
    }
  }
  if (edge == NAV_NONE && bot->area != bot->goal) return (ft_vec){0};

  if (now >= bot->check_tick) {
    float goal_distance = hypotf(pos.x - goal.x, pos.y - goal.y);
    if (distance2(bot->checkpoint, pos) < 24 * 24 && (edge != NAV_NONE || goal_distance > 24)) {
      if (body->ground) cmd->buttons |= CTF_JUMP;
      bot->escape_until = now + 11;
      if (++bot->attempts % 2 == 0 && edge != NAV_NONE) {
        bot->blocked = edge;
        edge = next_edge(nav, bot);
      }
    }
    checkpoint(bot, pos, now);
  }

  ft_vec p = goal;
  if (edge != NAV_NONE) {
    const nav_area *a = &nav->areas[bot->area], *b = &nav->areas[nav->edges[edge].to];
    uint32_t dir = nav->edges[edge].direction;
    const nav_edge *link = &nav->edges[edge];
    p = link->portal;
    if (bot->lane && link->room && !bot->attempts && enemy->carrier != index) {
      if (dir & 1u) p.y += bot->lane * link->room;
      else p.x += bot->lane * link->room;
      p.z = height(b, p.x, p.y);
    }
    if ((a->flags | b->flags) & 1u) cmd->buttons |= CTF_DUCK;
    if (body->ground && p.z - pos.z > 18 && distance2(p, pos) < 88 * 88) cmd->buttons |= CTF_JUMP;
    /* Approach a side doorway from inside the corridor before turning
       through it. A straight diagonal can pin the hull on the near jamb. */
    if (dir == 0 || dir == 2) {
      if (fabsf(pos.x - p.x) > 48) p.y += clamp(a->center.y - p.y, -40, 40);
      else p.y += clamp(b->center.y - p.y, -20, 20);
    } else {
      if (fabsf(pos.y - p.y) > 48) p.x += clamp(a->center.x - p.x, -40, 40);
      else p.x += clamp(b->center.x - p.x, -20, 20);
    }
  }

  float x = p.x - pos.x, y = p.y - pos.y, len = hypotf(x, y);
  if (len < 1) return (ft_vec){0};
  /* Cancel lateral drift when turning through narrow portals. */
  float side = (body->vel.x * y - body->vel.y * x) / len;
  float offset = clamp(-side * 0.08f, -len, len);
  if (now < bot->escape_until) offset = ((index + bot->attempts) & 1) ? len * 2 : -len * 2;
  return (ft_vec){x + offset * y / len, y - offset * x / len, 0};
}

static int clear_shot(const ft_arena *arena, ft_vec from, ft_vec to) {
  return ft_clear_shot(arena->scene, from, to);
}

static int visible_enemy(const ft_arena *arena, int index, ft_vec eye, bot_state *bot) {
  if (!arena->scene) return -1;
  const ft_player *p = &arena->players[index];
  float yaw = p->yaw * radians, best = 1450 * 1450;
  int target = -1;
  /* Stagger new-target scans. Retained targets must still have line of sight
     every tick, including the tick on which the trigger is pressed. */
  int scan = (arena->tick + (unsigned)index) % 6 == 0;
  if (!scan && (bot->target < 0 || bot->target >= arena->count)) return -1;
  int end = scan ? arena->count : bot->target + 1;
  float facing_x = cosf(yaw), facing_y = sinf(yaw);
  for (int i = scan ? 0 : bot->target; i < end; i++) {
    const ft_player *other = &arena->players[i];
    if (other->team == p->team || other->health <= 0) continue;
    ft_vec chest = ft_eye(other);
    chest.z += (other->body.pos.z - chest.z) * 0.35f;
    float d = distance2(eye, chest);
    if (d > 1450 * 1450 || d < 1) continue;
    float cost = d;
    if (arena->count >= 8) {
      if (arena->flags[p->team - FT_RED].carrier == i) cost *= .25f;
      if (bot->target == i) cost *= .65f;
    }
    if (cost > best) continue;
    float dot = facing_x * (chest.x - eye.x) + facing_y * (chest.y - eye.y);
    if (dot < 0.4f * sqrtf(d) || !clear_shot(arena, eye, chest)) continue;
    /* Track sampled positions; don't perfectly follow strafes between scans. */
    if (scan) bot->aim = chest;
    target = i;
    best = cost;
  }
  return target;
}

static float wrap(float a) { return fabsf(a) <= 180 ? a : remainderf(a, 360); }

static void aim_and_fire(const ft_arena *arena, int index, bot_state *bot, ft_vec wish, ctf_cmd_v1 *cmd) {
  const ft_player *p = &arena->players[index];
  uint32_t now = arena->tick;
  ft_vec eye = ft_eye(p);
  int target = visible_enemy(arena, index, eye, bot);
  if (bot->target != target) {
    bot->target = target;
    bot->acquired = now;
  }
  float yaw = p->yaw, pitch = 0, distance = 0;
  if (target >= 0) {
    ft_vec aim = bot->aim;
    float x = aim.x - eye.x, y = aim.y - eye.y, z = aim.z - eye.z;
    float sway = (float)(now % 4096) * 0.095f + index * 2.1f;
    yaw = atan2f(y, x) / radians + 2.0f * sinf(sway);
    pitch = -atan2f(z, hypotf(x, y)) / radians + cosf(sway * 0.75f);
    distance = sqrtf(distance2(eye, aim));
  } else if (wish.x || wish.y) {
    yaw = atan2f(wish.y, wish.x) / radians;
  }
  float turn = wrap(yaw - p->yaw);
  cmd->angles[1] = wrap(p->yaw + clamp(turn, -4, 4));
  cmd->angles[0] = clamp(p->pitch + clamp(pitch - p->pitch, -3, 3), -89, 89);
  if (!p->clip && p->reserve > 0 && !p->reload_at) cmd->buttons |= CTF_RELOAD;
  if (target < 0 || p->clip <= 0 || p->reload_at || now < p->fire_at || now < bot->next_shot ||
      now - bot->acquired < 12 || fabsf(turn) > 5 || fabsf(pitch - p->pitch) > 4) return;

  float h = cmd->angles[1] * radians, v = cmd->angles[0] * radians;
  ft_vec end = {eye.x + distance * cosf(v) * cosf(h), eye.y + distance * cosf(v) * sinf(h),
                eye.z - distance * sinf(v)};
  if (clear_shot(arena, eye, end)) {
    cmd->buttons |= CTF_ATTACK;
    bot->next_shot = now + 16 + (unsigned)index % 4;
  }
}

/* Stagger local avoidance, retaining only steering intent between scans. World
   coordinates and weapon aim remain untouched. Carriers have right of way. */
static ft_vec spread(const ft_arena *a, int index, bot_state *bot, ft_vec wish) {
  const ft_player *p = &a->players[index];
  int carrier = a->flags[FT_BLUE - p->team].carrier;
  if (carrier == index || bot->attempts || a->tick < bot->escape_until) {
    bot->lateral = 0;
    bot->pace = 1;
    return wish;
  }
  if ((a->tick + (unsigned)index) % 5 == 0) {
    float len = hypotf(wish.x, wish.y);
    float x = len > 0 ? wish.x / len : 0, y = len > 0 ? wish.y / len : 0;
    float turn = 0, pace = 1;
    for (int j = 0; j < a->count; ++j) {
      const ft_player *q = &a->players[j];
      if (j == index || q->team != p->team || !q->health) continue;
      float dx = q->body.pos.x - p->body.pos.x, dy = q->body.pos.y - p->body.pos.y;
      if (fabsf(dx) >= 76) continue;
      float d = dx * dx + dy * dy;
      if (d >= 76 * 76 || fabsf(q->body.pos.z - p->body.pos.z) > 44) continue;
      float ahead = dx * x + dy * y, side = dy * x - dx * y;
      if (ahead < -16 && j != carrier) continue;
      float weight = 1 - d / (76 * 76);
      if (fabsf(side) < 1) side = j < index ? -1 : 1;
      turn += copysignf(weight * (j == carrier ? 1.6f : .92f), side);
      if (ahead > 0 && fabsf(side) < 38) pace = fminf(pace, 1 - .52f * weight);
    }
    if (bot->target >= 0 && p->hurt_at && a->tick - p->hurt_at < 42)
      turn += ((a->tick / 36 + bot->duty) & 1u) ? .55f : -.55f;
    bot->pace = pace;
    bot->lateral = clamp(turn, -1.15f, 1.15f);
  }
  return (ft_vec){wish.x + bot->lateral * wish.y, wish.y - bot->lateral * wish.x, 0};
}

void ft_bot_command(ft_nav *nav, const ft_arena *arena, int index, ctf_cmd_v1 *cmd) {
  if (!cmd) return;
  memset(cmd, 0, sizeof(*cmd));
  if (!arena || index < 0 || index >= arena->count || arena->count > FT_PLAYERS) return;
  const ft_player *p = &arena->players[index];
  cmd->actor = p->ref;
  cmd->number = (int32_t)(arena->tick + 1);
  cmd->client_tick = (int32_t)arena->tick;
  cmd->angles[0] = p->pitch;
  cmd->angles[1] = p->yaw;
  if (!nav || p->health <= 0 || arena->winner || (p->team != FT_RED && p->team != FT_BLUE)) return;
  bot_state *bot = &nav->bots[index];
  if (!bot->expected_tick || bot->expected_tick != arena->tick) {
    *bot = (bot_state){.goal = NAV_NONE, .area = NAV_NONE, .blocked = NAV_NONE, .target = -1,
                       .cached_area = NAV_NONE};
    bot->pace = 1;
    if (arena->count >= 8) {
      unsigned role = ((unsigned)index / 2 + (unsigned)nav->seed + (unsigned)p->deaths * 3) % 8;
      bot->duty = role;
      bot->lane = ((int)((role * 5 + 2) % 8) * 2 - 7) / 7.0f;
    }
  }
  bot->expected_tick = arena->tick + 1;
  ft_vec wish = navigate(nav, arena, index, cmd);
  aim_and_fire(arena, index, bot, wish, cmd);
  if (arena->count >= 8) wish = spread(arena, index, bot, wish);
  float length = hypotf(wish.x, wish.y);
  if (length > 0) {
    float yaw = cmd->angles[1] * radians;
    cmd->move[0] = 400 * (wish.x * cosf(yaw) + wish.y * sinf(yaw)) / length;
    cmd->move[1] = 400 * (wish.x * sinf(yaw) - wish.y * cosf(yaw)) / length;
    cmd->move[0] *= bot->pace;
    cmd->move[1] *= bot->pace;
    if (nav->seed && arena->tick < 64) {
      uint64_t s = nav->seed + UINT64_C(0x9e3779b97f4a7c15) * (index + 1);
      s = (s ^ (s >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
      s = (s ^ (s >> 27)) * UINT64_C(0x94d049bb133111eb);
      float pace = (240 + (s >> 57)) / 400.0f;
      cmd->move[0] *= pace;
      cmd->move[1] *= pace;
    }
  }
}
