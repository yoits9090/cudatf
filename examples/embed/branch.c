/* Fork a live match and give two identical players different commands. */
#include <ctf/batch.h>

#include <stdio.h>

enum { MATCHES = 2, PLAYERS = 2, COUNT = MATCHES * PLAYERS };

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s path/to/build/relay\n", argv[0]);
    return 2;
  }

  int status = 1;
  ft_map *map = NULL;
  ft_batch *batch = NULL;
  ctf_fault_v1 fault = {0};
  uint8_t active[MATCHES] = {1, 0};
  ft_match_result result[MATCHES];
  ctf_cmd_v1 commands[COUNT];
  ft_transition rows[COUNT];

  if (ft_map_open(argv[1], "relay", &map, &fault) ||
      ft_batch_create(map, MATCHES, PLAYERS, FT_RED, 1, &batch, &fault) ||
      ft_batch_enable_bots(batch, argv[1], &fault) ||
      ft_batch_run_bots(batch, active, 32, result, MATCHES, &fault) ||
      ft_batch_branch(batch, 0, 1, &fault)) goto done;

  /* The clone includes the command sequence. Get fresh commands after branching. */
  active[1] = 1;
  for (unsigned i = 0; i < 16; ++i) {
    if (ft_batch_commands(batch, commands, COUNT)) goto done;
    commands[0].move[0] = 400;
    commands[PLAYERS].move[0] = -400;
    if (ft_batch_step(batch, active, commands, COUNT, rows, &fault)) goto done;
  }

  ft_observation a = rows[0].after;
  ft_observation b = rows[PLAYERS].after;
  printf("Tick %u   forward (%0.2f, %0.2f)   reverse (%0.2f, %0.2f)\n",
         a.tick, a.x, a.y, b.x, b.y);
  if (a.tick == 48 && b.tick == 48 && (a.x != b.x || a.y != b.y)) status = 0;
done:
  if (status) fprintf(stderr, "Branch example failed. %s\n", fault.detail);
  ft_batch_free(batch);
  ft_map_close(map);
  return status;
}
