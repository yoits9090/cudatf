#ifndef CUDATF_WORLD_H
#define CUDATF_WORLD_H

#include "ctf/ctf.h"

/* Restart one private command world from another of equal capacity. Only for
   distinct batch-owned worlds; copies every actor slot, then reseeds. */
void ctf_world_restart(ctf_world *target, const ctf_world *initial, uint64_t seed);

/* Exact memory-only clone of one private command world into distinct storage. */
void ctf_world_copy(ctf_world *target, const ctf_world *source);

#endif
