#ifndef CTF_BATCH_H
#define CTF_BATCH_H

#include "ctf/arena.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ft_batch ft_batch;

typedef struct {
  float x, y, z, vx, vy, vz, health, clip, reserve, carrying, own_score, enemy_score;
  uint32_t tick, round;
  int team, klass, alive, weapon;
} ft_observation;

typedef struct {
  ft_observation before, after;
  int32_t kills, deaths, captures;
  int terminal;
} ft_transition;

enum { FT_BATCH_MAX_WORLDS = 4096, FT_BATCH_MAX_WORKERS = 64 };
/* Optional persistent worker pool, 1..min(64, worlds); default 1 (serial). */
int ft_batch_set_workers(ft_batch *batch, unsigned workers, ctf_fault_v1 *fault);
/* Zero-allocation reset from the immutable template, reseeding the lane's commands. */
int ft_batch_reset_seed(ft_batch *batch, unsigned world, uint64_t seed, ctf_fault_v1 *fault);
/* Memory-only exact clone of the source match into the target lane, including
   PRNG state, actor handles and tick. Invalidates previously prepared target
   commands; callers must prepare them again. */
int ft_batch_branch(ft_batch *batch, unsigned source, unsigned target, ctf_fault_v1 *fault);
/* Bulk fill exactly count = worlds * actors entries in world-major order. */
int ft_batch_commands(const ft_batch *batch, ctf_cmd_v1 *commands, size_t count);
int ft_batch_observations(const ft_batch *batch, ft_observation *observations, size_t count);

/* 1..4096 independent arenas. The caller keeps the shared map open until all
   batches borrowing it are freed. World and actor indices are zero-based.
   All entry points are synchronous and single-owner: no concurrent use. */
int ft_batch_create(ft_map *map, unsigned worlds, int actors, int team, int klass, ft_batch **out,
                    ctf_fault_v1 *fault);
void ft_batch_free(ft_batch *batch);
/* Replace only this arena. A failed reset leaves the old match intact. */
int ft_batch_reset(ft_batch *batch, unsigned world, ctf_fault_v1 *fault);
int ft_batch_observe(const ft_batch *batch, unsigned world, unsigned actor, ft_observation *out);

/* One 0/1 active byte per world. Both arrays have exactly count = worlds * actors
   entries, indexed by world * actors + actor. All active commands are checked
   before stepping: exact actor and sequence, finite pitch within +/-90, yaw and
   roll within +/-3600, movement within +/-500 per axis, zero reserved bytes.
   Inactive worlds ignore commands and emit unchanged observations and zero
   event deltas. A win, not a death, is terminal: reset or mask that world.
   No state or clock commits on error: rows are scratch and unspecified after
   an internal failure, while preflight failures leave rows untouched. */
int ft_batch_step(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, size_t count,
                  ft_transition *rows, ctf_fault_v1 *fault);
/* Start a command with the actor, next sequence, current tick and view angles. */
int ft_batch_command(const ft_batch *batch, unsigned world, unsigned actor, ctf_cmd_v1 *zero);

/* Load the lane map's matching NAV once and enable autonomous native bot input.
   One immutable graph shared across workers with private routing scratch. Set the
   worker count first; enabling is final for the batch lifetime. */
int ft_batch_enable_bots(ft_batch *batch, const char *tf, ctf_fault_v1 *fault);
/* Generate native NAV bot commands into the output array (neutral zero for
   masked lanes) and advance active matches in one worker pass. Same buffers,
   ordering, commit and error rules as ft_batch_step; requires enabled bots.
   External steps invalidate the lane's bot history. */
int ft_batch_step_bots(ft_batch *batch, const uint8_t *active, ctf_cmd_v1 *commands, size_t count,
                       ft_transition *rows, ctf_fault_v1 *fault);

/* Read-only spectator data from the committed actor state, in world-major order. */
typedef struct {
  ft_vec pos, vel;
  float yaw, pitch;
  ft_vec shot_end;
  uint32_t shot, hurt;
  uint8_t hp, team, klass, flag;
} ft_camera_actor;
int ft_batch_camera(const ft_batch *batch, ft_camera_actor *out, size_t count);

typedef struct {
  uint32_t advanced, tick, red, blu, kills, deaths;
  int winner;
} ft_match_result;
/* One result per world. Run active NAV lanes until victory or max_ticks additional ticks;
   masked and terminal lanes stay frozen. Scores and combat counters are cumulative.
   On failure all lanes retain their previous state and results are unspecified. */
int ft_batch_run_bots(ft_batch *batch, const uint8_t *active, uint32_t max_ticks,
                      ft_match_result *results, size_t count, ctf_fault_v1 *fault);

#ifdef __cplusplus
}
#endif

#endif
