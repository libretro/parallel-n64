/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - libretro_clock.c                                        *
 *   Copyright (C) 2026 davey                                              *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "libretro_clock.h"

#include <string.h>

struct clock_libretro g_clock_libretro;

static struct retro_calendar_time_interface calendar_time;

/* Common multiple of PAL and NTSC at normal, 1.5x and 2x VI pace. */
#define CLOCK_PHASE_HZ 1800

bool clock_libretro_query(retro_environment_t cb)
{
    memset(&calendar_time, 0, sizeof(calendar_time));
    calendar_time.interface_version = RETRO_CALENDAR_TIME_INTERFACE_VERSION;

    if (cb(RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE, &calendar_time)
            && calendar_time.interface_version != 0
            && calendar_time.get_start_time != NULL
            && calendar_time.get_current_time != NULL)
        return true;

    memset(&calendar_time, 0, sizeof(calendar_time));
    return false;
}

bool clock_libretro_start(struct clock_libretro* clock)
{
    struct retro_calendar_time t;

    memset(clock, 0, sizeof(*clock));
    if (calendar_time.get_start_time == NULL || !calendar_time.get_start_time(&t))
        return false;

    clock->active = 1;
    clock->sec = t.sec;
    clock->utc_offset = t.utc_offset;
    return true;
}

void clock_libretro_vi(struct clock_libretro* clock, unsigned int vi_rate)
{
    if (!clock->active)
        return;

    clock->phase += CLOCK_PHASE_HZ / vi_rate;
    if (clock->phase < CLOCK_PHASE_HZ)
        return;

    clock->phase -= CLOCK_PHASE_HZ;
    if (clock->sec < INT64_MAX)
        ++clock->sec;
}

void clock_libretro_restore(struct clock_libretro* clock, int64_t sec, int32_t utc_offset, uint32_t phase)
{
    clock->sec = sec;
    clock->utc_offset = utc_offset;
    clock->phase = phase % CLOCK_PHASE_HZ;
}

bool clock_libretro_resync(struct clock_libretro* clock)
{
    struct retro_calendar_time t;

    if (!clock->active || calendar_time.get_current_time == NULL || !calendar_time.get_current_time(&t))
        return false;

    clock_libretro_restore(clock, t.sec, t.utc_offset, 0);
    return true;
}

static bool clock_libretro_to_time_t(int64_t sec, time_t* t)
{
    if (sec < 0 && (time_t)-1 > (time_t)0)
        return false;

    *t = (time_t)sec;
    return (int64_t)*t == sec;
}

static int64_t clock_libretro_get_time(void* clock)
{
    return ((const struct clock_libretro*)clock)->sec;
}

static const struct tm* clock_libretro_local_time(void* clock, int64_t sec)
{
    const struct clock_libretro* calendar = (const struct clock_libretro*)clock;
    int64_t offset = calendar->utc_offset;
    const struct tm* local;
    time_t t;

    /* Only the calendar conversion depends on the host's time_t range. */
    if ((offset <= 0 || sec <= INT64_MAX - offset)
            && (offset >= 0 || sec >= INT64_MIN - offset)
            && clock_libretro_to_time_t(sec + offset, &t)) {
        local = gmtime(&t);
        if (local != NULL)
            return local;
    }

    t = 0;
    return gmtime(&t);
}

const struct clock_backend_interface g_iclock_libretro =
{
    clock_libretro_get_time,
    clock_libretro_local_time
};

static int64_t libretro_clock_get_time(void* clock)
{
    (void)clock;
    return time(NULL);
}

static const struct tm* libretro_clock_local_time(void* clock, int64_t sec)
{
    time_t t = (time_t)sec;
    (void)clock;
    return localtime(&t);
}

const struct clock_backend_interface g_ilibretro_clock =
{
    libretro_clock_get_time,
    libretro_clock_local_time
};
