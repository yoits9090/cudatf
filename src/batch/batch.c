#include "batch_internal.h"

#include "../bot/nav_internal.h"
#include "../content/bsp_internal.h"
#include "../core/world.h"
#include "../sim/match.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Persistent synchronous worker pool. One borrowed job per step: published
   under the mutex, drained before the caller returns, never allocated. */
typedef struct {
  void *pool;
  unsigned rank;
} worker_arg;

typedef struct {
  pthread_mutex_t mutex;
  pthread_cond_t ready, drained;
  pthread_t threads[FT_BATCH_MAX_WORKERS - 1];
  unsigned spawned;  /* workers - 1 launched threads; the caller takes the last share. */
  unsigned workers;
  uint64_t generation;
  unsigned done;
  int shutdown;
  struct ft_batch *batch;
  const uint8_t *active;
  const ctf_cmd_v1 *cmds;
  ft_transition *rows;
  int errors[FT_BATCH_MAX_WORKERS];
  ctf_fault_v1 faults[FT_BATCH_MAX_WORKERS];
  worker_arg args[FT_BATCH_MAX_WORKERS - 1];
} ft_pool;

typedef struct {
  bot_state actors[FT_PLAYERS];
} bot_lane;

struct ft_batch {
  ft_collision *scene;
  unsigned worlds, actors;
  ft_pool *pool;
  ft_nav *nav, *scratch[FT_BATCH_MAX_WORKERS];
  bot_lane *brains, *pending;
  ctf_cmd_v1 *generated;
  ft_match_result *results;
  ft_lane_job job;
  void *context;
  uint32_t max_ticks;
  atomic_uint next_world;
  uint64_t seeds[FT_BATCH_MAX_WORLDS];
  ft_arena initial;
  ft_arena *arenas, *staging;
  ft_arena storage[];
};

static const ctf_ref no_actor = {0, 0};

static int fail(ctf_fault_v1 *fault, int code, const ft_batch *batch, unsigned world, ctf_ref actor,
                const char *detail) {
  if (fault) {
    *fault = (ctf_fault_v1){.code = code, .actor = actor};
    if (batch && world < batch->worlds) {
      fault->tick = batch->arenas[world].tick;
      snprintf(fault->detail, sizeof fault->detail, "batch world %u: %s", world, detail);
    } else {
      snprintf(fault->detail, sizeof fault->detail, "batch: %s", detail);
    }
  }
  return code;
}

static int step_range(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, ft_transition *rows,
                      unsigned begin, unsigned end, unsigned rank, ctf_fault_v1 *fault);
static int step_all(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, ft_transition *rows,
                    ctf_fault_v1 *fault);

static void *worker_main(void *arg) {
  const worker_arg *job = arg;
  ft_pool *pool = job->pool;
  unsigned rank = job->rank;
  uint64_t seen = 0;
  pthread_mutex_lock(&pool->mutex);
  for (;;) {
    while (!pool->shutdown && pool->generation == seen)
      pthread_cond_wait(&pool->ready, &pool->mutex);
    if (pool->shutdown)
      break;
    seen = pool->generation;
    ft_batch *batch = pool->batch;
    const uint8_t *active = pool->active;
    const ctf_cmd_v1 *cmds = pool->cmds;
    ft_transition *rows = pool->rows;
    unsigned workers = pool->workers;
    pthread_mutex_unlock(&pool->mutex);

    unsigned begin = batch->worlds * rank / workers;
    unsigned end = batch->worlds * (rank + 1) / workers;
    int rc = step_range(batch, active, cmds, rows, begin, end, rank, &pool->faults[rank]);
    pool->errors[rank] = rc;

    pthread_mutex_lock(&pool->mutex);
    if (++pool->done == pool->spawned)
      pthread_cond_signal(&pool->drained);
  }
  pthread_mutex_unlock(&pool->mutex);
  return NULL;
}

static void pool_teardown(ft_pool *pool) {
  if (!pool)
    return;
  pthread_mutex_lock(&pool->mutex);
  pool->shutdown = 1;
  pthread_cond_broadcast(&pool->ready);
  pthread_mutex_unlock(&pool->mutex);
  for (unsigned i = 0; i < pool->spawned; ++i)
    pthread_join(pool->threads[i], NULL);
  pthread_mutex_destroy(&pool->mutex);
  pthread_cond_destroy(&pool->ready);
  pthread_cond_destroy(&pool->drained);
  free(pool);
}

/* Quiesce already launched workers when a later spawn fails. */
static ft_pool *pool_create(ft_batch *batch, unsigned workers) {
  ft_pool *pool = calloc(1, sizeof *pool);
  if (!pool)
    return NULL;
  pool->workers = workers;
  pool->batch = batch;
  if (pthread_mutex_init(&pool->mutex, NULL)) {
    free(pool);
    return NULL;
  }
  if (pthread_cond_init(&pool->ready, NULL)) {
    pthread_mutex_destroy(&pool->mutex);
    free(pool);
    return NULL;
  }
  if (pthread_cond_init(&pool->drained, NULL)) {
    pthread_cond_destroy(&pool->ready);
    pthread_mutex_destroy(&pool->mutex);
    free(pool);
    return NULL;
  }
  for (unsigned i = 0; i + 1 < workers; ++i) {
    pool->args[i] = (worker_arg){pool, i};
    if (pthread_create(&pool->threads[i], NULL, worker_main, &pool->args[i])) {
      pool_teardown(pool);
      return NULL;
    }
    ++pool->spawned;
  }
  return pool;
}

/* The original owns the shared area and edge arrays; worker copies borrow them. */
static void nav_cleanup(ft_batch *batch) {
  if (batch->nav) {
    for (unsigned i = 1; i < FT_BATCH_MAX_WORKERS; ++i) {
      ft_nav *scratch = batch->scratch[i];
      if (!scratch)
        continue;
      scratch->areas = NULL;
      scratch->edges = NULL;
      ft_nav_free(scratch);
      batch->scratch[i] = NULL;
    }
    ft_nav_free(batch->nav);
    batch->nav = batch->scratch[0] = NULL;
  }
  free(batch->brains);
  free(batch->pending);
  batch->brains = batch->pending = NULL;
}

int ft_batch_set_workers(ft_batch *batch, unsigned workers, ctf_fault_v1 *fault) {
  if (!batch || !workers || workers > FT_BATCH_MAX_WORKERS || workers > batch->worlds)
    return fail(fault, CTF_INVALID, batch, 0, no_actor, "workers must be in 1..min(64, worlds)");
  if (batch->nav)
    return fail(fault, CTF_INVALID, batch, 0, no_actor, "set workers before enabling NAV bots");
  if (workers == 1) {
    pool_teardown(batch->pool);
    batch->pool = NULL;
    return CTF_OK;
  }
  ft_pool *next = pool_create(batch, workers);
  if (!next)
    return fail(fault, CTF_CAPACITY, batch, 0, no_actor, "worker pool setup failed");
  pool_teardown(batch->pool);
  batch->pool = next;
  return CTF_OK;
}

void ft_batch_free(ft_batch *batch) {
  if (!batch)
    return;
  pool_teardown(batch->pool);
  nav_cleanup(batch);
  for (unsigned w = 0; w < batch->worlds; ++w) {
    ctf_destroy(batch->arenas[w].commands);
    ctf_destroy(batch->staging[w].commands);
  }
  ft_arena_destroy(&batch->initial);
  ft_collision_free(batch->scene);
  free(batch);
}

int ft_batch_create(ft_map *map, unsigned worlds, int actors, int team, int klass, ft_batch **out,
                    ctf_fault_v1 *fault) {
  if (out)
    *out = NULL;
  if (!out || !map || !worlds || worlds > FT_BATCH_MAX_WORLDS || actors < 1 || actors > FT_PLAYERS ||
      (size_t)worlds * (unsigned)actors > SIZE_MAX / sizeof(ft_transition))
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "invalid map, dimensions or batch output");
  ft_batch *batch = calloc(1, sizeof *batch + 2 * (size_t)worlds * sizeof(ft_arena));
  if (!batch)
    return fail(fault, CTF_CAPACITY, NULL, 0, no_actor, "allocation failed");
  batch->arenas = batch->storage;
  batch->staging = batch->storage + worlds;
  batch->actors = (unsigned)actors;
  atomic_init(&batch->next_world, 0);
  int rc = ft_collision_create(map, &batch->scene, fault);
  if (rc != CTF_OK) {
    ft_batch_free(batch);
    return rc;
  }
  /* Immutable template: entity scans, spawn traces and the initial roster exactly once. */
  rc = ft_arena_init_shared(&batch->initial, map, batch->scene, actors, team, klass, fault);
  if (rc != CTF_OK) {
    ft_batch_free(batch);
    return rc;
  }
  for (unsigned w = 0; w < worlds; ++w) {
    ctf_config_v1 config = {.abi = CTF_ABI, .capacity = (uint32_t)actors};
    ctf_world *commands = NULL, *shadow = NULL;
    rc = ctf_create(&config, &commands, fault);
    if (rc != CTF_OK) {
      ft_batch_free(batch);
      return rc;
    }
    rc = ctf_create(&config, &shadow, fault);
    if (rc != CTF_OK) {
      ctf_destroy(commands);
      ft_batch_free(batch);
      return rc;
    }
    ft_arena *lane = &batch->arenas[w];
    *lane = batch->initial;
    lane->commands = commands;
    ctf_world_restart(commands, batch->initial.commands, 0);
    ft_arena *stage = &batch->staging[w];
    *stage = batch->initial;
    stage->commands = shadow;
    ctf_world_restart(shadow, batch->initial.commands, 0);
    ++batch->worlds;
  }
  *out = batch;
  return CTF_OK;
}

static void copy_lane(ft_arena *dst, const ft_arena *src) {
  ctf_world *commands = dst->commands;
  *dst = *src;
  dst->commands = commands;
  ctf_world_copy(commands, src->commands);
}

static int run_matches(ft_batch *batch, const uint8_t *active, unsigned rank, ctf_fault_v1 *fault) {
  ft_nav *nav = batch->scratch[rank];
  ctf_cmd_v1 commands[FT_PLAYERS];
  for (;;) {
    unsigned w = atomic_fetch_add_explicit(&batch->next_world, 1, memory_order_relaxed);
    if (w >= batch->worlds) return CTF_OK;
    ft_arena *arena = &batch->staging[w];
    copy_lane(arena, &batch->arenas[w]);
    nav->seed = batch->seeds[w];
    memcpy(nav->bots, batch->brains[w].actors, sizeof nav->bots);
    uint32_t start = arena->tick;
    ft_nearby nearby[FT_PLAYERS] = {0};
    if (active[w]) {
      while (!arena->winner && arena->tick - start < batch->max_ticks) {
        for (unsigned i = 0; i < batch->actors; ++i)
          ft_bot_command(nav, arena, (int)i, &commands[i]);
        int rc = ft_arena_advance(arena, commands, fault, nearby);
        if (rc != CTF_OK) return rc;
      }
    }
    memcpy(batch->pending[w].actors, nav->bots, sizeof nav->bots);
    ft_match_result row = {.advanced = arena->tick - start, .tick = arena->tick, .winner = arena->winner,
                           .red = (uint32_t)arena->score[0], .blu = (uint32_t)arena->score[1]};
    for (unsigned i = 0; i < batch->actors; ++i) {
      row.kills += arena->players[i].kills;
      row.deaths += arena->players[i].deaths;
    }
    batch->results[w] = row;
  }
}

int ft_batch_branch(ft_batch *batch, unsigned source, unsigned target, ctf_fault_v1 *fault) {
  if (!batch || source >= batch->worlds || target >= batch->worlds || source == target)
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "expected distinct source and target worlds");
  copy_lane(&batch->arenas[target], &batch->arenas[source]);
  batch->seeds[target] = batch->seeds[source];
  if (batch->nav)
    batch->brains[target] = batch->brains[source];
  return CTF_OK;
}

int ft_batch_reset_seed(ft_batch *batch, unsigned world, uint64_t seed, ctf_fault_v1 *fault) {
  if (!batch || world >= batch->worlds)
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "invalid reset world");

  ft_arena *lane = &batch->arenas[world];
  ctf_world *commands = lane->commands;
  *lane = batch->initial;
  lane->commands = commands;
  ctf_world_restart(commands, batch->initial.commands, seed);
  batch->seeds[world] = seed;
  if (batch->nav)
    batch->brains[world] = (bot_lane){0};
  return CTF_OK;
}

int ft_batch_reset(ft_batch *batch, unsigned world, ctf_fault_v1 *fault) {
  return ft_batch_reset_seed(batch, world, 0, fault);
}

int ft_batch_enable_bots(ft_batch *batch, const char *tf, ctf_fault_v1 *fault) {
  if (!batch || !tf || !*tf)
    return fail(fault, CTF_INVALID, batch, 0, no_actor, "expected batch and TF directory");
  if (batch->nav)
    return fail(fault, CTF_INVALID, batch, 0, no_actor, "NAV bots already enabled");

  ft_nav *nav = NULL;
  int rc = ft_nav_load(tf, batch->initial.map->basename, &nav, fault);
  if (rc != CTF_OK)
    return rc;
  batch->nav = batch->scratch[0] = nav;
  unsigned workers = batch->pool ? batch->pool->workers : 1;
  batch->brains = calloc(batch->worlds, sizeof(bot_lane));
  batch->pending = calloc(batch->worlds, sizeof(bot_lane));
  if (!batch->brains || !batch->pending) {
    nav_cleanup(batch);
    return fail(fault, CTF_CAPACITY, batch, 0, no_actor, "bot state allocation failed");
  }
  for (unsigned i = 1; i < workers; ++i) {
    ft_nav *copy = calloc(1, sizeof *copy);
    batch->scratch[i] = copy;
    if (!copy) {
      nav_cleanup(batch);
      return fail(fault, CTF_CAPACITY, batch, 0, no_actor, "worker NAV allocation failed");
    }
    copy->count = nav->count;
    copy->edge_count = nav->edge_count;
    copy->areas = nav->areas;
    copy->edges = nav->edges;
    if (!ft_nav_scratch(copy)) {
      nav_cleanup(batch);
      return fail(fault, CTF_CAPACITY, batch, 0, no_actor, "worker NAV allocation failed");
    }
  }
  return CTF_OK;
}

ft_observation ft_lane_observe(const ft_arena *arena, unsigned actor) {
  const ft_player *p = &arena->players[actor];
  int own = p->team - FT_RED;
  return (ft_observation){
      .x = p->body.pos.x, .y = p->body.pos.y, .z = p->body.pos.z,
      .vx = p->body.vel.x, .vy = p->body.vel.y, .vz = p->body.vel.z,
      .health = p->health, .clip = p->clip, .reserve = p->reserve,
      .carrying = arena->flags[1 - own].carrier == (int)actor,
      .own_score = arena->score[own], .enemy_score = arena->score[1 - own],
      .tick = arena->tick, .round = arena->round,
      .team = p->team, .klass = p->klass, .alive = p->health > 0, .weapon = p->weapon};
}

int ft_batch_observe(const ft_batch *batch, unsigned world, unsigned actor, ft_observation *out) {
  if (!batch || world >= batch->worlds || actor >= batch->actors || !out)
    return CTF_INVALID;
  *out = ft_lane_observe(&batch->arenas[world], actor);
  return CTF_OK;
}

int ft_batch_observations(const ft_batch *batch, ft_observation *observations, size_t count) {
  if (!batch || !observations || count != (size_t)batch->worlds * batch->actors)
    return CTF_INVALID;
  for (unsigned w = 0; w < batch->worlds; ++w)
    for (unsigned i = 0; i < batch->actors; ++i)
      observations[(size_t)w * batch->actors + i] = ft_lane_observe(&batch->arenas[w], i);
  return CTF_OK;
}

int ft_batch_camera(const ft_batch *batch, ft_camera_actor *out, size_t count) {
  _Static_assert(sizeof(ft_camera_actor) == 56, "unexpected spectator layout");
  if (!batch || !out || count != (size_t)batch->worlds * batch->actors) return CTF_INVALID;
  for (unsigned w = 0; w < batch->worlds; ++w) {
    const ft_arena *a = &batch->arenas[w];
    for (unsigned i = 0; i < batch->actors; ++i) {
      const ft_player *p = &a->players[i];
      *out++ = (ft_camera_actor){.pos = p->body.pos, .vel = p->body.vel, .yaw = p->yaw, .pitch = p->pitch,
          .shot_end = p->shot_end, .shot = p->shot_at, .hurt = p->hurt_at, .hp = (uint8_t)p->health,
          .team = (uint8_t)p->team, .klass = (uint8_t)p->klass, .flag = a->flags[FT_BLUE - p->team].carrier == (int)i};
    }
  }
  return CTF_OK;
}

int ft_batch_command(const ft_batch *batch, unsigned world, unsigned actor, ctf_cmd_v1 *zero) {
  if (!batch || world >= batch->worlds || actor >= batch->actors || !zero)
    return CTF_INVALID;
  const ft_arena *arena = &batch->arenas[world];
  if (arena->tick >= INT32_MAX)
    return CTF_CAPACITY;
  const ft_player *p = &arena->players[actor];
  *zero = (ctf_cmd_v1){.actor = p->ref,
                       .number = (int32_t)arena->tick + 1,
                       .client_tick = (int32_t)arena->tick,
                       .angles = {p->pitch, p->yaw, 0}};
  return CTF_OK;
}

int ft_batch_commands(const ft_batch *batch, ctf_cmd_v1 *commands, size_t count) {
  if (!batch || !commands || count != (size_t)batch->worlds * batch->actors)
    return CTF_INVALID;
  for (unsigned w = 0; w < batch->worlds; ++w)
    for (unsigned i = 0; i < batch->actors; ++i) {
      int rc = ft_batch_command(batch, w, i, commands + (size_t)w * batch->actors + i);
      if (rc != CTF_OK)
        return rc;
    }
  return CTF_OK;
}

static int validate(const ft_batch *batch, unsigned world, const ctf_cmd_v1 *cmds, ctf_fault_v1 *fault) {
  const ft_arena *arena = &batch->arenas[world];
  if (arena->winner)
    return fail(fault, CTF_INVALID, batch, world, no_actor, "reset terminal match before stepping");
  if (arena->tick >= INT32_MAX)
    return fail(fault, CTF_CAPACITY, batch, world, no_actor, "command sequence exhausted");
  for (unsigned i = 0; i < batch->actors; ++i) {
    const ctf_cmd_v1 *cmd = &cmds[i];
    ctf_ref expected = arena->players[i].ref;
    if (cmd->actor.index != expected.index || cmd->actor.generation != expected.generation)
      return fail(fault, CTF_STALE, batch, world, cmd->actor, "wrong command actor");
    if (cmd->number != (int32_t)arena->tick + 1)
      return fail(fault, CTF_INVALID, batch, world, cmd->actor, "wrong command number");
    if (!ft_valid_slot(cmd->weapon) || cmd->subtype != 0)
      return fail(fault, CTF_INVALID, batch, world, cmd->actor, "unknown weapon slot or subtype");
    /* Mirror ft_arena_step's angle limits; practice actions have a tighter move limit. */
    for (unsigned k = 0; k < 3; ++k) {
      if (cmd->reserved[k] || !isfinite(cmd->angles[k]) || fabsf(cmd->angles[k]) > (k == 0 ? 90 : 3600) ||
          !isfinite(cmd->move[k]) || fabsf(cmd->move[k]) > 500.0f)
        return fail(fault, CTF_INVALID, batch, world, cmd->actor, "invalid angles, movement or reserved bytes");
    }
  }
  return CTF_OK;
}

static int step_range(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, ft_transition *rows,
                      unsigned begin, unsigned end, unsigned rank, ctf_fault_v1 *fault) {
  if (batch->results) return run_matches(batch, active, rank, fault);
  for (unsigned w = begin; w < end; ++w) {
    ft_arena *arena = &batch->staging[w];
    copy_lane(arena, &batch->arenas[w]);
    size_t base = w * batch->actors;
    if (batch->job) {
      ft_nav *nav = batch->scratch[rank];
      if (nav)
        memcpy(nav->bots, batch->brains[w].actors, sizeof nav->bots);
      int rc = batch->job(batch->context, w, arena, &batch->initial, nav, fault);
      if (rc != CTF_OK) return rc;
      if (nav)
        memcpy(batch->pending[w].actors, nav->bots, sizeof nav->bots);
      continue;
    }
    if (batch->nav)
      batch->pending[w] = batch->brains[w];
    const ctf_cmd_v1 *input = cmds ? cmds + base : NULL;
    if (batch->generated) {
      ctf_cmd_v1 *output = batch->generated + base;
      if (active[w]) {
        ft_nav *nav = batch->scratch[rank];
        nav->seed = batch->seeds[w];
        memcpy(nav->bots, batch->pending[w].actors, sizeof nav->bots);
        for (unsigned i = 0; i < batch->actors; ++i)
          ft_bot_command(nav, arena, (int)i, &output[i]);
        memcpy(batch->pending[w].actors, nav->bots, sizeof nav->bots);
      } else {
        memset(output, 0, batch->actors * sizeof *output);
      }
      input = output;
    }
    ft_transition *lane = rows + base;
    for (unsigned i = 0; i < batch->actors; ++i) {
      const ft_player *p = &arena->players[i];
      lane[i] = (ft_transition){.before = ft_lane_observe(arena, i),
                                .kills = p->kills, .deaths = p->deaths, .captures = p->captures};
    }
    if (active[w]) {
      int rc = ft_arena_step(arena, input, fault);
      if (rc != CTF_OK)
        return rc;
      if (batch->nav && cmds)
        batch->pending[w] = (bot_lane){0};
    }
    /* Convert the saved counters to this tick's events, including zero for a masked lane. */
    for (unsigned i = 0; i < batch->actors; ++i) {
      const ft_player *p = &arena->players[i];
      lane[i].after = active[w] ? ft_lane_observe(arena, i) : lane[i].before;
      lane[i].kills = p->kills - lane[i].kills;
      lane[i].deaths = p->deaths - lane[i].deaths;
      lane[i].captures = p->captures - lane[i].captures;
      lane[i].terminal = arena->winner != 0;
    }
  }
  return CTF_OK;
}

static void commit_batch(ft_batch *batch) {
  ft_arena *previous = batch->arenas;
  batch->arenas = batch->staging;
  batch->staging = previous;
  if (batch->nav) {
    bot_lane *committed = batch->brains;
    batch->brains = batch->pending;
    batch->pending = committed;
  }
}

int ft_batch_transact(ft_batch *batch, ft_lane_job job, void *context, ctf_fault_v1 *fault) {
  if (fault) *fault = (ctf_fault_v1){0};
  if (!batch || !job)
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "missing lane job");
  batch->job = job;
  batch->context = context;
  int rc = step_all(batch, NULL, NULL, NULL, fault);
  batch->job = NULL;
  batch->context = NULL;
  if (rc == CTF_OK) commit_batch(batch);
  return rc;
}

/* Exactly one of cmds (external input) and generated (NAV bot output) is nonnull. */
static int step_impl(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds,
                     ctf_cmd_v1 *generated, size_t count, ft_transition *rows, ctf_fault_v1 *fault) {
  if (fault)
    *fault = (ctf_fault_v1){0};
  if (!batch || !active || !rows || count != (size_t)batch->worlds * batch->actors ||
      (cmds != NULL) == (generated != NULL))
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "invalid buffers or row count");
  if (generated && !batch->nav)
    return fail(fault, CTF_INVALID, batch, 0, no_actor, "enable NAV bots before generated steps");

  /* Reject bad input even in the last lane before touching any match or row. */
  for (unsigned w = 0; w < batch->worlds; ++w) {
    if (active[w] > 1)
      return fail(fault, CTF_INVALID, batch, w, no_actor, "active mask must contain only 0 or 1");
    if (!active[w])
      continue;
    if (cmds) {
      int rc = validate(batch, w, cmds + w * batch->actors, fault);
      if (rc != CTF_OK)
        return rc;
    } else {
      const ft_arena *arena = &batch->arenas[w];
      if (arena->winner)
        return fail(fault, CTF_INVALID, batch, w, no_actor, "reset terminal match before stepping");
      if (arena->tick >= INT32_MAX)
        return fail(fault, CTF_CAPACITY, batch, w, no_actor, "command sequence exhausted");
    }
  }

  batch->generated = generated;
  int rc = step_all(batch, active, cmds, rows, fault);
  batch->generated = NULL;
  if (rc == CTF_OK) commit_batch(batch);
  return rc;
}

int ft_batch_step(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, size_t count,
                  ft_transition *rows, ctf_fault_v1 *fault) {
  return step_impl(batch, active, cmds, NULL, count, rows, fault);
}

int ft_batch_step_bots(ft_batch *batch, const uint8_t *active, ctf_cmd_v1 *commands, size_t count,
                       ft_transition *rows, ctf_fault_v1 *fault) {
  return step_impl(batch, active, NULL, commands, count, rows, fault);
}

int ft_batch_run_bots(ft_batch *batch, const uint8_t *active, uint32_t max_ticks,
                      ft_match_result *results, size_t count, ctf_fault_v1 *fault) {
  if (fault) *fault = (ctf_fault_v1){0};
  if (!batch || !batch->nav || !active || !results || count != batch->worlds || !max_ticks)
    return fail(fault, CTF_INVALID, NULL, 0, no_actor, "expected NAV batch, one result per world and positive tick budget");
  for (unsigned w = 0; w < batch->worlds; ++w) {
    const ft_arena *arena = &batch->arenas[w];
    if (active[w] > 1) return fail(fault, CTF_INVALID, batch, w, no_actor, "active mask must contain only 0 or 1");
    if (active[w] && !arena->winner && max_ticks > (uint32_t)INT32_MAX - arena->tick)
      return fail(fault, CTF_CAPACITY, batch, w, no_actor, "command sequence would overflow");
  }
  batch->results = results;
  batch->max_ticks = max_ticks;
  atomic_store_explicit(&batch->next_world, 0, memory_order_relaxed);
  int rc = step_all(batch, active, NULL, NULL, fault);
  batch->results = NULL;
  if (rc == CTF_OK) commit_batch(batch);
  return rc;
}

static int step_all(ft_batch *batch, const uint8_t *active, const ctf_cmd_v1 *cmds, ft_transition *rows,
                    ctf_fault_v1 *fault) {
  ft_pool *pool = batch->pool;
  if (!pool)
    return step_range(batch, active, cmds, rows, 0, batch->worlds, 0, fault);

  unsigned rank = pool->workers - 1;
  pthread_mutex_lock(&pool->mutex);
  pool->active = active;
  pool->cmds = cmds;
  pool->rows = rows;
  pool->done = 0;
  ++pool->generation;
  pthread_cond_broadcast(&pool->ready);
  pthread_mutex_unlock(&pool->mutex);

  unsigned begin = batch->worlds * rank / pool->workers;
  unsigned end = batch->worlds * (rank + 1) / pool->workers;
  pool->errors[rank] = step_range(batch, active, cmds, rows, begin, end, rank, &pool->faults[rank]);

  pthread_mutex_lock(&pool->mutex);
  while (pool->done < pool->spawned)
    pthread_cond_wait(&pool->drained, &pool->mutex);
  pthread_mutex_unlock(&pool->mutex);

  /* Spans are contiguous in rank order: the first nonzero rank is the first world. */
  for (unsigned r = 0; r < pool->workers; ++r) {
    if (pool->errors[r] != CTF_OK) {
      if (fault)
        *fault = pool->faults[r];
      return pool->errors[r];
    }
  }
  return CTF_OK;
}
