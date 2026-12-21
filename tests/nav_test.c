#include "../src/bot/nav_internal.h"

#include <stdio.h>

static int check_graph(const ft_nav *nav) {
  if (ft_nav_count(nav) != 1137 || nav->edge_count != 4220) return 0;
  const nav_area *first = &nav->areas[0];
  if (first->id != 1 || first->nw.x != -1200 || first->nw.y != 1700 ||
      first->se.x != -825 || first->se.y != 2075 || first->center.z != 256.03125f) return 0;
  uint32_t linked = 0;
  for (uint32_t i = 0; i < nav->count; i++) {
    for (uint32_t j = nav->areas[i].incoming; j != NAV_NONE; j = nav->edges[j].next)
      if (j >= nav->edge_count || nav->edges[j].to != i || ++linked > nav->edge_count) return 0;
  }
  if (linked != nav->edge_count) return 0;
  /* The southern drop is a directed connection, not a two-way stair. */
  int drop = 0;
  for (uint32_t i = 0; i < nav->edge_count; i++) {
    nav_edge e = nav->edges[i];
    if (e.from >= nav->count || e.to >= nav->count || e.direction >= 4) return 0;
    uint32_t a = nav->areas[e.from].id, b = nav->areas[e.to].id;
    if (a == 3882 && b == 3268 && e.direction == 2) drop++;
    if (a == 3268 && b == 3882) return 0;
  }
  return drop == 1;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s TF_DIRECTORY\n", argv[0]);
    return 2;
  }
  ft_nav *nav = NULL;
  ctf_fault_v1 f = {0};
  if (ft_nav_load(argv[1], "ctf_2fort", &nav, &f)) {
    fprintf(stderr, "ctf_2fort: %s\n", f.detail);
    return 1;
  }
  int valid = check_graph(nav);
  printf("ctf_2fort: %zu NAV areas, %u directed connections\n", ft_nav_count(nav), (unsigned)nav->edge_count);
  ft_nav_free(nav);
  if (!valid) return 1;

  const char *bad[] = {"", "../ctf_2fort", "maps/ctf_2fort", "ctf_2fort.nav", "..\\ctf_2fort", "/ctf_2fort"};
  for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
    if (ft_nav_load(argv[1], bad[i], &nav, &f) != CTF_INVALID || nav || f.code != CTF_INVALID) {
      fprintf(stderr, "invalid map basename not rejected: %s\n", bad[i]);
      return 1;
    }
  }
  if (ft_nav_load(argv[1], "not_a_real_nav_map", &nav, &f) != CTF_IO || nav || !f.detail[0]) return 1;
  return 0;
}
