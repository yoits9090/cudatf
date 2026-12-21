#include "ctf/batch.h"

#include <math.h>
#include <stdio.h>

enum { WORLDS = 3, ACTORS = 2, ROWS = WORLDS * ACTORS };

static int same(const ft_observation *a, const ft_observation *b) {
  return a->x == b->x && a->y == b->y && a->z == b->z &&
         a->vx == b->vx && a->vy == b->vy && a->vz == b->vz &&
         a->health == b->health && a->clip == b->clip && a->reserve == b->reserve &&
         a->carrying == b->carrying && a->own_score == b->own_score && a->enemy_score == b->enemy_score &&
         a->tick == b->tick && a->round == b->round && a->team == b->team &&
         a->klass == b->klass && a->alive == b->alive && a->weapon == b->weapon;
}

#define CHECK(expr) do {                                                                               \
  if (!(expr)) {                                                                                       \
    fprintf(stderr, "batch_test:%d frame %u: %s failed (%s)\n", __LINE__, frame, #expr, fault.detail); \
    goto cleanup;                                                                                      \
  }                                                                                                    \
} while (0)

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s DIRECTORY MAP\n", argv[0]);
    return 2;
  }

  int result = 1;
  unsigned frame = 0;
  ft_map *map = NULL;
  ft_batch *batch = NULL, *wide = NULL, *single[WORLDS] = {0};
  ctf_fault_v1 fault = {0};
  uint32_t ticks[WORLDS] = {0};
  CHECK(ft_map_open(argv[1], argv[2], &map, &fault) == CTF_OK);
  CHECK(ft_batch_create(map, 0, ACTORS, FT_BLUE, 9, &batch, &fault) == CTF_INVALID);
  CHECK(ft_batch_create(map, FT_BATCH_MAX_WORLDS + 1, ACTORS, FT_BLUE, 9, &batch, &fault) == CTF_INVALID);
  CHECK(ft_batch_create(map, WORLDS, ACTORS, FT_BLUE, 9, &batch, &fault) == CTF_OK);
  {
    ft_camera_actor snapshot[ROWS];
    CHECK(ft_batch_camera(batch, snapshot, ROWS - 1) == CTF_INVALID);
    CHECK(ft_batch_camera(batch, NULL, ROWS) == CTF_INVALID);
    CHECK(ft_batch_camera(batch, snapshot, ROWS) == CTF_OK);
    for (int i = 0; i < ROWS; ++i) {
      ft_observation obs;
      CHECK(ft_batch_observe(batch, i / ACTORS, i % ACTORS, &obs) == CTF_OK);
      CHECK(!obs.tick && snapshot[i].team == obs.team && snapshot[i].klass == obs.klass);
      CHECK(snapshot[i].hp == obs.health && !snapshot[i].flag);
      CHECK(snapshot[i].pos.x == obs.x && snapshot[i].pos.y == obs.y && snapshot[i].pos.z == obs.z);
    }
  }
  for (unsigned w = 0; w < WORLDS; ++w)
    CHECK(ft_batch_create(map, 1, ACTORS, FT_BLUE, 9, &single[w], &fault) == CTF_OK);

  for (; frame < 60; ++frame) {
    uint8_t active[WORLDS] = {1, frame % 3 != 1, frame % 4 != 2};
    ctf_cmd_v1 cmds[ROWS];
    ft_transition rows[ROWS];
    ft_observation before[ROWS];

    if (frame == 30) {
      CHECK(ft_batch_reset(batch, 1, &fault) == CTF_OK);
      /* Compare the reset to a fresh match, leaving both neighbours running. */
      ft_batch_free(single[1]);
      single[1] = NULL;
      CHECK(ft_batch_create(map, 1, ACTORS, FT_BLUE, 9, &single[1], &fault) == CTF_OK);
      ticks[1] = 0;
    }

    for (unsigned w = 0; w < WORLDS; ++w) {
      for (unsigned i = 0; i < ACTORS; ++i) {
        unsigned k = w * ACTORS + i;
        ft_observation isolated;
        CHECK(ft_batch_observe(batch, w, i, &before[k]) == CTF_OK);
        CHECK(ft_batch_observe(single[w], 0, i, &isolated) == CTF_OK);
        CHECK(same(&before[k], &isolated) && before[k].tick == ticks[w]);
        CHECK(before[k].team == (i ? FT_RED : FT_BLUE) && before[k].klass == (i ? 1 : 9));
        ctf_cmd_v1 *cmd = &cmds[k];
        CHECK(ft_batch_command(batch, w, i, cmd) == CTF_OK);
        CHECK(cmd->number == (int32_t)ticks[w] + 1 && cmd->client_tick == (int32_t)ticks[w]);
        CHECK(!cmd->buttons && !cmd->move[0] && !cmd->move[1] && !cmd->move[2]);
        float pitch = 2.0f + i, yaw = 45.0f * k;
        if (ticks[w])
          CHECK(cmd->angles[0] == pitch && cmd->angles[1] == yaw);
        cmd->angles[0] = active[w] ? pitch : NAN; /* An inactive command must never be admitted. */
        cmd->angles[1] = yaw;
        cmd->move[0] = i ? -250.0f : 500.0f;
        cmd->move[1] = 50.0f * w;
        cmd->buttons = (frame + k) % 11 == 0 ? CTF_JUMP : CTF_ATTACK;
      }
    }

    if (frame == 12) {
      /* A rejection in the last lane must not consume any earlier command. */
      ctf_cmd_v1 *last = &cmds[ROWS - 1], valid = *last;
      last->actor = cmds[ROWS - 2].actor;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_STALE);
      *last = valid;
      ++last->actor.generation;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_STALE);
      *last = valid;
      ++last->number;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->angles[0] = 91.0f;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->angles[1] = NAN;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->angles[2] = -3601.0f;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->move[1] = -501.0f;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->move[2] = NAN;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->reserved[2] = 1;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->weapon = 5;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      last->subtype = 1;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      *last = valid;
      CHECK(ft_batch_step(batch, active, cmds, ROWS - 1, rows, &fault) == CTF_INVALID);
      CHECK(ft_batch_step(batch, active, cmds, ROWS + 1, rows, &fault) == CTF_INVALID);
      active[2] = 2;
      CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_INVALID);
      active[2] = 1;
      CHECK(ft_batch_reset(batch, WORLDS, &fault) == CTF_INVALID);
      for (unsigned k = 0; k < ROWS; ++k) {
        ft_observation current;
        CHECK(ft_batch_observe(batch, k / ACTORS, k % ACTORS, &current) == CTF_OK);
        CHECK(same(&current, &before[k]));
      }
    }

    CHECK(ft_batch_step(batch, active, cmds, ROWS, rows, &fault) == CTF_OK);
    for (unsigned w = 0; w < WORLDS; ++w) {
      ft_transition replay[ACTORS];
      if (active[w]) {
        CHECK(ft_batch_step(single[w], &active[w], cmds + w * ACTORS, ACTORS, replay, &fault) == CTF_OK);
        ++ticks[w];
      }
      for (unsigned i = 0; i < ACTORS; ++i) {
        unsigned k = w * ACTORS + i;
        const ft_transition *row = &rows[k];
        ft_observation current;
        CHECK(ft_batch_observe(batch, w, i, &current) == CTF_OK);
        CHECK(same(&row->before, &before[k]) && same(&row->after, &current));
        CHECK(current.tick == ticks[w]);
        if (active[w]) {
          CHECK(same(&row->before, &replay[i].before) && same(&row->after, &replay[i].after));
          CHECK(row->kills == replay[i].kills && row->deaths == replay[i].deaths &&
                row->captures == replay[i].captures && row->terminal == replay[i].terminal);
        } else {
          CHECK(same(&row->before, &row->after));
          CHECK(!row->kills && !row->deaths && !row->captures && !row->terminal);
        }
      }
    }
  }
  /* 64-world smoke on one shared collision scene. */
  CHECK(ft_batch_create(map, 64, 2, FT_BLUE, 9, &wide, &fault) == CTF_OK);
  CHECK(ft_batch_reset(wide, 0, &fault) == CTF_OK);
  ft_observation other;
  CHECK(ft_batch_observe(wide, 63, 1, &other) == CTF_OK);
  CHECK(other.alive && other.clip == 12 && other.tick == 0);
  result = 0;
cleanup:
  ft_batch_free(wide);
  for (unsigned w = 0; w < WORLDS; ++w)
    ft_batch_free(single[w]);
  ft_batch_free(batch);
  ft_map_close(map);
  return result;
}
