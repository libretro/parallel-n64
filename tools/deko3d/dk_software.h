#ifndef DK_SOFTWARE_H
#define DK_SOFTWARE_H

/* What tools/lrhost_deko3d.c asks of dk_software.c beside deko3d's API. */

#include <stdint.h>
#include <deko3d.h>

/* The image's rows as they lie, RGBA8, as the work handed to the queue so
 * far leaves it once @fence is reached. */
void dk_software_read(const DkImage *image, DkFence *fence, uint8_t *rgba);

/* Draws left out (0) or run (1, as it starts): to get on to a late frame. What
 * is drawn into once and read for long is then missing. */
void dk_software_draws(int on);

/* How many times the API was used as deko3d forbids, or a barrier was
 * missing; each is printed. */
unsigned dk_software_complaints(void);

/* How many times a list had draws wait for the ones before them. */
unsigned long dk_software_waits(void);

#endif
