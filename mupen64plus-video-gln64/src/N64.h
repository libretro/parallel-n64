#ifndef N64_H
#define N64_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include "m64p_plugin.h"

#define MI_INTR_SP      0x1        // Bit 1: SP intr
#define MI_INTR_DP      0x20        // Bit 5: DP intr 

extern uint64_t TMEM[512];
/* counts the loads into it: what was read from it stands until this moves */
extern uint32_t TMEM_loads;
extern uint32_t RDRAMSize;

extern GFX_INFO gfx_info;

#ifdef __cplusplus
}
#endif

#endif

