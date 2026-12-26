#ifndef PARALLEL_METAL_H__
#define PARALLEL_METAL_H__

/* ParaLLEl on the frontend's Metal device (parallel_metal.c). */

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

struct retro_hw_render_interface_metal;

/* In place of parallel_init and parallel_deinit where the context is
 * Metal's. */
bool parallel_metal_init(const struct retro_hw_render_interface_metal *metal);
void parallel_metal_deinit(void);

#ifdef __cplusplus
}
#endif

#endif
