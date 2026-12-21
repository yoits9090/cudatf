#ifndef FT_BATCH_INTERNAL_H
#define FT_BATCH_INTERNAL_H

#include "ctf/batch.h"

/* Private synchronous extension of the batch worker pool. Each callback sees
   only its own staging lane and worker-local NAV scratch. The immutable
   template, including its command world, is never writable. If any callback
   fails, no lane publishes its command clock, gameplay or bot history. */
typedef int (*ft_lane_job)(void *context, unsigned world, ft_arena *staging,
                           const ft_arena *initial, ft_nav *nav, ctf_fault_v1 *fault);
int ft_batch_transact(ft_batch *batch, ft_lane_job job, void *context, ctf_fault_v1 *fault);
ft_observation ft_lane_observe(const ft_arena *arena, unsigned actor);

#endif
