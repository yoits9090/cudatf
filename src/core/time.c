#include "ctf/ctf.h"

#include <math.h>

float ctf_time(uint32_t ticks) {
  return ticks * CTF_DT;
}

int ctf_ticks(float seconds, uint32_t *out) {
  /* Guard the division as well as the float-to-integer conversion. */
  if (!out || !isfinite(seconds) || seconds < 0.0f || seconds >= 0x1p32f * CTF_DT)
    return CTF_INVALID;
  float ticks = 0.5f + seconds / CTF_DT;
  if (ticks >= 0x1p32f)
    return CTF_INVALID;
  *out = (uint32_t)ticks;
  return CTF_OK;
}
