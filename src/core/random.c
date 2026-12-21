#include "ctf/random.h"

#include <float.h>
#include <string.h>

_Static_assert(sizeof(float) == 4 && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && DBL_MANT_DIG == 53,
               "uniform stream requires binary32 float and binary64 double");

void ft_seed(ft_rng *rng, int32_t seed) {
  rng->idum = seed < 0 ? seed : -seed;
  rng->iy = 0;
}

static int32_t advance(int32_t idum) {
  /* A widened product gives the same remainder as the 127773/2836 recurrence. */
  int32_t next = (int32_t)((INT64_C(16807) * idum) % INT32_MAX);
  return next < 0 ? next + INT32_MAX : next;
}

static int32_t draw(ft_rng *rng) {
  int32_t idum = rng->idum, iy = rng->iy;
  if (idum <= 0 || iy == 0) {
    /* Wrapped negation leaves INT32_MIN negative for the first advance. */
    if (idum != INT32_MIN)
      idum = idum < 0 ? -idum : 1;
    for (int j = 39; j >= 0; --j) {
      idum = advance(idum);
      if (j < 32)
        rng->iv[j] = idum;
    }
    iy = rng->iv[0];
  }

  uint32_t slot = (uint32_t)(iy / 67108864) & 31u;
  rng->idum = advance(idum);
  rng->iy = rng->iv[slot];
  rng->iv[slot] = rng->idum;
  return rng->iy;
}

float ft_random_float(ft_rng *rng, float low, float high) {
  float unit = (float)(draw(rng) * (1.0 / INT32_MAX));
  if (unit > 0.99999988f)
    unit = 0.99999988f;
  float width = high - low;
  float offset = unit * width;
  return offset + low;
}

int32_t ft_random_int(ft_rng *rng, int32_t low, int32_t high) {
  uint32_t delta = (uint32_t)high - (uint32_t)low;
  if (delta == 0 || delta > INT32_MAX)
    return low;

  /* A width of 2^31 wraps to INT32_MIN in the original and accepts all words. */
  uint32_t width = delta + 1u;
  uint32_t limit = delta == INT32_MAX ? UINT32_MAX : INT32_MAX - (UINT32_C(0x80000000) % width);
  uint32_t value;
  do {
    value = (uint32_t)draw(rng);
  } while (value > limit);

  uint32_t bits = (uint32_t)low + value % width;
  int32_t result;
  memcpy(&result, &bits, sizeof(result));
  return result;
}

static float spread_axis(ft_rng *rng) {
  float first = ft_random_float(rng, -0.5f, 0.5f);
  return first + ft_random_float(rng, -0.5f, 0.5f);
}

void ft_spread(int32_t seed, float since, float *x, float *y) {
  if (since > 1.25f) {
    *x = *y = 0.0f;
    return;
  }
  ft_rng rng = {0};
  ft_seed(&rng, seed & 255);
  *x = spread_axis(&rng);
  *y = spread_axis(&rng);
}
