#ifndef CTF_BSP_INTERNAL_H
#define CTF_BSP_INTERNAL_H

#include "ctf/map.h"

enum { BSP_LUMPS = 64 };

typedef struct {
  size_t offset, stored;
  uint32_t version, unpacked;
  uint8_t *decoded;
} bsp_lump;

struct ft_map {
  ft_map_info info;
  uint8_t *file;
  bsp_lump lumps[BSP_LUMPS];
  size_t decoded_bytes;
  ft_entity *entities;
  ft_pair *pairs;
  char *strings;
  char basename[4096];
};

int ft_bsp_fail(ctf_fault_v1 *fault, int code, const char *format, ...);
int ft_bsp_parse_entities(ft_map *map, ft_span raw, ctf_fault_v1 *fault);

#endif
