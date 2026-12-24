#ifndef HLE_STATE_H
#define HLE_STATE_H

#include <stddef.h>

#include "../../mupen64plus-video-angrylion/rdp_emit_state.h"

struct hle_t;

/* What tasks leave to each other in the RSP's memory and registers, and a
 * graphics task that has paused: the size of it in a savestate. When this
 * has to change, so does the savestate's version. */
#define HLE_STATE_AUDIO_SIZE 10120u
#define HLE_STATE_SIZE (HLE_STATE_AUDIO_SIZE + RDP_EMIT_STATE_SIZE)

#ifdef __cplusplus
extern "C" {
#endif

/* The number of bytes that were written: HLE_STATE_SIZE */
size_t hleSaveState(unsigned char* state, size_t size);
/* From an older state (state is NULL), a paused task begins again */
void hleLoadState(const unsigned char* state, size_t size);

/* by file */
void hle_tasks_state(RdpEmitState* st);
void hle_tasks_drop(void);
void alist_state(RdpEmitState* st);
void alist_nead_state(RdpEmitState* st);

#ifdef __cplusplus
}
#endif

#endif
