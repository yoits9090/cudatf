#include "physics.h"
#include "ctf/ctf.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) && defined(__ARM_NEON) && !defined(FT_SCALAR_CLIP)
#include <arm_neon.h>
#define FT_NEON_CLIP 1
#endif

enum {
  PLANES = 1, VERTICES = 3, NODES = 5, FACES = 7, LEAVES = 10, EDGES = 12, SURFEDGES = 13,
  MODELS = 14, LEAFBRUSHES = 17, BRUSHES = 18, SIDES = 19, DISPINFO = 26, DISPVERTS = 33, DISPTRIS = 48
};

enum {
  MAX_RECORDS = 1 << 20, MAX_PRIMITIVES = 1 << 21, MAX_BSP_WORK = 1 << 26, MAX_BSP_DEPTH = 512,
  DISP_NO_HULL = 4, DISP_NO_RAY = 8, TRI_REMOVED = 32
};

typedef struct {
  const uint8_t *data;
  unsigned stride, count;
} records;

typedef struct {
  records lump[DISPTRIS + 1];
  uint8_t *visited, *selected;
  unsigned work;
} bsp;

typedef struct {
  ft_vec normal;
  float dist;
} plane;

typedef struct {
  ft_vec lo, hi;
} box;

typedef struct {
  box bounds;
  uint32_t contents;
  unsigned order;
  int brush; /* -1 for displacement surfaces */
  union {
    struct {
      ft_vec origin;
      unsigned first, count;
      unsigned flat;
    } solid;
    struct {
      ft_vec p[3];
      uint32_t flags;
      unsigned plane_count;
    } tri;
  };
} primitive;

static unsigned triangle_planes(const primitive *p, plane planes[17]);

typedef struct {
  box bounds;
  uint32_t contents;
  unsigned first, count, skip;
} branch;

struct ft_collision {
  plane *sides, *tri_planes;
  primitive *items;
  branch *tree;
  unsigned count, capacity, branches, first_tri;
  int bounded;
};

static int fail(ctf_fault_v1 *fault, int code, const char *reason) {
  if (fault) {
    *fault = (ctf_fault_v1){.code = code};
    snprintf(fault->detail, sizeof fault->detail, "collision: %s", reason);
  }
  return code;
}

static unsigned u16(const uint8_t *p) { return p[0] | (unsigned)p[1] << 8; }

static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }

static float f32(const uint8_t *p) {
  _Static_assert(sizeof(float) == 4, "BSP requires 32-bit floats");
  uint32_t bits = u32(p);
  float value;
  memcpy(&value, &bits, sizeof value);
  return value;
}

static ft_vec vec(const uint8_t *p) { return (ft_vec){f32(p), f32(p + 4), f32(p + 8)}; }

static const uint8_t *at(records r, unsigned index) { return r.data + (size_t)index * r.stride; }

static int fits(records r, uint32_t first, uint32_t count) {
  return first <= r.count && count <= r.count - first;
}

static int read_lumps(ft_map *map, records *l, ctf_fault_v1 *fault) {
  static const unsigned layout[][2] = {
      {PLANES, 20}, {NODES, 32}, {LEAVES, 32}, {MODELS, 48}, {LEAFBRUSHES, 2}, {BRUSHES, 12},
      {SIDES, 8}, {DISPINFO, 176}, {VERTICES, 12}, {EDGES, 4}, {SURFEDGES, 4}, {FACES, 56},
      {DISPVERTS, 20}, {DISPTRIS, 2}};
  for (size_t i = 0; i < sizeof layout / sizeof *layout; ++i) {
    unsigned id = layout[i][0], stride = layout[i][1];
    ft_span s;
    int rc = ft_map_lump(map, id, &s, fault);
    if (rc != CTF_OK)
      return rc;
    unsigned max_version = (id == LEAVES || id == FACES) ? 1 : 0;
    if (s.version > max_version)
      return fail(fault, CTF_UNSUPPORTED, "unsupported BSP collision lump version");
    if (id == LEAVES)
      stride = s.version ? 32 : 56;
    if ((s.size && !s.data) || s.size % stride)
      return fail(fault, CTF_INVALID, "invalid BSP lump length");
    if (s.size / stride > MAX_RECORDS)
      return fail(fault, CTF_CAPACITY, "BSP record limit exceeded");
    l[id] = (records){s.data, stride, (unsigned)(s.size / stride)};
    if (id == DISPINFO && !s.size)
      break;
  }
  if (!l[PLANES].count || !l[LEAVES].count || !l[MODELS].count)
    return fail(fault, CTF_INVALID, "missing BSP world");
  return CTF_OK;
}

static int ordered(ft_vec lo, ft_vec hi) {
  return lo.x <= hi.x && lo.y <= hi.y && lo.z <= hi.z;
}

static int bounded(ft_vec v) {
  return fabsf(v.x) <= 32768 && fabsf(v.y) <= 32768 && fabsf(v.z) <= 32768;
}

static box combine(box a, box b) {
  return (box){{fminf(a.lo.x, b.lo.x), fminf(a.lo.y, b.lo.y), fminf(a.lo.z, b.lo.z)},
               {fmaxf(a.hi.x, b.hi.x), fmaxf(a.hi.y, b.hi.y), fmaxf(a.hi.z, b.hi.z)}};
}

static int overlaps(box a, box b) { return ordered(a.lo, b.hi) && ordered(b.lo, a.hi); }

static int append(ft_collision *c, primitive p) {
  if (c->count == c->capacity) {
    if (c->capacity >= MAX_PRIMITIVES)
      return 0;
    unsigned capacity = c->capacity ? c->capacity * 2 : 1024;
    primitive *items = realloc(c->items, capacity * sizeof *items);
    if (!items)
      return 0;
    c->items = items;
    c->capacity = capacity;
  }
  p.order = c->count;
  c->items[c->count++] = p;
  return 1;
}

/* Negative children encode -1-leaf. Keep indices unsigned, including INT_MIN. */
static int valid_child(const records *l, uint32_t child) {
  return child < l[NODES].count || ~child < l[LEAVES].count;
}

/* Collect each reachable brush once. Grey means an active ancestor, black a
   completed subtree. Bound both stack use and work on aliased/corrupt data. */
static int visit(bsp *b, uint32_t child, unsigned depth) {
  const records *l = b->lump;
  if (depth > MAX_BSP_DEPTH || !b->work)
    return 0;
  --b->work;
  if (child > INT32_MAX) {
    const uint8_t *leaf = at(l[LEAVES], ~child);
    unsigned first = u16(leaf + 24), n = u16(leaf + 26);
    if (n > b->work)
      return 0;
    b->work -= n;
    for (unsigned i = 0; i < n; ++i)
      b->selected[u16(at(l[LEAFBRUSHES], first + i))] = 1;
    return 1;
  }
  if (b->visited[child])
    return b->visited[child] == 2;
  b->visited[child] = 1;
  const uint8_t *node = at(l[NODES], child);
  if (!visit(b, u32(node + 4), depth + 1) || !visit(b, u32(node + 8), depth + 1))
    return 0;
  b->visited[child] = 2;
  return 1;
}

static int validate(bsp *b, ft_collision *c) {
  const records *l = b->lump;
  for (unsigned i = 0; i < l[PLANES].count; ++i) {
    const uint8_t *p = at(l[PLANES], i);
    ft_vec n = vec(p);
    if (!finite_vec(n) || fabsf(dot(n, n) - 1) > 0.01f || !isfinite(f32(p + 12)) || u32(p + 16) > 5)
      return 0;
  }
  for (unsigned i = 0; i < l[SIDES].count; ++i) {
    const uint8_t *side = at(l[SIDES], i);
    if (u16(side) >= l[PLANES].count || u16(side + 6) > 1)
      return 0;
    const uint8_t *p = at(l[PLANES], u16(side));
    c->sides[i] = (plane){vec(p), f32(p + 12)};
  }
  for (unsigned i = 0; i < l[BRUSHES].count; ++i) {
    const uint8_t *p = at(l[BRUSHES], i);
    if (!fits(l[SIDES], u32(p), u32(p + 4)))
      return 0;
  }
  for (unsigned i = 0; i < l[LEAFBRUSHES].count; ++i)
    if (u16(at(l[LEAFBRUSHES], i)) >= l[BRUSHES].count)
      return 0;
  for (unsigned i = 0; i < l[LEAVES].count; ++i) {
    const uint8_t *p = at(l[LEAVES], i);
    if (!fits(l[LEAFBRUSHES], u16(p + 24), u16(p + 26)))
      return 0;
  }
  for (unsigned i = 0; i < l[NODES].count; ++i) {
    const uint8_t *p = at(l[NODES], i);
    if (u32(p) >= l[PLANES].count || !valid_child(l, u32(p + 4)) || !valid_child(l, u32(p + 8)))
      return 0;
  }
  for (unsigned i = 0; i < l[MODELS].count; ++i) {
    const uint8_t *p = at(l[MODELS], i);
    ft_vec lo = vec(p), hi = vec(p + 12);
    if (!valid_child(l, u32(p + 36)) || !finite_vec(lo) || !finite_vec(hi) || !ordered(lo, hi))
      return 0;
  }
  for (unsigned i = 0; i < l[NODES].count; ++i)
    if (!visit(b, i, 0))
      return 0;
  return 1;
}

/* The compiler supplies axial bevels even on sloped solids. Keep an absent
   axis unconstrained rather than culling a brush on its render bounds. */
static box brush_bounds(const plane *sides, unsigned count, ft_vec origin) {
  ft_vec lo = {-FLT_MAX, -FLT_MAX, -FLT_MAX}, hi = {FLT_MAX, FLT_MAX, FLT_MAX};
  for (unsigned i = 0; i < count; ++i) {
    ft_vec n = sides[i].normal;
    float d = sides[i].dist;
    if (n.y == 0 && n.z == 0) {
      if (n.x < 0) lo.x = d / n.x;
      else hi.x = d / n.x;
    } else if (n.x == 0 && n.z == 0) {
      if (n.y < 0) lo.y = d / n.y;
      else hi.y = d / n.y;
    } else if (n.x == 0 && n.y == 0) {
      if (n.z < 0) lo.z = d / n.z;
      else hi.z = d / n.z;
    }
  }
  return (box){add(lo, origin), add(hi, origin)};
}

static int instance(bsp *b, ft_collision *c, unsigned model, ft_vec origin, ctf_fault_v1 *fault) {
  const records *l = b->lump;
  if (l[BRUSHES].count + l[NODES].count > b->work)
    return fail(fault, CTF_CAPACITY, "BSP instance work limit");
  b->work -= l[BRUSHES].count + l[NODES].count;
  memset(b->visited, 0, l[NODES].count);
  memset(b->selected, 0, l[BRUSHES].count);
  if (!visit(b, u32(at(l[MODELS], model) + 36), 0))
    return fail(fault, CTF_INVALID, "unsafe BSP model traversal");
  for (unsigned i = 0; i < l[BRUSHES].count; ++i) {
    if (!b->selected[i])
      continue;
    const uint8_t *brush = at(l[BRUSHES], i);
    unsigned first = u32(brush), count = u32(brush + 4);
    if (!count)
      continue;
    if (count > b->work)
      return fail(fault, CTF_CAPACITY, "BSP side work limit");
    b->work -= count;
    primitive p = {.brush = (int)i, .contents = u32(brush + 8), .solid = {origin, first, count, 0}};
    p.bounds = brush_bounds(c->sides + first, count, origin);
    /* Unit axial planes in world coordinates only; no bevels or local rounding. */
    if (count == 6 && !origin.x && !origin.y && !origin.z) {
      unsigned axes = 0;
      for (unsigned j = 0; j < count; ++j) {
        ft_vec n = c->sides[first + j].normal;
        if (fabsf(n.x) == 1 && !n.y && !n.z) axes |= n.x < 0 ? 1u : 2u;
        if (fabsf(n.y) == 1 && !n.x && !n.z) axes |= n.y < 0 ? 4u : 8u;
        if (fabsf(n.z) == 1 && !n.x && !n.y) axes |= n.z < 0 ? 16u : 32u;
      }
      p.solid.flat = axes == 63 && ordered(p.bounds.lo, p.bounds.hi);
    }
    if (!append(c, p))
      return fail(fault, CTF_CAPACITY, "too many brush instances");
  }
  return CTF_OK;
}

static int entities(ft_map *map, bsp *b, ft_collision *c, ctf_fault_v1 *fault) {
  int rc = instance(b, c, 0, (ft_vec){0}, fault);
  size_t count = ft_map_stats(map)->entities;
  for (size_t i = 0; rc == CTF_OK && i < count; ++i) {
    const ft_entity *e = ft_map_entity(map, i);
    const char *name = ft_get(e, "classname");
    if (!name || strcmp(name, "func_brush"))
      continue; /* Doors are open. Triggers never contribute world solids. */
    const char *model = ft_get(e, "model"), *parent = ft_get(e, "parentname");
    const char *solid = ft_get(e, "Solidity"), *disabled = ft_get(e, "StartDisabled");
    long mode = solid ? strtol(solid, NULL, 10) : 0;
    if (!model || *model != '*' || (parent && *parent) ||
        (mode != 2 && (mode != 0 || (disabled && strtol(disabled, NULL, 10)))))
      continue;
    char *end;
    unsigned long id = strtoul(model + 1, &end, 10);
    if (*end || !id || id >= b->lump[MODELS].count)
      return fail(fault, CTF_INVALID, "invalid func_brush model");
    const char *pos = ft_get(e, "origin"), *rot = ft_get(e, "angles");
    ft_vec origin = {0}, angles = {0};
    if ((pos && ft_vec_parse(pos, &origin) != CTF_OK) || (rot && ft_vec_parse(rot, &angles) != CTF_OK))
      return fail(fault, CTF_INVALID, "invalid func_brush transform");
    if (dot(angles, angles) == 0)
      rc = instance(b, c, (unsigned)id, origin, fault);
  }
  return rc;
}

static ft_vec lerp(ft_vec a, ft_vec b, float t) { return add(a, scale(sub(b, a), t)); }

/* Rotate the parent quad so the first grid sample is at startPosition. */
static int corners(const records *l, unsigned id, ft_vec out[4]) {
  const uint8_t *info = at(l[DISPINFO], id), *world = at(l[MODELS], 0);
  unsigned face = u16(info + 36), first = u32(world + 40), count = u32(world + 44);
  ft_vec start = vec(info);
  if (!finite_vec(start) || !fits(l[FACES], first, count) || face < first || face - first >= count)
    return 0;
  const uint8_t *f = at(l[FACES], face);
  unsigned surf = u32(f + 4);
  if (u16(f + 8) != 4 || u16(f + 12) != id || !fits(l[SURFEDGES], surf, 4))
    return 0;
  ft_vec polygon[4];
  unsigned nearest = 0;
  float best = FLT_MAX;
  for (unsigned i = 0; i < 4; ++i) {
    uint32_t signed_edge = u32(at(l[SURFEDGES], surf + i));
    int reverse = signed_edge > INT32_MAX;
    uint32_t edge = reverse ? 0u - signed_edge : signed_edge;
    if (edge >= l[EDGES].count)
      return 0;
    unsigned v = u16(at(l[EDGES], edge) + 2 * reverse);
    if (v >= l[VERTICES].count)
      return 0;
    polygon[i] = vec(at(l[VERTICES], v));
    ft_vec d = sub(polygon[i], start);
    float distance = dot(d, d);
    if (!isfinite(distance))
      return 0;
    if (distance < best) {
      nearest = i;
      best = distance;
    }
  }
  for (unsigned i = 0; i < 4; ++i)
    out[i] = polygon[(nearest + i) % 4];
  return 1;
}

static ft_vec triangle_cross(const ft_vec v[3]) {
  return cross(sub(v[2], v[0]), sub(v[1], v[0]));
}

static int displacements(const records *l, ft_collision *c, ctf_fault_v1 *fault) {
  for (unsigned id = 0; id < l[DISPINFO].count; ++id) {
    const uint8_t *info = at(l[DISPINFO], id);
    unsigned vert = u32(info + 12), tag = u32(info + 16), power = u32(info + 20);
    uint32_t flags = u32(info + 24);
    flags = (flags & 0x80000000u) ? (flags & 0x7fffffffu) : 0;
    ft_vec quad[4], grid[17 * 17];
    if (power < 2 || power > 4 || !corners(l, id, quad))
      return fail(fault, CTF_INVALID, "invalid displacement face or power");
    unsigned n = 1u << power, width = n + 1;
    if (!fits(l[DISPVERTS], vert, width * width) || !fits(l[DISPTRIS], tag, 2 * n * n))
      return fail(fault, CTF_INVALID, "displacement data out of range");
    for (unsigned row = 0; row <= n; ++row) {
      ft_vec a = lerp(quad[0], quad[1], (float)row / n), b = lerp(quad[3], quad[2], (float)row / n);
      for (unsigned col = 0; col <= n; ++col) {
        const uint8_t *v = at(l[DISPVERTS], vert++);
        ft_vec p = add(lerp(a, b, (float)col / n), scale(vec(v), f32(v + 12)));
        if (!finite_vec(p))
          return fail(fault, CTF_INVALID, "non-finite displacement vertex");
        grid[row * width + col] = p;
      }
    }
    for (unsigned row = 0; row < n; ++row) {
      for (unsigned col = 0; col < n; ++col) {
        /* Source alternates diagonals in a checkerboard pattern. */
        unsigned i = row * width + col, j = i + width;
        unsigned cell[4] = {i, j, j + 1, i + 1};
        static const unsigned triangles[2][2][3] = {{{0, 1, 2}, {0, 2, 3}}, {{0, 1, 3}, {3, 1, 2}}};
        for (unsigned k = 0; k < 2; ++k) {
          if (u16(at(l[DISPTRIS], tag++)) & TRI_REMOVED)
            continue;
          primitive p = {.brush = -1, .contents = u32(info + 32)};
          p.tri.flags = flags;
          for (unsigned t = 0; t < 3; ++t) {
            ft_vec v = grid[cell[triangles[i % 2][k][t]]];
            p.tri.p[t] = v;
            p.bounds = t ? combine(p.bounds, (box){v, v}) : (box){v, v};
          }
          ft_vec normal = triangle_cross(p.tri.p);
          float squared = dot(normal, normal);
          if (squared == 0)
            continue;
          /* The box diagonal also bounds every edge cross axis used by triangle_planes. */
          ft_vec span = sub(p.bounds.hi, p.bounds.lo);
          if (!isfinite(squared) || !isfinite(dot(span, span)))
            return fail(fault, CTF_INVALID, "non-finite displacement normal");
          if (!append(c, p))
            return fail(fault, CTF_CAPACITY, "too many displacement triangles");
        }
      }
    }
  }
  return CTF_OK;
}

static float component(ft_vec v, unsigned axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

/* Flatten the static world into a single, read-only BVH. The skip link
   bypasses an entire rejected subtree, with no query stack or shared stamps. */
enum { BINS = 12 };
typedef struct { box bounds; unsigned count; } bin;

static void accumulate(bin *dst, box bounds, unsigned count) {
  if (!count) return;
  dst->bounds = dst->count ? combine(dst->bounds, bounds) : bounds;
  dst->count += count;
}

static double cost(bin b) {
  double x = (double)b.bounds.hi.x - b.bounds.lo.x;
  double y = (double)b.bounds.hi.y - b.bounds.lo.y;
  double z = (double)b.bounds.hi.z - b.bounds.lo.z;
  return b.count * (x * y + x * z + y * z);
}

static double center(const primitive *p, unsigned axis) {
  return (double)component(p->bounds.lo, axis) + component(p->bounds.hi, axis);
}

static unsigned bucket(const primitive *p, unsigned axis, double lo, double scale) {
  double value = (center(p, axis) - lo) * scale;
  return value >= BINS ? BINS - 1 : (unsigned)value;
}

/* 12-bin surface-area split on centroids. Degenerate or nonfinite axes fall
   back to the median; either way both children shrink, bounding depth. */
static unsigned partition(primitive *items, unsigned count) {
  double best = DBL_MAX, base = 0, factor = 0;
  unsigned dim = 0, cut = 0;
  for (unsigned axis = 0; axis < 3; ++axis) {
    double lo = DBL_MAX, hi = -DBL_MAX;
    for (unsigned i = 0; i < count; ++i) {
      double x = center(&items[i], axis);
      if (!isfinite(x)) { lo = hi = 0; break; }
      if (lo > x) lo = x;
      if (hi < x) hi = x;
    }
    if (lo >= hi) continue;
    double inv = BINS / (hi - lo);
    bin bins[BINS] = {0}, right[BINS] = {0}, left = {0};
    for (unsigned i = 0; i < count; ++i)
      accumulate(&bins[bucket(&items[i], axis, lo, inv)], items[i].bounds, 1);
    right[BINS - 1] = bins[BINS - 1];
    for (int i = BINS - 2; i > 0; --i) {
      right[i] = right[i + 1];
      accumulate(&right[i], bins[i].bounds, bins[i].count);
    }
    for (unsigned i = 1; i < BINS; ++i) {
      accumulate(&left, bins[i - 1].bounds, bins[i - 1].count);
      if (!left.count || !right[i].count || left.count < count / 8 || right[i].count < count / 8) continue;
      double score = cost(left) + cost(right[i]);
      if (score < best) {
        best = score;
        dim = axis;
        cut = i;
        base = lo;
        factor = inv;
      }
    }
  }
  if (!cut) return count / 2;
  unsigned left = 0;
  for (unsigned i = 0; i < count; ++i) {
    if (bucket(&items[i], dim, base, factor) < cut) {
      primitive tmp = items[left];
      items[left++] = items[i];
      items[i] = tmp;
    }
  }
  return left && left < count ? left : count / 2;
}

static void build(ft_collision *c, unsigned first, unsigned count) {
  branch *node = &c->tree[c->branches++];
  primitive *items = c->items + first;
  box bounds = items[0].bounds;
  uint32_t contents = items[0].contents;
  for (unsigned i = 1; i < count; ++i) {
    bounds = combine(bounds, items[i].bounds);
    contents |= items[i].contents;
  }
  node->bounds = bounds;
  node->contents = contents;
  if (count <= 5) {
    node->first = first;
    node->count = count;
  } else {
    unsigned left = partition(items, count);
    build(c, first, left);
    build(c, first + left, count - left);
  }
  node->skip = c->branches;
}

void ft_collision_free(ft_collision *c) {
  if (!c)
    return;
  free(c->tree);
  free(c->items);
  free(c->sides);
  free(c->tri_planes);
  free(c);
}

int ft_collision_create(ft_map *map, ft_collision **out, ctf_fault_v1 *fault) {
  if (out)
    *out = NULL;
  if (!map || !out)
    return fail(fault, CTF_INVALID, "expected map and output");
  bsp b = {.work = MAX_BSP_WORK};
  int rc = read_lumps(map, b.lump, fault);
  if (rc)
    return rc;
  ft_collision *c = calloc(1, sizeof *c);
  if (!c)
    return fail(fault, CTF_CAPACITY, "scene allocation failed");
  b.visited = calloc(b.lump[NODES].count + 1, 1);
  b.selected = calloc(b.lump[BRUSHES].count + 1, 1);
  c->sides = calloc(b.lump[SIDES].count + 1, sizeof *c->sides);
  if (!b.visited || !b.selected || !c->sides)
    rc = fail(fault, CTF_CAPACITY, "BSP allocation failed");
  else if (!validate(&b, c))
    rc = fail(fault, CTF_INVALID, "invalid BSP plane, brush, child or cycle");
  else
    rc = entities(map, &b, c, fault);
  free(b.visited);
  free(b.selected);
  if (!rc)
    c->first_tri = c->count;
  if (!rc)
    rc = displacements(b.lump, c, fault);
  /* Cache immutable displacement planes (~8.5 MiB at the cap); larger maps or
     a failed allocation keep the per-query reconstruction. */
  if (!rc && c->count > c->first_tri && c->count - c->first_tri <= 32768) {
    c->tri_planes = malloc((size_t)(c->count - c->first_tri) * 17 * sizeof(plane));
    if (c->tri_planes) {
      for (unsigned i = c->first_tri; i < c->count; ++i)
        c->items[i].tri.plane_count = triangle_planes(&c->items[i], c->tri_planes + (i - c->first_tri) * 17);
    }
  }
  if (!rc && c->count) {
    c->tree = calloc(2 * c->count, sizeof *c->tree);
    if (!c->tree)
      rc = fail(fault, CTF_CAPACITY, "BVH allocation failed");
    else
      build(c, 0, c->count);
  }
  if (!rc && c->branches) {
    c->bounded = bounded(c->tree[0].bounds.lo) && bounded(c->tree[0].bounds.hi);
    for (unsigned i = 0; i < c->count && c->bounded; ++i) {
      const primitive *p = &c->items[i];
      c->bounded = ordered(p->bounds.lo, p->bounds.hi) && (p->brush < 0 || bounded(p->solid.origin));
    }
  }
  if (rc)
    ft_collision_free(c);
  else
    *out = c;
  return rc;
}

/* Triangle vs swept box: the three box axes, non-axial edge cross axes
   and the face normal. Include the reverse face for finite overlap/exit. */
static unsigned triangle_planes(const primitive *p, plane planes[17]) {
  static const ft_vec axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  const ft_vec *v = p->tri.p;
  unsigned count = 0;
  for (int i = 2; i >= 0; --i) {
    planes[count++] = (plane){scale(axes[i], -1), -component(p->bounds.lo, i)};
    planes[count++] = (plane){axes[i], component(p->bounds.hi, i)};
  }
  for (unsigned i = 0; i < 3; ++i) {
    for (unsigned j = 0; j < 3; ++j) {
      ft_vec edge = sub(v[(j + 1) % 3], v[j]);
      ft_vec n = cross(edge, axes[i]);
      if (!component(n, (i + 1) % 3) || !component(n, (i + 2) % 3))
        continue;
      n = unit(n);
      float d = dot(n, v[j]);
      if (dot(n, v[(j + 2) % 3]) > d) {
        n = scale(n, -1);
        d = -d;
      }
      planes[count++] = (plane){n, d};
    }
  }
  ft_vec n = unit(triangle_cross(v));
  float d = dot(n, v[0]);
  planes[count++] = (plane){n, d};
  planes[count++] = (plane){scale(n, -1), -d};
  return count;
}

typedef struct {
  ft_hit hit;
  unsigned order;
  uint32_t inside;
} result;

static void clip(result *r, const primitive *p, const plane *planes, unsigned count,
                 ft_vec start, ft_vec end, box hull) {
  float enter = -1, leave = 1;
  ft_vec normal = {0};
  int end_outside = 0;
  unsigned i = 0;
#ifdef FT_NEON_CLIP
  /* Four player-hull planes at a time. Only crossing planes need division;
     process their bits in source order so equal fractions keep the same normal. */
  if (hull.lo.x == -24 && hull.lo.y == -24 && hull.lo.z == 0 && hull.hi.x == 24 && hull.hi.y == 24 &&
      (hull.hi.z == 82 || hull.hi.z == 62)) {
    _Static_assert(sizeof(plane) == 4 * sizeof(float), "packed normal and distance");
    const uint32x4_t weights = {1, 2, 4, 8};
    const float32x4_t zero = vdupq_n_f32(0);
    for (; i + 4 <= count; i += 4) {
      float lanes[16];
      memcpy(lanes, planes + i, sizeof lanes);
      float32x4x4_t m = vld4q_f32(lanes);
      float32x4_t x = m.val[0], y = m.val[1], z = m.val[2];
      float32x4_t xy = vaddq_f32(vmulq_n_f32(vabsq_f32(x), -24), vmulq_n_f32(vabsq_f32(y), -24));
      float32x4_t corner = vaddq_f32(xy, vmulq_n_f32(vminq_f32(z, zero), hull.hi.z));
      float32x4_t dist = vsubq_f32(m.val[3], corner);
      float32x4_t a = vsubq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(x, start.x), vmulq_n_f32(y, start.y)),
                                           vmulq_n_f32(z, start.z)), dist);
      float32x4_t b = vsubq_f32(vaddq_f32(vaddq_f32(vmulq_n_f32(x, end.x), vmulq_n_f32(y, end.y)),
                                           vmulq_n_f32(z, end.z)), dist);
      uint32x4_t positive_a = vcgtq_f32(a, zero), positive_b = vcgtq_f32(b, zero);
      if (vmaxvq_u32(vandq_u32(positive_a, positive_b))) return;
      unsigned bits = vaddvq_u32(vandq_u32(vorrq_u32(positive_a, positive_b), weights));
      while (bits) {
        unsigned j = (unsigned)__builtin_ctz(bits);
        bits &= bits - 1;
        float u = a[j], v = b[j];
        if (u > 0) {
          float t = fmaxf(0, (u - DIST_EPSILON) / (u - v));
          if (t > r->hit.fraction || t > leave + 0.001f) return;
          if (t > enter) {
            enter = t;
            normal = planes[i + j].normal;
          }
        } else {
          end_outside = 1;
          leave = fminf(leave, (u + DIST_EPSILON) / (u - v));
        }
      }
    }
  }
#endif
  for (; i < count; ++i) {
    ft_vec n = planes[i].normal;
    /* Minimum support, not a radius: a standing hull starts at the feet. */
    ft_vec corner = {n.x < 0 ? hull.hi.x : hull.lo.x, n.y < 0 ? hull.hi.y : hull.lo.y,
                     n.z < 0 ? hull.hi.z : hull.lo.z};
    float dist = planes[i].dist - dot(n, corner);
    float a = dot(n, start) - dist, b = dot(n, end) - dist;
    if (a > 0) {
      if (b > 0)
        return;
      float t = fmaxf(0, (a - DIST_EPSILON) / (a - b));
      if (t > enter) {
        enter = t;
        normal = n;
      }
    } else if (b > 0) {
      end_outside = 1;
      leave = fminf(leave, (a + DIST_EPSILON) / (a - b));
    }
  }

  ft_hit *hit = &r->hit;
  if (enter < 0) {
    hit->startsolid = 1;
    hit->left_solid = fmaxf(hit->left_solid, leave);
    r->inside |= p->contents;
    if (!end_outside && (!hit->allsolid || p->order < r->order)) {
      hit->allsolid = 1;
      hit->fraction = 0;
      hit->normal = (ft_vec){0};
      hit->contents = 0;
      hit->brush = p->brush;
      r->order = p->order;
    } else if (hit->fraction == 1 && p->order < r->order) {
      hit->brush = p->brush;
      r->order = p->order;
    }
    return;
  }
  if (p->brush < 0) {
    /* A ray can enter and leave a zero-thickness surface simultaneously. */
    if (dot(planes[count - 2].normal, sub(end, start)) > DIST_EPSILON || enter > leave + 0.001f)
      return;
  } else if (enter >= leave) {
    return;
  }
  /* Resolve equal fractions by source order, independent of BVH layout. */
  if (!hit->allsolid && (enter < hit->fraction || (enter == hit->fraction && p->order < r->order))) {
    hit->fraction = enter;
    hit->normal = normal;
    hit->contents = p->contents;
    hit->brush = p->brush;
    r->order = p->order;
  }
}

/* A cached set is a superset only while the complete padded sweep stays inside.
   Overflow falls back to the full tree. Keep BVH order for exact tie behavior. */
static int collect(const ft_collision *c, box sweep, ft_nearby *set) {
  if (set->valid && ordered(set->lo, sweep.lo) && ordered(sweep.hi, set->hi)) return 1;
  box region = {sub(sweep.lo, (ft_vec){28, 28, 24}), add(sweep.hi, (ft_vec){28, 28, 24})};
  set->valid = set->count = 0;
  for (unsigned i = 0; i < c->branches;) {
    const branch *node = &c->tree[i];
    if (!(node->contents & FT_PLAYER_MASK) || !overlaps(node->bounds, region)) {
      i = node->skip;
      continue;
    }
    ++i;
    for (unsigned j = 0; j < node->count; ++j) {
      unsigned id = node->first + j;
      const primitive *p = &c->items[id];
      if (!(p->contents & FT_PLAYER_MASK) || !overlaps(p->bounds, region)) continue;
      if (set->count == sizeof set->ids / sizeof set->ids[0]) return 0;
      set->ids[set->count++] = id;
    }
  }
  set->lo = region.lo;
  set->hi = region.hi;
  set->valid = 1;
  return 1;
}

/* The same padded hull bounds cover both the horizontal move and the full
   20-unit ground probe. A unique flat brush, epsilon below both endpoints,
   cannot clip the slide. Its original downward contact fraction is exactly 0. */
int ft_flat_walk(const ft_collision *c, ft_vec from, ft_vec to, int duck, ft_nearby *nearby) {
  if (!nearby || from.z != to.z || !bounded(from) || !bounded(to)) return 0;
  box region = {{fminf(from.x, to.x) - 24 - DIST_EPSILON, fminf(from.y, to.y) - 24 - DIST_EPSILON,
                 from.z - 20 - DIST_EPSILON},
                {fmaxf(from.x, to.x) + 24 + DIST_EPSILON, fmaxf(from.y, to.y) + 24 + DIST_EPSILON,
                 from.z + (duck ? 62 : 82) + DIST_EPSILON}};
  if (!collect(c, region, nearby)) return 0;
  int grounded = 0;
  for (unsigned j = 0; j < nearby->count; ++j) {
    const primitive *p = &c->items[nearby->ids[j]];
    if (!overlaps(p->bounds, region)) continue;
    if (grounded || p->brush < 0 || !p->solid.flat || from.z - p->bounds.hi.z != DIST_EPSILON ||
        region.lo.x < p->bounds.lo.x || region.hi.x > p->bounds.hi.x ||
        region.lo.y < p->bounds.lo.y || region.hi.y > p->bounds.hi.y) return 0;
    grounded = 1;
  }
  return grounded;
}

/* Only for bounded point rays. One map unit covers axial clip bias, binary32
   roundoff and the small-axis reciprocal floor. Also widen by the triangle
   leave tolerance in parameter space. Final contacts still use clip(). */
static float inverse(float d) { return copysignf(1.0f / fmaxf(fabsf(d), 0.125f), d); }
static int crosses(box bounds, ft_vec start, ft_vec inv, ft_vec margin, float limit) {
  ft_vec a = sub(sub(bounds.lo, margin), start), b = sub(add(bounds.hi, margin), start);
  float x = a.x * inv.x, y = a.y * inv.y, z = a.z * inv.z;
  float u = b.x * inv.x, v = b.y * inv.y, w = b.z * inv.z;
  float near_t = fmaxf(fminf(x, u), fmaxf(fminf(y, v), fminf(z, w)));
  float far_t = fminf(fmaxf(x, u), fminf(fmaxf(y, v), fmaxf(z, w)));
  return near_t <= limit && far_t >= 0 && near_t <= far_t;
}

/* A stationary coordinate (including -0) belongs to the caller, not the hull centre. */
static float trace_coord(float start, float delta, float fraction) {
  return fraction == 0 || delta == 0 ? start : start + delta * fraction;
}

static inline void clip_item(result *r, const ft_collision *c, const primitive *p, ft_vec begin, ft_vec end,
                             box hull, unsigned ignore) {
  if (p->brush >= 0) {
    ft_vec local_start = sub(begin, p->solid.origin), local_end = sub(end, p->solid.origin);
    clip(r, p, c->sides + p->solid.first, p->solid.count, local_start, local_end, hull);
  } else if (!(p->tri.flags & ignore)) {
    plane planes[17];
    const plane *sides = c->tri_planes ? c->tri_planes + (p->order - c->first_tri) * 17 : planes;
    unsigned count = c->tri_planes ? p->tri.plane_count : triangle_planes(p, planes);
    clip(r, p, sides, count, begin, end, hull);
  }
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline ft_hit trace(const ft_collision *c, ft_vec from, ft_vec to, ft_vec mins, ft_vec maxs,
                    uint32_t mask, int any_hit, ft_nearby *nearby) {
  result r = {.hit = {.fraction = 1, .end = to, .brush = -1}, .order = UINT32_MAX};
  if (!c || !mask || !finite_vec(from) || !finite_vec(to) || !finite_vec(mins) || !finite_vec(maxs) ||
      !ordered(mins, maxs))
    return r.hit;
  const float start[] = {from.x, from.y, from.z};
  const float delta[] = {to.x - from.x, to.y - from.y, to.z - from.z};
  const float lo[] = {mins.x, mins.y, mins.z}, hi[] = {maxs.x, maxs.y, maxs.z};
  int has_bounds = mins.x || mins.y || mins.z || maxs.x || maxs.y || maxs.z;

  /* Collapse tiny hulls to their centre for both BVH and clipping. Translate
     the supplied endpoint directly; real hulls keep foot-relative support.
     Player-cache traces and unbounded points never need the ray setup. */
  ft_vec begin = from, end = to;
  box hull = {mins, maxs};
  int point = !has_bounds;
  if (has_bounds && !nearby) {
    ctf_ray ray;
    ctf_ray_init(&ray, start, delta, lo, hi, has_bounds);
    if (ray.ray) {
      point = 1;
      begin = (ft_vec){ray.start[0], ray.start[1], ray.start[2]};
      end = sub(to, (ft_vec){ray.offset[0], ray.offset[1], ray.offset[2]});
      hull = (box){0};
    }
  }
  box sweep = combine((box){begin, begin}, (box){end, end});
  ft_vec pad = {DIST_EPSILON, DIST_EPSILON, DIST_EPSILON};
  sweep.lo = sub(add(sweep.lo, hull.lo), pad);
  sweep.hi = add(add(sweep.hi, hull.hi), pad);
  unsigned ignore = point ? DISP_NO_RAY : DISP_NO_HULL;
  if (nearby && collect(c, sweep, nearby)) {
    for (unsigned j = 0; j < nearby->count; ++j) {
      const primitive *p = &c->items[nearby->ids[j]];
      if (overlaps(p->bounds, sweep)) clip_item(&r, c, p, begin, end, hull, ignore);
    }
  } else {
    int prune = !has_bounds && c->bounded && bounded(begin) && bounded(end);
    ft_vec inv = {0}, margin = {0};
    if (prune) {
      inv = (ft_vec){inverse(delta[0]), inverse(delta[1]), inverse(delta[2])};
      margin = (ft_vec){1 + .002f * fabsf(delta[0]), 1 + .002f * fabsf(delta[1]), 1 + .002f * fabsf(delta[2])};
    }
    for (unsigned i = 0; i < c->branches;) {
      const branch *node = &c->tree[i];
      if (!(mask & node->contents) || !overlaps(node->bounds, sweep) ||
          (prune && !crosses(node->bounds, begin, inv, margin, r.hit.fraction))) {
        i = node->skip;
        continue;
      }
      ++i;
      for (unsigned j = 0; j < node->count; ++j) {
        const primitive *p = &c->items[node->first + j];
        if (!(mask & p->contents) || !overlaps(p->bounds, sweep))
          continue;
        clip_item(&r, c, p, begin, end, hull, ignore);
        if (any_hit && (r.hit.startsolid || r.hit.fraction < 1)) return r.hit;
      }
    }
  }
  r.hit.contents |= r.inside;
  float t = r.hit.fraction;
  if (t < 1)
    r.hit.end = (ft_vec){trace_coord(from.x, delta[0], t), trace_coord(from.y, delta[1], t),
                         trace_coord(from.z, delta[2], t)};
  return r.hit;
}

ft_hit ft_trace(const ft_collision *c, ft_vec from, ft_vec to, ft_vec mins, ft_vec maxs, uint32_t mask) {
  return trace(c, from, to, mins, maxs, mask, 0, NULL);
}

int ft_clear_shot(const ft_collision *scene, ft_vec from, ft_vec to) {
  if (!scene || !finite_vec(from) || !finite_vec(to)) return 0;
  ft_vec zero = {0};
  ft_hit hit = trace(scene, from, to, zero, zero, FT_SHOT_MASK, 1, NULL);
  return !hit.startsolid && !hit.allsolid && hit.fraction == 1;
}

ft_hit ft_trace_player(const ft_collision *scene, ft_vec from, ft_vec to, int duck, ft_nearby *nearby) {
  return trace(scene, from, to, (ft_vec){-24, -24, 0}, (ft_vec){24, 24, duck ? 62 : 82}, FT_PLAYER_MASK, 0, nearby);
}
