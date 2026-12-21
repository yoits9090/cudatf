#include "nav_internal.h"

#include <float.h>
#include <lzma.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128,
               "NAV coordinates require binary32 floats");

enum {
  VPK_HEADER = 28,
  VPK_INLINE = 0x7fff,
  MAX_TREE = 64 * 1024 * 1024,
  MAX_NAV = 256 * 1024 * 1024,
  MAX_AREAS = 200000,
  MAX_REFS = 10000000
};

typedef struct {
  const uint8_t *data;
  size_t left;
} cursor;

static const uint8_t *take(cursor *r, size_t bytes) {
  if (bytes > r->left) return NULL;
  const uint8_t *p = r->data;
  r->data += bytes;
  r->left -= bytes;
  return p;
}

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static uint32_t u32(const uint8_t *p) {
  return (uint32_t)u16(p) | (uint32_t)u16(p + 2) << 16;
}

static int fault(ctf_fault_v1 *f, int code, const char *detail) {
  if (f) {
    *f = (ctf_fault_v1){.code = code};
    snprintf(f->detail, sizeof(f->detail), "%s", detail);
  }
  return code;
}

static int basename_ok(const char *name) {
  if (!name || !*name) return 0;
  for (size_t i = 0; name[i]; i++) {
    char c = name[i];
    if (i >= 255 || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
  }
  return 1;
}

static const char *word(cursor *r) {
  for (size_t i = 0; i < r->left; i++)
    if (!r->data[i]) return (const char *)take(r, i + 1);
  return NULL;
}

/* VPK v2 stores a NUL-delimited extension/directory/stem tree, not a sorted
   path array. Validate the whole tree, including any duplicate matches. */
static int find_entry(cursor tree, const char *map, uint32_t inline_size, const uint8_t **entry) {
  const char *ext, *folder, *stem;
  while ((ext = word(&tree)) && *ext) {
    while ((folder = word(&tree)) && *folder) {
      int maps = !strcmp(ext, "nav") && !strcmp(folder, "maps");
      while ((stem = word(&tree)) && *stem) {
        const uint8_t *p = take(&tree, 18);
        if (!p || u16(p + 16) != 0xffff || !take(&tree, u16(p + 4))) return CTF_INVALID;
        if (u16(p + 6) == VPK_INLINE && (uint64_t)u32(p + 8) + u32(p + 12) > inline_size)
          return CTF_INVALID;
        if (maps && !strcmp(stem, map)) {
          if (*entry) return CTF_INVALID;
          *entry = p;
        }
      }
      if (!stem) return CTF_INVALID;
    }
    if (!folder) return CTF_INVALID;
  }
  if (!ext || tree.left) return CTF_INVALID;
  return *entry ? CTF_OK : CTF_IO;
}

static int read_payload(FILE *dir, const char *tf, const uint8_t *p, uint32_t tree_size,
                        cursor *payload, ctf_fault_v1 *f) {
  uint32_t preload = u16(p + 4), chunk = u16(p + 6), length = u32(p + 12);
  uint64_t offset = u32(p + 8);
  if (length > MAX_NAV - preload || length + preload == 0)
    return fault(f, CTF_INVALID, "invalid NAV payload size");
  FILE *source = dir;
  if (chunk == VPK_INLINE) {
    offset += VPK_HEADER + tree_size;
  } else if (length) {
    char path[4096];
    int n = snprintf(path, sizeof(path), "%s/tf2_misc_%03u.vpk", tf, (unsigned)chunk);
    if (n < 0 || (size_t)n >= sizeof(path)) return fault(f, CTF_INVALID, "VPK chunk path too long");
    source = fopen(path, "rb");
    if (!source) return fault(f, CTF_IO, path);
  }

  if (length) {
    long end = fseek(source, 0, SEEK_END) ? -1 : ftell(source);
    if (end < 0 || offset + length > (uint64_t)end) {
      if (source != dir) fclose(source);
      return fault(f, CTF_INVALID, "NAV payload outside VPK data");
    }
  }
  int result = CTF_OK;
  uint8_t *data = malloc(length + preload);
  if (!data) result = fault(f, CTF_CAPACITY, "cannot allocate NAV payload");
  else {
    memcpy(data, p + 18, preload);
    if (length && (fseek(source, (long)offset, SEEK_SET) || fread(data + preload, 1, length, source) != length))
      result = fault(f, CTF_IO, "cannot read VPK NAV payload");
    else if (lzma_crc32(data, length + preload, 0) != u32(p))
      result = fault(f, CTF_MISMATCH, "NAV CRC32 mismatch");
  }
  if (source != dir) fclose(source);
  if (result) free(data);
  else *payload = (cursor){data, length + preload};
  return result;
}

static int read_directory(FILE *dir, const char *tf, const char *map, cursor *payload, ctf_fault_v1 *f) {
  uint8_t h[VPK_HEADER];
  if (fread(h, 1, sizeof(h), dir) != sizeof(h) || u32(h) != 0x55aa1234)
    return fault(f, CTF_INVALID, "invalid tf2_misc_dir.vpk header");
  if (u32(h + 4) != 2) return fault(f, CTF_UNSUPPORTED, "expected VPK v2");
  uint32_t size = u32(h + 8);
  uint64_t total = VPK_HEADER;
  for (size_t i = 8; i < sizeof(h); i += 4) total += u32(h + i);
  long end = fseek(dir, 0, SEEK_END) ? -1 : ftell(dir);
  if (!size || size > MAX_TREE || end < 0 || (uint64_t)end != total)
    return fault(f, CTF_INVALID, "invalid VPK section spans");
  uint8_t *tree = malloc(size);
  if (!tree) return fault(f, CTF_CAPACITY, "cannot allocate VPK tree");
  const uint8_t *entry = NULL;
  int result;
  if (fseek(dir, VPK_HEADER, SEEK_SET) || fread(tree, 1, size, dir) != size) {
    result = fault(f, CTF_IO, "cannot read VPK tree");
  } else {
    result = find_entry((cursor){tree, size}, map, u32(h + 12), &entry);
    if (result == CTF_IO) fault(f, result, "requested maps/<map>.nav not found in tf2_misc_dir.vpk");
    else if (result) fault(f, result, "invalid VPK tree or duplicate NAV entry");
    else result = read_payload(dir, tf, entry, size, payload, f);
  }
  free(tree);
  return result;
}

/* First pass indexes definitions. The second resolves forward references
   (including non-walk records) without retaining the large visibility lists. */
typedef struct {
  uint32_t *ids;
  uint32_t count, capacity;
} id_table;

typedef struct {
  id_table areas, ladders, spots;
  uint32_t edges;
  ft_nav *nav;
} decoder;

static int define_id(id_table *t, uint32_t id) {
  /* Unlike area and ladder IDs, hiding spot IDs can start at zero. */
  if (t->count >= MAX_REFS) return 0;
  if (t->count == t->capacity) {
    uint32_t capacity = t->capacity ? t->capacity * 2 : 128;
    uint32_t *ids = realloc(t->ids, capacity * sizeof(*ids));
    if (!ids) return 0;
    t->ids = ids;
    t->capacity = capacity;
  }
  t->ids[t->count++] = id;
  return 1;
}

static int compare_id(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return (x > y) - (x < y);
}

static int index_ids(id_table *t) {
  if (!t->count) return 1;
  qsort(t->ids, t->count, sizeof(*t->ids), compare_id);
  for (uint32_t i = 1; i < t->count; i++)
    if (t->ids[i] == t->ids[i - 1]) return 0;
  return 1;
}

static uint32_t lookup(const id_table *t, uint32_t id) {
  if (!t->count) return NAV_NONE;
  uint32_t *match = bsearch(&id, t->ids, t->count, sizeof(*t->ids), compare_id);
  return match ? (uint32_t)(match - t->ids) : NAV_NONE;
}

static float real(const uint8_t *p) {
  uint32_t bits = u32(p);
  float value;
  memcpy(&value, &bits, sizeof(value));
  return value;
}

static int finite_values(const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (!isfinite(real(p + 4 * i))) return 0;
  return 1;
}

static const uint8_t *records(cursor *r, size_t stride, uint32_t *count) {
  const uint8_t *p = take(r, 4);
  if (!p) return NULL;
  *count = u32(p);
  if (*count > MAX_REFS || *count > r->left / stride) return NULL;
  return take(r, *count * stride);
}

static int read_spots(cursor *r, decoder *d) {
  const uint8_t *p = take(r, 1);
  if (!p) return 0;
  for (int i = *p; i; i--) {
    p = take(r, 17);
    if (!p || !finite_values(p + 4, 3) || (!d->nav && !define_id(&d->spots, u32(p)))) return 0;
  }
  p = take(r, 4);
  if (!p || u32(p) > MAX_REFS || u32(p) > r->left / 11) return 0;
  for (uint32_t i = u32(p); i; i--) {
    p = take(r, 11);
    if (!p || p[4] > 3 || p[9] > 3) return 0;
    if (d->nav && (lookup(&d->areas, u32(p)) == NAV_NONE ||
                   lookup(&d->areas, u32(p + 5)) == NAV_NONE)) return 0;
    for (int j = p[10]; j; j--) {
      p = take(r, 5);
      if (!p || (d->nav && lookup(&d->spots, u32(p)) == NAV_NONE)) return 0;
    }
  }
  return 1;
}

static int read_area(cursor *r, decoder *d, uint16_t places) {
  const uint8_t *p = take(r, 40);
  if (!p) return 0;
  uint32_t id = u32(p), from = NAV_NONE;
  for (int i = 8; i < 40; i += 4)
    if (!isfinite(real(p + i)) || fabsf(real(p + i)) > 1000000.0f) return 0;
  ft_vec nw = {real(p + 8), real(p + 12), real(p + 16)};
  ft_vec se = {real(p + 20), real(p + 24), real(p + 28)};
  if (se.x < nw.x || se.y < nw.y) return 0;
  if (d->nav) {
    from = lookup(&d->areas, id);
    if (from == NAV_NONE) return 0;
    nav_area *a = &d->nav->areas[from];
    a->id = id;
    a->flags = u32(p + 4);
    a->nw = nw;
    a->se = se;
    a->ne_z = real(p + 32);
    a->sw_z = real(p + 36);
    a->center = (ft_vec){(nw.x + se.x) * 0.5f, (nw.y + se.y) * 0.5f,
                         (nw.z + se.z + a->ne_z + a->sw_z) * 0.25f};
  } else if (!id || !define_id(&d->areas, id)) return 0;

  uint32_t n;
  for (uint32_t dir = 0; dir < 4; dir++) {
    p = records(r, 4, &n);
    if (!p || n > MAX_REFS - d->edges) return 0;
    if (d->nav) {
      for (uint32_t j = 0; j < n; j++) {
        uint32_t to = lookup(&d->areas, u32(p + 4 * j));
        if (to == NAV_NONE) return 0;
        nav_area *dest = &d->nav->areas[to];
        d->nav->edges[d->edges + j] = (nav_edge){.from = from, .to = to, .next = dest->incoming, .direction = dir};
        dest->incoming = d->edges + j;
      }
    }
    d->edges += n;
  }
  if (!read_spots(r, d)) return 0;
  p = take(r, 2);
  if (!p || u16(p) > places) return 0;
  for (int dir = 0; dir < 2; dir++) {
    p = records(r, 4, &n);
    if (!p) return 0;
    if (d->nav) {
      for (uint32_t j = 0; j < n; j++)
        if (lookup(&d->ladders, u32(p + 4 * j)) == NAV_NONE) return 0;
    }
  }
  p = take(r, 24); /* occupy times and light intensities */
  if (!p || !finite_values(p, 6)) return 0;
  p = records(r, 5, &n);
  if (!p) return 0;
  if (d->nav) {
    for (uint32_t j = 0; j < n; j++)
      if (lookup(&d->areas, u32(p + 5 * j)) == NAV_NONE) return 0;
  }
  p = take(r, 8); /* inherited visibility ID and TF subversion 2 attributes */
  return p && (!d->nav || !u32(p) || lookup(&d->areas, u32(p)) != NAV_NONE);
}

static int read_graph(cursor r, decoder *d, uint16_t places, uint32_t count) {
  for (uint32_t i = 0; i < count; i++)
    if (!read_area(&r, d, places)) return 0;
  uint32_t n;
  const uint8_t *p = records(&r, 60, &n);
  if (!p || n > MAX_AREAS || r.left) return 0;
  for (uint32_t i = 0; i < n; i++, p += 60) {
    if (!finite_values(p + 4, 8) || real(p + 4) < 0 || real(p + 32) < 0 || u32(p + 36) > 3)
      return 0;
    if (!d->nav && (!u32(p) || !define_id(&d->ladders, u32(p)))) return 0;
    if (d->nav) {
      for (int j = 40; j < 60; j += 4)
        if (u32(p + j) && lookup(&d->areas, u32(p + j)) == NAV_NONE) return 0;
    }
  }
  return 1;
}

/* Keep a worker's full reverse trees within 1 MiB, even for large NAVs. */
int ft_nav_scratch(ft_nav *nav) {
  size_t tree_bytes = (size_t)nav->count * sizeof *nav->routes;
  size_t capacity = (1u << 20) / tree_bytes;
  if (!capacity) capacity = 1;
  nav->capacity = (uint32_t)(capacity > NAV_ROUTE_LIMIT ? NAV_ROUTE_LIMIT : capacity);
  nav->nodes = malloc(nav->count * sizeof *nav->nodes);
  nav->heap = malloc(nav->count * sizeof *nav->heap);
  nav->routes = malloc(nav->capacity * tree_bytes);
  return nav->nodes && nav->heap && nav->routes;
}

static int decode(cursor r, ft_nav *nav, ctf_fault_v1 *f) {
  const uint8_t *h = take(&r, 19);
  if (!h || u32(h) != 0xfeedface || h[16] > 1) return fault(f, CTF_INVALID, "invalid NAV header");
  if (u32(h + 4) != 16 || u32(h + 8) != 2) return fault(f, CTF_UNSUPPORTED, "expected NAV v16.2");
  uint16_t places = u16(h + 17);
  for (uint16_t i = 0; i < places; i++) {
    const uint8_t *p = take(&r, 2);
    size_t n = p ? u16(p) : 0;
    if (!n || n > 256 || !(p = take(&r, n)) || p[n - 1] || memchr(p, 0, n - 1))
      return fault(f, CTF_INVALID, "invalid NAV place directory");
  }
  const uint8_t *areas = take(&r, 5);
  if (!areas || areas[0] > 1 || !u32(areas + 1) || u32(areas + 1) > MAX_AREAS)
    return fault(f, CTF_INVALID, "invalid NAV area count");
  nav->count = u32(areas + 1);
  decoder d = {0};
  int result = CTF_OK;
  if (!read_graph(r, &d, places, nav->count) || !index_ids(&d.areas) ||
      !index_ids(&d.ladders) || !index_ids(&d.spots)) {
    result = fault(f, CTF_INVALID, "malformed NAV graph or duplicate ID");
    goto done;
  }
  nav->edge_count = d.edges;
  nav->areas = calloc(nav->count, sizeof(*nav->areas));
  nav->edges = calloc(d.edges, sizeof(*nav->edges));
  if (!nav->areas || (d.edges && !nav->edges) || !ft_nav_scratch(nav)) {
    result = fault(f, CTF_CAPACITY, "cannot allocate NAV graph");
    goto done;
  }
  for (uint32_t i = 0; i < nav->count; i++) nav->areas[i].incoming = NAV_NONE;
  d.nav = nav;
  d.edges = 0;
  if (!read_graph(r, &d, places, nav->count)) result = fault(f, CTF_INVALID, "unknown NAV reference");
  else ft_nav_price_edges(nav);
done:
  free(d.areas.ids);
  free(d.ladders.ids);
  free(d.spots.ids);
  return result;
}

int ft_nav_load(const char *tf, const char *map, ft_nav **out, ctf_fault_v1 *f) {
  if (out) *out = NULL;
  if (!out || !tf || !*tf || !basename_ok(map)) return fault(f, CTF_INVALID, "invalid NAV path or output");
  char path[4096];
  int n = snprintf(path, sizeof(path), "%s/tf2_misc_dir.vpk", tf);
  if (n < 0 || (size_t)n >= sizeof(path)) return fault(f, CTF_INVALID, "VPK path too long");
  FILE *dir = fopen(path, "rb");
  if (!dir) return fault(f, CTF_IO, path);
  cursor payload = {0};
  int result = read_directory(dir, tf, map, &payload, f);
  fclose(dir);
  if (result) return result;
  ft_nav *nav = calloc(1, sizeof(*nav));
  if (!nav) result = fault(f, CTF_CAPACITY, "cannot allocate NAV");
  else result = decode(payload, nav, f);
  free((void *)payload.data);
  if (result) ft_nav_free(nav);
  else {
    *out = nav;
    if (f) *f = (ctf_fault_v1){0};
  }
  return result;
}

void ft_nav_free(ft_nav *nav) {
  if (!nav) return;
  free(nav->areas);
  free(nav->edges);
  free(nav->nodes);
  free(nav->heap);
  free(nav->routes);
  free(nav);
}

size_t ft_nav_count(const ft_nav *nav) { return nav ? nav->count : 0; }
