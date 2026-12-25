#ifndef MTLSIM_HOST_H
#define MTLSIM_HOST_H

/* What a host has of the stand-in for Metal (mtlsim.h) */
#include <objc/message.h>

id mtlsim_device(void);
/* the GPU gets to all the queue has been given but the newest @lag */
void mtlsim_advance(id queue, unsigned lag);
/* false: not a texture a frontend could show */
int mtlsim_texture_size(id texture, unsigned *w, unsigned *h);
void mtlsim_texture_row(id texture, unsigned y, unsigned w, unsigned char *rgba);

/* objects nobody let go of; what was done, and how often the CPU waited */
unsigned mtlsim_alive(void);
extern unsigned mtlsim_errors, mtlsim_waits, mtlsim_passes, mtlsim_draws, mtlsim_pipelines, mtlsim_pipelines_elsewhere;

#endif
