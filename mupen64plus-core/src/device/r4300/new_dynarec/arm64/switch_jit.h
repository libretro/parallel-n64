#ifndef PARALLEL_SWITCH_JIT_H
#define PARALLEL_SWITCH_JIT_H

#include <stddef.h>

int switch_jit_init(size_t size);
void switch_jit_close(void);
void *switch_jit_rw(void);
void *switch_jit_rx(void);
void switch_jit_publish(const void *start, const void *end);

#endif
