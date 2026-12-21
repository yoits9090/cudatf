#ifndef FT_NAV_INTERNAL_H
#define FT_NAV_INTERNAL_H

#include "ctf/arena.h"

#define NAV_NONE UINT32_MAX

enum { NAV_ROUTE_LIMIT = 256 };

typedef struct {
  ft_vec nw, se, center;
  float ne_z, sw_z;
  uint32_t id, flags, incoming;
} nav_area;

/* Incoming lists let a single reverse search find a route from any spawn
   without ever turning a one-way drop into a climb. */
typedef struct {
  uint32_t from, to, next, direction;
  float cost, detour_cost;
  ft_vec portal;
  float room;
} nav_edge;

typedef struct {
  float cost;
  uint32_t slot;
} nav_node;

typedef struct {
  uint32_t goal, area, blocked;
  ft_vec objective, checkpoint, aim;
  uint32_t expected_tick, check_tick, escape_until, next_shot, acquired;
  int target, attempts, holding_mid;
  uint32_t cached_area, cached_goal, cached_blocked, cached_edge;
  float lane, lateral, pace;
  unsigned duty;
} bot_state;

struct ft_nav {
  uint32_t count, edge_count;
  nav_area *areas;
  nav_edge *edges;
  nav_node *nodes;
  uint32_t *heap, *routes;
  bot_state bots[FT_PLAYERS];
  uint32_t goals[NAV_ROUTE_LIMIT], blocked[NAV_ROUTE_LIMIT], capacity, used, cursor;
  ft_vec positions[64];
  uint32_t nearest_area[64], nearest_used, nearest_cursor;
  uint64_t seed;
};

int ft_nav_scratch(ft_nav *nav);
void ft_nav_price_edges(ft_nav *nav);

#endif
