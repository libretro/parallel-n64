#ifndef PARALLEL_D3D12_H__
#define PARALLEL_D3D12_H__

/* ParaLLEl on the frontend's D3D12 device (parallel_d3d12.c). */

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

struct retro_hw_render_interface_d3d12;

/* In place of parallel_init and parallel_deinit where the context is
 * D3D12's. */
bool parallel_d3d12_init(const struct retro_hw_render_interface_d3d12 *d3d12);
void parallel_d3d12_deinit(void);

#ifdef __cplusplus
}
#endif

#endif
