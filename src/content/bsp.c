#include "bsp_internal.h"

#include <errno.h>
#include <lzma.h>
#include <math.h>
#include <openssl/evp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

enum {
  HEADER_BYTES = 1036,
  LZMA_HEADER_BYTES = 17,
  RANGE_CODER_BYTES = 5,
  MAX_FILE_BYTES = 512 * 1024 * 1024,
  MAX_DECODED_BYTES = 512 * 1024 * 1024,
  MAX_ENTITY_BYTES = 16 * 1024 * 1024,
  MAX_DICT_BYTES = 64 * 1024 * 1024
};

int ft_bsp_fail(ctf_fault_v1 *fault, int code, const char *format, ...) {
  if (fault) {
    *fault = (ctf_fault_v1){.code = code};
    va_list args;
    va_start(args, format);
    vsnprintf(fault->detail, sizeof fault->detail, format, args);
    va_end(args);
  }
  return code;
}

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int read_file(ft_map *map, FILE *file, ctf_fault_v1 *fault) {
  if (fseek(file, 0, SEEK_END))
    return ft_bsp_fail(fault, CTF_IO, "BSP: cannot seek to end of file");
  long bytes = ftell(file);
  if (bytes < 0 || fseek(file, 0, SEEK_SET))
    return ft_bsp_fail(fault, CTF_IO, "BSP: cannot determine file size or rewind");
  if (bytes < HEADER_BYTES)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP: truncated header (%ld bytes)", bytes);
  if (bytes > MAX_FILE_BYTES)
    return ft_bsp_fail(fault, CTF_CAPACITY, "BSP: file exceeds %d bytes", MAX_FILE_BYTES);

  /* One owned snapshot backs both the digest and all lazy reads, even if the file changes. */
  size_t size = (size_t)bytes;
  map->file = malloc(size);
  if (!map->file)
    return ft_bsp_fail(fault, CTF_CAPACITY, "BSP: cannot allocate %zu file bytes", size);
  if (fread(map->file, 1, size, file) != size || fgetc(file) != EOF || ferror(file))
    return ft_bsp_fail(fault, CTF_IO, "BSP: read failure or changed file size");
  map->info.bytes = size;
  return CTF_OK;
}

static int directory(ft_map *map, ctf_fault_v1 *fault) {
  const uint8_t *header = map->file;
  if (memcmp(header, "VBSP", 4))
    return ft_bsp_fail(fault, CTF_INVALID, "BSP: missing VBSP signature");
  map->info.version = le32(header + 4);
  if (map->info.version != 20)
    return ft_bsp_fail(fault, CTF_UNSUPPORTED, "BSP: expected version 20, got %u", map->info.version);
  map->info.revision = le32(header + HEADER_BYTES - 4);
  for (unsigned i = 0; i < BSP_LUMPS; i++) {
    const uint8_t *entry = header + 8 + i * 16;
    bsp_lump *l = &map->lumps[i];
    l->offset = le32(entry);
    l->stored = le32(entry + 4);
    l->version = le32(entry + 8);
    l->unpacked = le32(entry + 12);
    if (l->offset > map->info.bytes || l->stored > map->info.bytes - l->offset)
      return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: span %zu+%zu outside file", i, l->offset, l->stored);
    if (l->unpacked > MAX_DECODED_BYTES)
      return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump %u: excessive decoded size %u", i, l->unpacked);
    if (!l->stored) {
      if (l->unpacked)
        return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: missing compressed bytes", i);
      continue;
    }
    if (l->offset < HEADER_BYTES)
      return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: overlaps header", i);
    for (unsigned j = 0; j < i; j++) {
      const bsp_lump *other = &map->lumps[j];
      if (other->stored && other->offset < l->offset + l->stored && l->offset < other->offset + other->stored)
        return ft_bsp_fail(fault, CTF_INVALID, "BSP lumps %u and %u overlap", j, i);
    }
  }
  return CTF_OK;
}

static int digest(ft_map *map, ctf_fault_v1 *fault) {
  static const char hex[] = "0123456789abcdef";
  unsigned char hash[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  if (!EVP_Digest(map->file, map->info.bytes, hash, &length, EVP_sha256(), NULL) || length != 32)
    return ft_bsp_fail(fault, CTF_IO, "BSP: SHA256 digest failed");
  for (unsigned i = 0; i < length; i++) {
    map->info.sha256[2 * i] = hex[hash[i] >> 4];
    map->info.sha256[2 * i + 1] = hex[hash[i] & 15];
  }
  map->info.sha256[2 * length] = '\0';
  return CTF_OK;
}

static int decode(ft_map *map, unsigned index, ctf_fault_v1 *fault) {
  bsp_lump *l = &map->lumps[index];
  const uint8_t *p = map->file + l->offset;
  if (l->stored < LZMA_HEADER_BYTES || memcmp(p, "LZMA", 4))
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: missing Source LZMA header", index);
  uint32_t actual = le32(p + 4), compressed = le32(p + 8);
  if (!actual || (l->unpacked && l->unpacked != actual) ||
      compressed < RANGE_CODER_BYTES || compressed != l->stored - LZMA_HEADER_BYTES)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: inconsistent Source LZMA sizes", index);
  if (actual > MAX_DECODED_BYTES - map->decoded_bytes || (index == 0 && actual > MAX_ENTITY_BYTES))
    return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump %u: LZMA output exceeds byte budget", index);

  lzma_options_lzma options = {0};
  options.lc = p[12] % 9;
  options.lp = p[12] / 9 % 5;
  options.pb = p[12] / 45;
  options.dict_size = le32(p + 13);
  if (options.lc + options.lp > LZMA_LCLP_MAX || options.pb > LZMA_PB_MAX ||
      options.dict_size < LZMA_DICT_SIZE_MIN || options.dict_size > MAX_DICT_BYTES)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP lump %u: invalid or excessive LZMA properties", index);

  /* Valve streams need not carry an end marker. Decode to the exact declared
     length, accepting a marker only at that boundary, never a partial stream. */
  options.ext_flags = LZMA_LZMA1EXT_ALLOW_EOPM;
  lzma_set_ext_size(options, actual);
  const lzma_filter filters[] = {{LZMA_FILTER_LZMA1EXT, &options}, {LZMA_VLI_UNKNOWN, NULL}};
  uint8_t *bytes = malloc(actual);
  if (!bytes)
    return ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump %u: cannot allocate %u bytes", index, actual);
  size_t in = 0, out = 0;
  lzma_ret result = lzma_raw_buffer_decode(filters, NULL, p + LZMA_HEADER_BYTES, &in, compressed, bytes, &out, actual);
  if (result != LZMA_OK || in != compressed || out != actual) {
    free(bytes);
    return ft_bsp_fail(fault, result == LZMA_MEM_ERROR ? CTF_CAPACITY : CTF_INVALID,
                       "BSP lump %u: bad LZMA stream (status %d, consumed %zu/%u, decoded %zu/%u)",
                       index, (int)result, in, compressed, out, actual);
  }
  l->decoded = bytes;
  l->unpacked = actual;
  map->decoded_bytes += actual;
  return CTF_OK;
}

int ft_map_lump(ft_map *map, unsigned index, ft_span *out, ctf_fault_v1 *fault) {
  if (fault)
    *fault = (ctf_fault_v1){0};
  if (out)
    *out = (ft_span){0};
  if (!map || !out || index >= BSP_LUMPS)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP: invalid lump request %u", index);
  bsp_lump *l = &map->lumps[index];
  const uint8_t *p = l->stored ? map->file + l->offset : NULL;
  if (!l->decoded && (l->unpacked || (l->stored >= 4 && !memcmp(p, "LZMA", 4)))) {
    int status = decode(map, index, fault);
    if (status)
      return status;
  }
  *out = (ft_span){l->decoded ? l->decoded : p, l->decoded ? l->unpacked : l->stored, l->version};
  return CTF_OK;
}

/* fopen can resolve a differently cased filename on case-insensitive volumes. */
static int check_map_filename(char *path, ctf_fault_v1 *fault) {
  char *slash = strrchr(path, '/');
  const char *filename = slash + 1;
#ifdef _WIN32
  WIN32_FIND_DATAA entry;
  HANDLE search = FindFirstFileA(path, &entry);
  if (search == INVALID_HANDLE_VALUE)
    return ft_bsp_fail(fault, CTF_IO, "BSP: cannot find exact filename %s (Windows error %lu)",
                       filename, GetLastError());
  int found = !strcmp(entry.cFileName, filename);
  FindClose(search);
#else
  *slash = '\0';
  DIR *dir = opendir(path);
  *slash = '/';
  if (!dir)
    return ft_bsp_fail(fault, CTF_IO, "BSP: cannot open maps directory: %s: %s", strerror(errno), path);
  struct dirent *entry;
  do {
    errno = 0;
    entry = readdir(dir);
  } while (entry && strcmp(entry->d_name, filename));
  int found = entry != NULL;
  int error = errno;
  closedir(dir);
  if (!found && error)
    return ft_bsp_fail(fault, CTF_IO, "BSP: cannot read maps directory: %s: %s", strerror(error), path);
#endif
  if (!found)
    return ft_bsp_fail(fault, CTF_IO, "BSP: no exact filename match for %s in maps directory", filename);
  return CTF_OK;
}

int ft_map_open(const char *tf, const char *map, ft_map **out, ctf_fault_v1 *fault) {
  static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
  if (out)
    *out = NULL;
  if (!out || !tf || !*tf || !map || !*map || map[strspn(map, allowed)])
    return ft_bsp_fail(fault, CTF_INVALID, "BSP: expected TF directory, map basename and output");
  char path[4096];
  int n = snprintf(path, sizeof path, "%s/maps/%s.bsp", tf, map);
  if (n < 0 || (size_t)n >= sizeof path)
    return ft_bsp_fail(fault, CTF_INVALID, "BSP: map path too long");
  int status = check_map_filename(path, fault);
  if (status)
    return status;
  FILE *file = fopen(path, "rb");
  if (!file)
    return ft_bsp_fail(fault, CTF_IO, "BSP: %s: %s", strerror(errno), path);
  ft_map *m = calloc(1, sizeof *m);
  status = m ? read_file(m, file, fault) : ft_bsp_fail(fault, CTF_CAPACITY, "BSP: cannot allocate map");
  fclose(file);
  if (!status)
    status = directory(m, fault);
  if (!status)
    status = digest(m, fault);
  ft_span entities;
  if (!status)
    status = ft_map_lump(m, 0, &entities, fault);
  if (!status && entities.size > MAX_ENTITY_BYTES)
    status = ft_bsp_fail(fault, CTF_CAPACITY, "BSP lump 0: entity text exceeds byte budget");
  if (!status)
    status = ft_bsp_parse_entities(m, entities, fault);
  if (status) {
    ft_map_close(m);
    return status;
  }
  memcpy(m->basename, map, strlen(map) + 1);
  *out = m;
  return CTF_OK;
}

void ft_map_close(ft_map *map) {
  if (!map)
    return;
  for (unsigned i = 0; i < BSP_LUMPS; i++)
    free(map->lumps[i].decoded);
  free(map->strings);
  free(map->pairs);
  free(map->entities);
  free(map->file);
  free(map);
}

const ft_map_info *ft_map_stats(const ft_map *map) { return map ? &map->info : NULL; }

const ft_entity *ft_map_entity(const ft_map *map, size_t index) {
  return map && index < map->info.entities ? &map->entities[index] : NULL;
}

static float le_float(const uint8_t *p) {
  uint32_t bits = le32(p);
  float x;
  _Static_assert(sizeof x == sizeof bits, "BSP requires 32-bit floats");
  memcpy(&x, &bits, sizeof x);
  return x;
}

int ft_model_bounds(ft_map *map, unsigned model, ft_vec *mins, ft_vec *maxs) {
  enum { MODELS = 14, MODEL_BYTES = 48 };
  if (!mins || !maxs)
    return CTF_INVALID;
  ft_span lump;
  int status = ft_map_lump(map, MODELS, &lump, NULL);
  if (status)
    return status;
  if (lump.version)
    return CTF_UNSUPPORTED;
  if (lump.size % MODEL_BYTES || model >= lump.size / MODEL_BYTES)
    return CTF_INVALID;
  const uint8_t *p = lump.data + model * MODEL_BYTES;
  float v[6];
  for (unsigned i = 0; i < 6; i++) {
    v[i] = le_float(p + 4 * i);
    if (!isfinite(v[i]) || (i >= 3 && v[i] < v[i - 3]))
      return CTF_INVALID;
  }
  *mins = (ft_vec){v[0], v[1], v[2]};
  *maxs = (ft_vec){v[3], v[4], v[5]};
  return CTF_OK;
}
