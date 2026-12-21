#ifndef CTF_ARENA_H
#define CTF_ARENA_H

#include "ctf/map.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FT_PLAYERS 32
#define FT_PICKUPS 128
#define FT_RED 2
#define FT_BLUE 3

enum { FT_PISTOL = 2, FT_MELEE = 3 }; /* cmd.weapon = 0 keeps the selected practice slot */
static inline int ft_valid_slot(int slot) { return !slot || slot == FT_PISTOL || slot == FT_MELEE; }

typedef struct {
  ft_vec pos, vel;
  int ground, duck, air_jump;
} ft_body;
void ft_move(const ft_collision *scene, ft_body *body, const ctf_cmd_v1 *cmd, uint32_t pressed, float speed,
             int can_double_jump);

typedef struct {
  ctf_ref ref;
  ft_body body;
  float yaw, pitch;
  int team, klass, health, clip, reserve, kills, deaths, captures;
  uint32_t reload_at, fire_at, respawn_at, hit_at, hurt_at, shot_at;
  ft_vec shot_end;
  int weapon;
  uint32_t deploy_at, swing_at, smack_at, melee_at;
} ft_player;
typedef struct {
  ft_vec home, pos, zone_min, zone_max;
  int carrier;
  uint32_t return_at, return_ticks;
} ft_flag;
typedef struct {
  ft_vec pos;
  int ammo;
  float fraction;
  uint32_t ready_at;
} ft_pickup;
typedef struct {
  ft_map *map;
  ft_collision *scene;
  ctf_world *commands;
  uint32_t tick, round, reset_at;
  int winner, score[2], limit;
  int count;
  ft_player players[FT_PLAYERS];
  ft_flag flags[2];
  int pickup_count;
  ft_pickup pickups[FT_PICKUPS];
  char message[96];
  uint32_t message_until;
  int borrowed_scene; /* Set only for a batch-owned immutable collision scene. */
  struct ft_spawns *spawns; /* Shared read-only by lanes of one batch. */
} ft_arena;

/* Teams 2/3, classes 1 Scout or 9 Engineer. flags[team-2], carrier -1 when free.
   Timestamps use server ticks, 0 inactive. map borrowed; arena owns commands and
   the scene unless borrowed_scene is set. */
int ft_arena_init(ft_arena *arena, ft_map *map, int count, int local_team, int local_class, ctf_fault_v1 *fault);
void ft_arena_destroy(ft_arena *arena);
int ft_arena_step(ft_arena *arena, const ctf_cmd_v1 *cmds, ctf_fault_v1 *fault);
int ft_arena_rejoin(ft_arena *a, ctf_ref actor, int klass, ctf_fault_v1 *fault);
ft_vec ft_eye(const ft_player *player);

typedef struct ft_nav ft_nav;
int ft_nav_load(const char *tf, const char *map, ft_nav **out, ctf_fault_v1 *fault);
void ft_nav_free(ft_nav *nav);
size_t ft_nav_count(const ft_nav *nav);
void ft_bot_command(ft_nav *nav, const ft_arena *arena, int index, ctf_cmd_v1 *cmd);

#ifdef __cplusplus
}
#endif

#endif
