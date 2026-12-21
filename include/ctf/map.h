#ifndef CTF_MAP_H
#define CTF_MAP_H

#include "ctf/ctf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  float x, y, z;
} ft_vec;
typedef struct {
  const uint8_t *data;
  size_t size;
  uint32_t version;
} ft_span;
typedef struct {
  const char *key, *value;
} ft_pair;
typedef struct {
  const ft_pair *pairs;
  size_t count;
} ft_entity;
typedef struct ft_map ft_map;
typedef struct {
  uint32_t version, revision;
  size_t bytes, entity_bytes, entities, spawns, flags, zones;
  char sha256[65];
} ft_map_info;

/* Map owns all spans/entities; views expire on close. Map is a basename without .bsp. */
int ft_map_open(const char *tf, const char *map, ft_map **out, ctf_fault_v1 *fault);
void ft_map_close(ft_map *map);
const ft_map_info *ft_map_stats(const ft_map *map);
const ft_entity *ft_map_entity(const ft_map *map, size_t index);
const char *ft_get(const ft_entity *e, const char *key);
int ft_vec_parse(const char *s, ft_vec *out);
int ft_map_lump(ft_map *map, unsigned index, ft_span *out, ctf_fault_v1 *fault);
int ft_model_bounds(ft_map *map, unsigned model, ft_vec *mins, ft_vec *maxs);

#define FT_PLAYER_MASK 0x201400bu
#define FT_SHOT_MASK 0x46004003u

typedef struct ft_collision ft_collision;
typedef struct {
  float fraction, left_solid;
  ft_vec end, normal;
  int startsolid, allsolid, brush;
  uint32_t contents;
} ft_hit;
int ft_collision_create(ft_map *map, ft_collision **out, ctf_fault_v1 *fault);
void ft_collision_free(ft_collision *c);
ft_hit ft_trace(const ft_collision *c, ft_vec start, ft_vec end, ft_vec mins, ft_vec maxs, uint32_t mask);

/* Point visibility only; may terminate at the first occluding primitive. */
int ft_clear_shot(const ft_collision *scene, ft_vec from, ft_vec to);

#ifdef __cplusplus
}
#endif

#endif
