/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - libretro_clock.h                                        *
 *   Copyright (C) 2026 davey                                              *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifndef M64P_BACKENDS_LIBRETRO_CLOCK_H
#define M64P_BACKENDS_LIBRETRO_CLOCK_H

#include <libretro.h>

#include "api/clock_backend.h"

struct clock_libretro
{
    uint32_t active;     /* the frontend's calendar clock drives the RTCs */
    int64_t sec;         /* emulated clock, UTC seconds */
    int32_t utc_offset;  /* seconds east of UTC */
    uint32_t phase;      /* elapsed 1/1800 seconds, independent of VI pace */
};

extern struct clock_libretro g_clock_libretro;
extern const struct clock_backend_interface g_iclock_libretro;
extern const struct clock_backend_interface g_ilibretro_clock;

bool clock_libretro_query(retro_environment_t cb);
bool clock_libretro_start(struct clock_libretro* clock);
void clock_libretro_vi(struct clock_libretro* clock, unsigned int vi_rate);
void clock_libretro_restore(struct clock_libretro* clock, int64_t sec, int32_t utc_offset, uint32_t phase);
bool clock_libretro_resync(struct clock_libretro* clock);

#endif
