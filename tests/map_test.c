#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "ctf/map.h"

#include <lzma.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

enum { HEADER = 1036 };
typedef struct {
  uint8_t data[HEADER + 4096];
  size_t size;
} image;

static char root[] = "/tmp/ctf-map-XXXXXX";
static char dir[sizeof root + 8], path[sizeof root + 32];
static const char name[] = "Test_map-42";

static void put(uint8_t *p, uint32_t v) {
  for (unsigned i = 0; i < 4; i++)
    p[i] = (uint8_t)(v >> (8 * i));
}

static uint8_t *entry(image *b, unsigned index) { return b->data + 8 + 16 * index; }

static void add(image *b, unsigned index, const void *data, size_t bytes) {
  CHECK(index < 64 && bytes <= sizeof b->data - b->size);
  put(entry(b, index), (uint32_t)b->size);
  put(entry(b, index) + 4, (uint32_t)bytes);
  memcpy(b->data + b->size, data, bytes);
  b->size += bytes;
}

static image make(const void *text, size_t bytes) {
  image b = {.data = "VBSP", .size = HEADER};
  put(b.data + 4, 20);
  put(b.data + 1032, 0x78563412);
  add(&b, 0, text, bytes);
  return b;
}

static void write_fixture(const char *file, const image *b) {
  FILE *f = fopen(file, "wbx");
  CHECK(f);
  int written = fwrite(b->data, 1, b->size, f) == b->size;
  int closed = fclose(f);
  CHECK(written && !closed);
}

static ft_map *load(const image *b, const char *expected_error) {
  write_fixture(path, b);
  ft_map *map = NULL;
  ctf_fault_v1 fault = {.code = -1, .detail = "stale"};
  int status = ft_map_open(root, name, &map, &fault);
  CHECK(unlink(path) == 0);
  CHECK(fault.code == status);
  if (expected_error) {
    if (!status || map || !strstr(fault.detail, expected_error)) {
      fprintf(stderr, "expected failure containing '%s', got %d: %s\n", expected_error, status, fault.detail);
      exit(1);
    }
  } else {
    if (status)
      fprintf(stderr, "%s\n", fault.detail);
    CHECK(!status && map && !fault.detail[0]);
  }
  return map;
}

static void wrong_case(const image *b, const char *file, const char *key, ft_map *map) {
  write_fixture(file, b);
  ctf_fault_v1 fault = {.code = -1, .detail = "stale"};
  int status = ft_map_open(root, key, &map, &fault);
  CHECK(unlink(file) == 0);
  CHECK(status == CTF_IO && fault.code == CTF_IO && !map);
  CHECK(strstr(fault.detail, "exact filename") && strstr(fault.detail, key) && strstr(fault.detail, ".bsp"));
}

static void corrupt(image b, size_t offset, uint32_t word, const char *error) {
  put(b.data + offset, word);
  load(&b, error);
}

static void container_tests(void) {
  const char *invalid[] = {NULL, "", "..", "/etc", "../Test_map-42", "a/b", "a\\b", "x.bsp", "bad map", "\xff"};
  for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
    ft_map *map;
    CHECK(ft_map_open(root, invalid[i], &map, NULL) == CTF_INVALID && !map);
  }
  ft_map *missing;
  CHECK(ft_map_open(root, name, &missing, NULL) == CTF_IO && !missing);
  CHECK(ft_map_open(root, name, NULL, NULL) == CTF_INVALID);
  ft_map_close(NULL);

  image b = make("{}", 3);
  b.size = HEADER - 1;
  load(&b, "truncated header");
  b.size = HEADER + 2;
  load(&b, "outside file");
  memcpy(b.data + HEADER + 3, "trailer", 7);
  b.size = HEADER + 10;
  ft_map *map = load(&b, NULL);
  char upper[sizeof path];
  snprintf(upper, sizeof upper, "%s/%s.BSP", dir, name);
  wrong_case(&b, path, "test_map-42", map);
  wrong_case(&b, upper, name, map);
  const ft_map_info *stats = ft_map_stats(map);
  CHECK(stats->bytes == b.size && stats->revision == 0x78563412 && stats->entity_bytes == 3);
  CHECK(!strcmp(stats->sha256, "c8e5927d5ebd9319bd5310c2a58d90b0095ac72415a5f1b3dc36e329d6c14453"));
  ft_map_close(map);
  corrupt(b, 0, 0, "signature");
  corrupt(b, 4, 19, "version");
  corrupt(b, 8, HEADER - 1, "overlaps header");
  corrupt(b, 8, UINT32_MAX, "outside file");
  corrupt(b, 12, UINT32_MAX, "outside file");
  corrupt(b, 20, UINT32_MAX, "excessive");
  corrupt(b, 8 + 16 * 63 + 12, 20, "missing compressed");
  add(&b, 63, "abc", 3);
  add(&b, 7, "xyz", 3);
  corrupt(b, 8 + 16 * 63, HEADER - 1, "overlaps header");
  corrupt(b, 8 + 16 * 63, HEADER + 2, "overlap");
  corrupt(b, 8 + 16 * 63, HEADER + 11, "overlap");
  corrupt(b, 8 + 16 * 63, HEADER + 14, "outside file");
}

static void entity_tests(void) {
  static const char text[] =
      "\xef\xbb\xbf// leading comment\r\n{ClassName \"logic_relay\" /* ignored } */"
      "\"OnTrigger\" \"first // { }\" \"OnTrigger\" second \"ONTRIGGER\" third "
      "\"path\" \"models\\new\\test\\raw\\\\part\" \"quoted\" \"say \\\"hi\\\"\" \"empty\" \"\"}"
      "{classname info_player_teamspawn CLASSNAME item_teamflag}"
      "{classname ITEM_TEAMFLAG} {classname func_capturezone} {}// tail\0";
  image b = make(text, sizeof text);
  put(entry(&b, 1), HEADER);
  put(entry(&b, 1) + 8, 7);
  ft_map *map = load(&b, NULL);
  const ft_map_info *stats = ft_map_stats(map);
  CHECK(stats->entities == 5 && stats->spawns == 1 && stats->flags == 1 && stats->zones == 1);
  const ft_entity *e = ft_map_entity(map, 0);
  CHECK(e && e->count == 7 && !strcmp(ft_get(e, "ontrigger"), "first // { }"));
  CHECK(!strcmp(e->pairs[1].key, "OnTrigger") && !strcmp(e->pairs[2].key, "OnTrigger"));
  CHECK(!strcmp(e->pairs[2].value, "second") && !strcmp(e->pairs[3].value, "third"));
  CHECK(!strcmp(e->pairs[3].key, "ONTRIGGER") && !strcmp(ft_get(e, "empty"), ""));
  CHECK(!strcmp(ft_get(e, "path"), "models\\new\\test\\raw\\\\part"));
  CHECK(!strcmp(ft_get(e, "quoted"), "say \"hi\""));
  CHECK(!ft_get(e, "missing") && !ft_get(NULL, "k") && !ft_get(e, NULL));
  CHECK(!ft_map_entity(map, 5) && !ft_map_entity(map, SIZE_MAX) && !ft_map_entity(map, 4)->count);
  ft_span raw;
  CHECK(!ft_map_lump(map, 0, &raw, NULL) && raw.size == sizeof text && !memcmp(raw.data, text, sizeof text));
  ctf_fault_v1 fault;
  CHECK(ft_map_lump(map, 64, &raw, &fault) == CTF_INVALID && fault.code == CTF_INVALID && fault.detail[0]);
  CHECK(!raw.data && !raw.size);
  CHECK(!ft_map_lump(map, 1, &raw, &fault) && !raw.size && raw.version == 7 && !fault.code && !fault.detail[0]);
  ft_map_close(map);

  const char *bad[] = {"", "{", "}", "x {}", "{a}", "{a b", "{a \"open}", "{{}}", "{a {}}", "{}/*", "{} stray"};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
    b = make(bad[i], strlen(bad[i]) + 1);
    load(&b, "lump 0");
  }
  b = make("{}", 2);
  load(&b, "terminator");
  b = make("{}\0{}", 6);
  load(&b, "terminator");
}

static void vector_tests(void) {
  ft_vec v;
  CHECK(!ft_vec_parse("\t1.25 -2.5 +3e2\r\n", &v) && v.x == 1.25f && v.y == -2.5f && v.z == 300);
  const char *bad[] = {NULL, "", "1 2", "1-2 3", "nan 0 0", "1 2 inf", "0 1 1e99", "1 2 3x", "1 2 3 4"};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++)
    CHECK(ft_vec_parse(bad[i], &v) != CTF_OK);

  image b = make("{}", 3);
  uint8_t model[48] = {0};
  put(model, 0xbf800000);
  add(&b, 14, model, sizeof model);
  ft_map *map = load(&b, NULL);
  ft_vec lo, hi;
  CHECK(!ft_model_bounds(map, 0, &lo, &hi) && lo.x == -1 && hi.x == 0);
  CHECK(ft_model_bounds(map, UINT32_MAX, &lo, &hi) != CTF_OK);
  ft_map_close(map);
  put(b.data + HEADER + 3, 0x7fc00000);
  map = load(&b, NULL);
  CHECK(ft_model_bounds(map, 0, &lo, &hi) != CTF_OK);
  ft_map_close(map);
  put(b.data + HEADER + 3, 0x3f800000);
  map = load(&b, NULL);
  CHECK(ft_model_bounds(map, 0, &lo, &hi) != CTF_OK);
  ft_map_close(map);
  put(b.data + HEADER + 3, 0);
  put(entry(&b, 14) + 4, 47);
  map = load(&b, NULL);
  CHECK(ft_model_bounds(map, 0, &lo, &hi) != CTF_OK);
  ft_map_close(map);
}

static size_t compressed(uint8_t *dst, size_t capacity, const char *text, int marker) {
  lzma_options_lzma opt;
  CHECK(!lzma_lzma_preset(&opt, 0));
  opt.dict_size = 4096;
  opt.ext_flags = marker ? LZMA_LZMA1EXT_ALLOW_EOPM : 0;
  const lzma_filter filters[] = {{LZMA_FILTER_LZMA1EXT, &opt}, {LZMA_VLI_UNKNOWN, NULL}};
  size_t bytes = strlen(text) + 1, size = 17;
  CHECK(lzma_raw_buffer_encode(filters, NULL, (const uint8_t *)text, bytes, dst, &size, capacity) == LZMA_OK);
  memcpy(dst, "LZMA", 4);
  put(dst + 4, (uint32_t)bytes);
  put(dst + 8, (uint32_t)(size - 17));
  dst[12] = (uint8_t)((opt.pb * 5 + opt.lp) * 9 + opt.lc);
  put(dst + 13, opt.dict_size);
  return size;
}

static void compression_tests(void) {
  static const char text[] = "{classname item_teamflag}";
  uint8_t packed[256];
  size_t n = compressed(packed, sizeof packed, text, 0);
  image b = make(packed, n);
  put(entry(&b, 0) + 12, sizeof text);
  size_t marked = compressed(packed, sizeof packed, text, 1);
  add(&b, 2, packed, marked);
  add(&b, 63, "LZMA", 4);
  ft_map *map = load(&b, NULL);
  ft_span a, again, other;
  CHECK(ft_map_stats(map)->flags == 1);
  CHECK(!ft_map_lump(map, 0, &a, NULL) && a.size == sizeof text && !memcmp(a.data, text, a.size));
  CHECK(!ft_map_lump(map, 2, &other, NULL) && other.size == sizeof text && !memcmp(a.data, other.data, a.size));
  ctf_fault_v1 fault;
  CHECK(ft_map_lump(map, 63, &again, &fault) != CTF_OK && strstr(fault.detail, "lump 63"));
  CHECK(!ft_map_lump(map, 0, &again, NULL) && a.data == again.data);
  ft_map_close(map);

  corrupt(b, HEADER, 0, "LZMA header");
  corrupt(b, HEADER + 4, sizeof text + 1, "LZMA sizes");
  corrupt(b, HEADER + 8, (uint32_t)n, "LZMA sizes");
  corrupt(b, HEADER + 13, UINT32_MAX, "LZMA properties");
  corrupt(b, HEADER + 13, 4095, "LZMA properties");
  corrupt(b, HEADER + 17, UINT32_MAX, "LZMA stream");
  b.data[HEADER + 12] = 13; /* lc=4, lp=1 */
  load(&b, "LZMA properties");
  b.data[HEADER + 12] = 225;
  load(&b, "LZMA properties");
  b = make(packed, marked);
  corrupt(b, HEADER + 4, 0, "LZMA sizes");
  corrupt(b, HEADER + 4, 512 * 1024 * 1024, "byte budget");
  corrupt(b, HEADER + 4, sizeof text - 1, "LZMA stream");
  corrupt(b, HEADER + 4, sizeof text + 1, "LZMA stream");
  put(entry(&b, 0) + 4, (uint32_t)marked - 1);
  put(b.data + HEADER + 8, (uint32_t)marked - 18);
  load(&b, "LZMA stream");
  b.size++;
  put(entry(&b, 0) + 4, (uint32_t)marked + 1);
  put(b.data + HEADER + 8, (uint32_t)marked - 16);
  load(&b, "LZMA stream");
}

static void real_map(const char *tf) {
  ft_map *map;
  ctf_fault_v1 fault;
  if (ft_map_open(tf, "ctf_2fort", &map, &fault)) {
    fprintf(stderr, "%s\n", fault.detail);
    exit(1);
  }
  const ft_map_info *s = ft_map_stats(map);
  CHECK(!strcmp(s->sha256, "05db5a449d9c69db81788564dc4b65d4bfe5a9fd1b7ab0366deace70ceedab02"));
  CHECK(s->version == 20 && s->revision == 4067 && s->bytes == 22899183);
  CHECK(s->entity_bytes == 314566 && s->entities == 1097 && s->spawns == 30 && s->flags == 2 && s->zones == 2);
  CHECK(!strcmp(ft_get(ft_map_entity(map, 0), "classname"), "worldspawn"));
  ft_vec lo, hi;
  CHECK(!ft_model_bounds(map, 25, &lo, &hi));
  CHECK(lo.x == -600 && lo.y == 3276 && lo.z == -176 && hi.x == -400 && hi.y == 3456 && hi.z == -20);
  for (unsigned i = 0; i < 64; i++) {
    ft_span span;
    if (ft_map_lump(map, i, &span, &fault)) {
      fprintf(stderr, "%s\n", fault.detail);
      exit(1);
    }
    CHECK(!span.size || span.data);
  }
  ft_map_close(map);
  puts("ctf_2fort: digest, metadata, entities, model 25 and all 64 lump views passed");
}

int main(int argc, char **argv) {
  if (argc == 2) {
    real_map(argv[1]);
    return 0;
  }
  if (argc != 1) {
    fprintf(stderr, "usage: %s [tf-directory]\n", argv[0]);
    return 2;
  }
  CHECK(mkdtemp(root));
  snprintf(dir, sizeof dir, "%s/maps", root);
  snprintf(path, sizeof path, "%s/%s.bsp", dir, name);
  CHECK(mkdir(dir, 0700) == 0);
  container_tests();
  entity_tests();
  vector_tests();
  compression_tests();
  CHECK(rmdir(dir) == 0 && rmdir(root) == 0);
  puts("synthetic BSP, entity, vector, model and Source LZMA tests passed");
  return 0;
}
