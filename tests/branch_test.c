#include "ctf/batch.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "branch_test:%d: %s (%s)\n", __LINE__, #expr, fault.detail); \
  goto done; \
} } while (0)

enum { ACTORS = 32, WORLDS = 3 };
typedef ft_observation lane[ACTORS];

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  ctf_fault_v1 fault = {0};
  ft_map *map = NULL;
  ft_batch *batch = NULL;
  ft_match_result result[WORLDS];
  ft_observation obs[WORLDS * ACTORS];
  lane saved;
  uint8_t mask[WORLDS] = {1, 1, 1};
  int rc = 1;

  CHECK(!ft_map_open(argv[1], "relay", &map, &fault));
  CHECK(!ft_batch_create(map, WORLDS, ACTORS, FT_RED, 1, &batch, &fault));
  CHECK(!ft_batch_set_workers(batch, 3, &fault));
  CHECK(!ft_batch_enable_bots(batch, argv[1], &fault));
  for (unsigned i = 0; i < WORLDS; ++i)
    CHECK(!ft_batch_reset_seed(batch, i, 1000 + i, &fault));
  CHECK(!ft_batch_run_bots(batch, mask, 250, result, WORLDS, &fault));
  CHECK(!ft_batch_observations(batch, obs, WORLDS * ACTORS));
  CHECK(memcmp(obs, obs + ACTORS, sizeof(lane)));
  memcpy(saved, obs + 2 * ACTORS, sizeof(lane));

  CHECK(ft_batch_branch(batch, 0, 0, &fault) == CTF_INVALID);
  CHECK(ft_batch_branch(batch, 0, WORLDS, &fault) == CTF_INVALID);
  CHECK(!ft_batch_branch(batch, 0, 1, &fault));
  mask[2] = 0;
  for (int i = 0; i < 8; ++i) {
    CHECK(!ft_batch_run_bots(batch, mask, 56, result, WORLDS, &fault));
    CHECK(!ft_batch_observations(batch, obs, WORLDS * ACTORS));
    CHECK(!memcmp(obs, obs + ACTORS, sizeof(lane)));
    CHECK(!memcmp(saved, obs + 2 * ACTORS, sizeof(lane)));
    CHECK(result[2].advanced == 0 && result[2].tick == 250);
  }

  CHECK(!ft_batch_reset_seed(batch, 1, 2000, &fault));
  CHECK(!ft_batch_run_bots(batch, mask, 1, result, WORLDS, &fault));
  CHECK(result[0].tick == 699 && result[1].tick == 1 && result[2].tick == 250);
  CHECK(!ft_batch_run_bots(batch, mask, 40000, result, WORLDS, &fault));
  CHECK(result[0].winner && result[1].winner && !result[2].winner);
  CHECK(!ft_batch_observations(batch, obs, WORLDS * ACTORS));
  memcpy(saved, obs, sizeof(lane));
  mask[2] = 1;
  CHECK(!ft_batch_run_bots(batch, mask, 50, result, WORLDS, &fault));
  CHECK(!result[0].advanced && !result[1].advanced && result[2].advanced == 50);
  CHECK(!ft_batch_observations(batch, obs, WORLDS * ACTORS));
  CHECK(!memcmp(saved, obs, sizeof(lane)));
  rc = 0;
done:
  ft_batch_free(batch);
  ft_map_close(map);
  return rc;
}
