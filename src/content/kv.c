#include "bsp_internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c; }

static int ascii_equal(const char *a, const char *b) {
  if (!a || !b)
    return 0;
  while (*a && lower(*a) == lower(*b)) {
    a++;
    b++;
  }
  return *a == *b;
}

const char *ft_get(const ft_entity *e, const char *key) {
  if (e && e->pairs && key) {
    for (size_t i = 0; i < e->count; i++)
      if (ascii_equal(e->pairs[i].key, key))
        return e->pairs[i].value;
  }
  return NULL;
}

int ft_vec_parse(const char *s, ft_vec *out) {
  if (!s || !out)
    return CTF_INVALID;
  float v[3];
  for (unsigned i = 0; i < 3; i++) {
    while (space(*s))
      s++;
    char *end;
    errno = 0;
    v[i] = strtof(s, &end);
    if (end == s || errno == ERANGE || !isfinite(v[i]) || (*end && !space(*end)))
      return CTF_INVALID;
    s = end;
  }
  while (space(*s))
    s++;
  if (*s)
    return CTF_INVALID;
  *out = (ft_vec){v[0], v[1], v[2]};
  return CTF_OK;
}

/* BSP entities are anonymous, flat KV blocks, not recursive script KeyValues. */
enum { MAX_ENTITIES = 8192, MAX_PAIRS = 1000000 };
enum { BAD_TOKEN = -1, END = 0, ATOM = 1 };

typedef struct {
  const char *cursor;
  char *strings;
  size_t bytes, pairs, entities;
} parser;

static void emit(parser *p, char c) {
  if (p->strings)
    p->strings[p->bytes] = c;
  p->bytes++;
}

static int token(parser *p, const char **value) {
  const char *s = p->cursor;
  for (;;) {
    while (space(*s))
      s++;
    if (s[0] == '/' && s[1] == '/') {
      s += 2;
      while (*s && *s != '\r' && *s != '\n')
        s++;
    } else if (s[0] == '/' && s[1] == '*') {
      const char *end = strstr(s + 2, "*/");
      if (!end)
        return BAD_TOKEN;
      s = end + 2;
    } else {
      break;
    }
  }
  if (!*s)
    return END;
  if (*s == '{' || *s == '}') {
    p->cursor = s + 1;
    return *s;
  }

  *value = p->strings ? p->strings + p->bytes : NULL;
  if (*s == '"') {
    s++;
    while (*s && *s != '"') {
      /* Only an escaped quote is special. Paths, including \n and \t,
         and doubled backslashes must not become C escapes. */
      if (*s == '\\' && s[1] == '"')
        s++;
      else if (*s == '\\' && s[1] == '\\')
        emit(p, *s++);
      emit(p, *s++);
    }
    if (!*s)
      return BAD_TOKEN;
    s++;
  } else {
    while (*s && !space(*s) && *s != '{' && *s != '}' && *s != '"')
      emit(p, *s++);
  }
  emit(p, '\0');
  p->cursor = s;
  return ATOM;
}

static int blocks(parser *p, ft_map *map, ctf_fault_v1 *fault) {
  const char *start = p->cursor;
  const char *key, *value;
  int kind;
  while ((kind = token(p, &key)) != END) {
    if (kind != '{')
      return ft_bsp_fail(fault, CTF_INVALID, "BSP lump 0: expected entity at byte %zu", (size_t)(p->cursor - start));
    if (p->entities == MAX_ENTITIES)
      return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump 0: more than %d entities", MAX_ENTITIES);
    size_t first = p->pairs;
    while ((kind = token(p, &key)) != '}') {
      if (kind != ATOM || token(p, &value) != ATOM)
        return ft_bsp_fail(fault, CTF_INVALID, "BSP lump 0: incomplete or malformed entity %zu at byte %zu",
                           p->entities, (size_t)(p->cursor - start));
      if (p->pairs == MAX_PAIRS)
        return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump 0: more than %d pairs", MAX_PAIRS);
      if (map)
        map->pairs[p->pairs] = (ft_pair){key, value};
      p->pairs++;
    }
    if (map) {
      ft_entity *e = &map->entities[p->entities];
      e->count = p->pairs - first;
      e->pairs = e->count ? map->pairs + first : NULL;
      const char *name = ft_get(e, "classname");
      if (ascii_equal(name, "info_player_teamspawn"))
        map->info.spawns++;
      else if (ascii_equal(name, "item_teamflag"))
        map->info.flags++;
      else if (ascii_equal(name, "func_capturezone"))
        map->info.zones++;
    }
    p->entities++;
  }
  if (!p->entities)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump 0: no entity blocks");
  return CTF_OK;
}

int ft_bsp_parse_entities(ft_map *map, ft_span raw, ctf_fault_v1 *fault) {
  if (!raw.size || raw.data[raw.size - 1])
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump 0: missing entity text terminator");
  size_t length = raw.size;
  while (length && !raw.data[length - 1])
    length--;
  if (memchr(raw.data, 0, length))
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump 0: data after entity text terminator");
  const char *text = (const char *)raw.data;
  if (length >= 3 && !memcmp(text, "\xef\xbb\xbf", 3))
    text += 3;

  /* Validate and measure first. Pointers into the exact-sized arrays never
     need rebasing, and the original decoded lump stays byte-for-byte intact. */
  parser count = {.cursor = text};
  int status = blocks(&count, NULL, fault);
  if (status)
    return status;
  map->entities = calloc(count.entities, sizeof *map->entities);
  if (count.pairs) {
    map->pairs = calloc(count.pairs, sizeof *map->pairs);
    map->strings = malloc(count.bytes);
  }
  if (!map->entities || (count.pairs && (!map->pairs || !map->strings)))
    return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump 0: cannot allocate entity records");
  map->info.entity_bytes = raw.size;
  map->info.entities = count.entities;
  parser fill = {.cursor = text, .strings = map->strings};
  return blocks(&fill, map, fault);
}
