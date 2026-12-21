#ifndef CTF_RANDOM_H
#define CTF_RANDOM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Zero-initialize each stream once. Reseeding preserves iv until the next draw. */
typedef struct {
  int32_t idum, iy, iv[32];
} ft_rng;

void ft_seed(ft_rng *rng, int32_t seed);
float ft_random_float(ft_rng *rng, float low, float high);
int32_t ft_random_int(ft_rng *rng, int32_t low, int32_t high);

/* Unscaled single-bullet coefficients; since is seconds since the previous shot. */
void ft_spread(int32_t seed, float since, float *x, float *y);

#ifdef __cplusplus
}
#endif

#endif
