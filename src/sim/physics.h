#ifndef FT_PHYSICS_H
#define FT_PHYSICS_H

#include "ctf/map.h"

#include <math.h>

#define DIST_EPSILON (1.0f / 32.0f)

static inline ft_vec add(ft_vec a, ft_vec b) {
  return (ft_vec){a.x + b.x, a.y + b.y, a.z + b.z};
}

static inline ft_vec sub(ft_vec a, ft_vec b) {
  return (ft_vec){a.x - b.x, a.y - b.y, a.z - b.z};
}

static inline ft_vec scale(ft_vec a, float factor) {
  return (ft_vec){a.x * factor, a.y * factor, a.z * factor};
}

static inline float dot(ft_vec a, ft_vec b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline ft_vec cross(ft_vec a, ft_vec b) {
  return (ft_vec){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

static inline ft_vec unit(ft_vec a) {
  float length = sqrtf(dot(a, a));
  return length > 0 ? scale(a, 1.0f / length) : (ft_vec){0};
}

static inline int finite_vec(ft_vec a) {
  return isfinite(a.x) && isfinite(a.y) && isfinite(a.z);
}

/* A conservative list of BVH candidates, never hits. Valid for one immutable scene. */
typedef struct {
  ft_vec lo, hi;
  unsigned count, valid, ids[64];
} ft_nearby;
int ft_flat_walk(const ft_collision *scene, ft_vec from, ft_vec to, int duck, ft_nearby *nearby);
ft_hit ft_trace_player(const ft_collision *scene, ft_vec from, ft_vec to, int duck, ft_nearby *nearby);

#endif
