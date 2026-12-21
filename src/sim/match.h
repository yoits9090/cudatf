#ifndef FT_MATCH_H
#define FT_MATCH_H

#include "ctf/arena.h"
#include "physics.h"

enum { SCOUT = 1, ENGINEER = 9, MAX_HEALTH = 125, PISTOL_CLIP = 12 };

static inline int reserve_limit(const ft_player *p) { return p->klass == SCOUT ? 36 : 200; }

static inline ft_vec hull_min(void) { return (ft_vec){-24, -24, 0}; }
static inline ft_vec hull_max(int duck) { return (ft_vec){24, 24, duck ? 62 : 82}; }

/* Round a delay up from the command clock's nearest tick. Allow one float
   rounding step at exact multiples (10 * 0.015f versus 0.15f). */
static inline uint32_t delay_ticks(float seconds) {
  uint32_t ticks;
  if (ctf_ticks(seconds, &ticks) != CTF_OK || seconds <= 0)
    return 0;
  return ticks + (ticks == 0 || ctf_time(ticks) < nextafterf(seconds, 0));
}

static inline uint32_t deadline(uint32_t now, uint32_t delay) {
  return UINT32_MAX - now < delay ? UINT32_MAX : now + delay;
}

void ft_move_cached(const ft_collision *scene, ft_body *body, const ctf_cmd_v1 *cmd, uint32_t pressed,
                    float speed, int can_double_jump, ft_nearby *nearby);
int ft_arena_advance(ft_arena *a, const ctf_cmd_v1 *cmds, ctf_fault_v1 *fault, ft_nearby *nearby);

int ft_arena_init_shared(ft_arena *a, ft_map *map, ft_collision *scene, int count, int local_team,
                         int local_class, ctf_fault_v1 *fault);

void ft_match_event(ft_arena *a, int team, const char *event);
void ft_weapon_step(ft_arena *a, ft_player *p, const ctf_snapshot_v1 *snap);

#endif
