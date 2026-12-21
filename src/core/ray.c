#include "ctf/ctf.h"

static float square_length(const float *v) { return v[0] * v[0] + v[1] * v[1] + v[2] * v[2]; }

void ctf_ray_init(ctf_ray *out, const float start[3], const float delta[3], const float mins[3],
                  const float maxs[3], int hull) {
  float extents[3] = {0};
  for (int axis = 0; axis < 3; axis++) {
    const float offset = hull ? (mins[axis] + maxs[axis]) * 0.5f : 0.0f;
    extents[axis] = hull ? (maxs[axis] - mins[axis]) * 0.5f : 0.0f;
    out->start[axis] = hull ? start[axis] + offset : start[axis];
    out->delta[axis] = delta[axis];
    out->offset[axis] = hull ? -offset : 0.0f;
    out->extents[axis] = extents[axis];
  }
  out->ray = !hull || square_length(extents) < 1e-6;
  out->swept = square_length(delta) != 0.0f;
}
