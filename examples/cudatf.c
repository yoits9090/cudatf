/* Headless, fixed-tick batch using only the public engine API. */
#define _POSIX_C_SOURCE 200809L
#include "ctf/batch.h"

#include <errno.h>
#include <inttypes.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
  const char *directory, *map;
  unsigned worlds, bots, workers, ticks, seed, stride;
  int json;
} options;

static void help(FILE *stream) {
  fputs("CUDA TF | C11 CPU simulator\n"
        "Usage: cudatf [--worlds N] [--bots N] [--workers N] [--ticks N]\n"
        "              [--seed N] [--stride N] [--tf DIR --map NAME] [--json]\n\n"
        "  --worlds   independent matches, 1..4096 (default 64)\n"
        "  --bots     actors per match, 2..32 (default 32)\n"
        "  --workers  CPU workers including caller, 1..min(worlds,64) (default up to 4)\n"
        "  --ticks    stop at a win or this many ticks, 1..1000000 (default 512)\n"
        "  --stride   ticks per synchronized dispatch (default 64)\n"
        "  --seed     first seed, 0..2147483647 (default 1000)\n"
        "  --tf       local data directory containing maps/ and navigation archive\n"
        "  --map      map basename (default relay, generated at build time)\n"
        "  --json     print timing, checksums and one result per match\n", stream);
}

static int parse(int argc, char **argv, options *o) {
  int custom = 0;
  for (int i = 1; i < argc; ++i) {
    const char *key = argv[i];
    if (!strcmp(key, "--json")) { o->json = 1; continue; }
    if (!strcmp(key, "--help") || !strcmp(key, "-h")) { help(stdout); exit(0); }
    if (++i == argc) return 0;
    const char *value = argv[i];
    if (!strcmp(key, "--tf")) { o->directory = value; custom |= 1; continue; }
    if (!strcmp(key, "--map")) { o->map = value; custom |= 2; continue; }
    if (!*value || value[strspn(value, "0123456789")]) return 0;
    errno = 0;
    unsigned long n = strtoul(value, NULL, 10);
    if (errno || n > INT32_MAX) return 0;
    if (!strcmp(key, "--worlds") && n && n <= FT_BATCH_MAX_WORLDS) o->worlds = (unsigned)n;
    else if (!strcmp(key, "--bots") && n >= 2 && n <= FT_PLAYERS) o->bots = (unsigned)n;
    else if (!strcmp(key, "--workers") && n && n <= FT_BATCH_MAX_WORKERS) o->workers = (unsigned)n;
    else if (!strcmp(key, "--ticks") && n && n <= 1000000) o->ticks = (unsigned)n;
    else if (!strcmp(key, "--stride") && n && n <= 1000000) o->stride = (unsigned)n;
    else if (!strcmp(key, "--seed")) o->seed = (unsigned)n;
    else return 0;
  }
  if (!o->workers) o->workers = o->worlds < 4 ? o->worlds : 4;
  return o->workers <= o->worlds && (custom == 0 || custom == 3);
}

static double now(void) {
  struct timespec t;
  if (clock_gettime(CLOCK_MONOTONIC, &t)) { perror("clock_gettime"); exit(1); }
  return (double)t.tv_sec + 1.e-9 * t.tv_nsec;
}

/* Reject contradictory results before printing a benchmark. Only viewable
   actor state is hashed. This is not a serialization of the whole world. */
static int report(const options *o, const ft_map *map, const ft_match_result *rows,
                  const ft_observation *obs, double setup, double elapsed) {
  unsigned red = 0, blue = 0;
  uint64_t ticks = 0, captures = 0, kills = 0;
  for (unsigned w = 0; w < o->worlds; ++w) {
    const ft_match_result r = rows[w];
    if (!r.tick || r.tick > o->ticks || r.red > 3 || r.blu > 3 ||
        (r.red == 3 && r.blu == 3) || (!r.winner && r.tick != o->ticks) ||
        r.winner != (r.red == 3 ? FT_RED : r.blu == 3 ? FT_BLUE : 0) ||
        r.kills != r.deaths) return 1;
    for (unsigned i = 0; i < o->bots; ++i) {
      const ft_observation a = obs[w * o->bots + i];
      if (a.tick != r.tick || (a.team != FT_RED && a.team != FT_BLUE) ||
          a.own_score != (a.team == FT_RED ? r.red : r.blu) ||
          a.enemy_score != (a.team == FT_RED ? r.blu : r.red)) return 1;
    }
    red += r.winner == FT_RED;
    blue += r.winner == FT_BLUE;
    ticks += r.tick;
    captures += r.red + r.blu;
    kills += r.kills;
  }
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  if (!(elapsed > 0) || EVP_Digest(obs, sizeof(*obs) * o->worlds * o->bots,
                                  digest, &length, EVP_sha256(), NULL) != 1 || length != 32) return 1;
  if (!o->json) {
    printf("CUDA TF   /   %s   /   CPU\n"
           "%u matches × %u bots = %u actors on %u workers\n"
           "%" PRIu64 " world ticks in %.4f s  (%.0f/s)   setup %.4f s\n"
           "%u red wins   %u blue wins   %u unfinished   %" PRIu64 " captures\n",
           o->map, o->worlds, o->bots, o->worlds * o->bots, o->workers,
           ticks, elapsed, ticks / elapsed, setup, red, blue, o->worlds - red - blue, captures);
    return 0;
  }
  printf("{\"map\":\"%s\",\"map_sha256\":\"%s\",\"worlds\":%u,\"bots\":%u,"
         "\"workers\":%u,\"limit\":%u,\"stride\":%u,\"seed\":%u,"
         "\"world_ticks\":%" PRIu64 ",\"captures\":%" PRIu64 ",\"kills\":%" PRIu64 ","
         "\"red_wins\":%u,\"blue_wins\":%u,\"unfinished\":%u,"
         "\"setup_s\":%.9f,\"simulation_s\":%.9f,\"observations_sha256\":\"",
         o->map, ft_map_stats(map)->sha256, o->worlds, o->bots, o->workers, o->ticks,
         o->stride, o->seed, ticks, captures, kills, red, blue, o->worlds - red - blue, setup, elapsed);
  for (unsigned i = 0; i < length; ++i) printf("%02x", digest[i]);
  printf("\",\"matches\":[");
  for (unsigned i = 0; i < o->worlds; ++i) {
    const ft_match_result r = rows[i];
    printf("%s[%u,%u,%u,%u]", i ? "," : "", r.tick, r.red, r.blu, r.kills);
  }
  puts("]}");
  return 0;
}

int main(int argc, char **argv) {
  options o = {.directory = CUDATF_ARENA, .map = "relay", .worlds = 64, .bots = 32,
               .ticks = 512, .seed = 1000, .stride = 64};
  if (!parse(argc, argv, &o)) { help(stderr); return 2; }
  ctf_fault_v1 fault = {0};
  ft_map *map = NULL;
  ft_batch *batch = NULL;
  int rc = 1;
  double start = now();
  uint8_t *active = malloc(o.worlds);
  ft_match_result *rows = calloc(o.worlds, sizeof(*rows));
  ft_observation *obs = calloc(o.worlds * o.bots, sizeof(*obs));
  if (!active || !rows || !obs) { fputs("allocation failed\n", stderr); goto cleanup; }
  memset(active, 1, o.worlds);
  if (ft_map_open(o.directory, o.map, &map, &fault) ||
      ft_batch_create(map, o.worlds, (int)o.bots, FT_RED, 1, &batch, &fault) ||
      ft_batch_set_workers(batch, o.workers, &fault) ||
      ft_batch_enable_bots(batch, o.directory, &fault)) goto cleanup;
  for (unsigned w = 0; w < o.worlds; ++w)
    if (ft_batch_reset_seed(batch, w, (uint64_t)o.seed + w, &fault)) goto cleanup;
  double ready = now();
  for (unsigned tick = 0; tick < o.ticks;) {
    unsigned n = o.ticks - tick < o.stride ? o.ticks - tick : o.stride;
    if (ft_batch_run_bots(batch, active, n, rows, o.worlds, &fault)) goto cleanup;
    tick += n;
    unsigned playing = 0;
    for (unsigned w = 0; w < o.worlds; ++w) playing += rows[w].winner == 0;
    if (!playing) break;
  }
  double elapsed = now() - ready;
  if (ft_batch_observations(batch, obs, o.worlds * o.bots) ||
      report(&o, map, rows, obs, ready - start, elapsed)) {
    fputs("inconsistent match results or observation failure\n", stderr);
    goto cleanup;
  }
  rc = fflush(stdout) || ferror(stdout);
cleanup:
  if (fault.code) fprintf(stderr, "%s\n", fault.detail);
  ft_batch_free(batch);
  ft_map_close(map);
  free(active);
  free(rows);
  free(obs);
  return rc;
}
