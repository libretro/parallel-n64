#ifndef M64P_DEVICE_RCP_VI_VI_PACE_H
#define M64P_DEVICE_RCP_VI_VI_PACE_H

#include <stdint.h>

#if defined(_MSC_VER)
#define VI_PACE_INLINE static __inline
#elif defined(__GNUC__)
#define VI_PACE_INLINE static __inline__
#else
#define VI_PACE_INLINE static
#endif

/* The pace a patch runs the console at (libretro/patch_manager): rate
 * vertical blanks for each 60 of its own, and cpu_percent of the CPU's
 * time in one of its own. 60 and 100 are the console's.
 *
 * Counts go by at clock * rate / 60 * cpu_percent / 100 a second, and a
 * field is the console's counts * cpu_percent / 100: so many more counts
 * for the CPU between two vertical blanks, and rate / 60 as many vertical
 * blanks a second. A pace never set (0) is the console's. */

/* Counts in a scanline: a field is V_SYNC + 1 of them */
VI_PACE_INLINE unsigned int vi_pace_count_per_scanline(unsigned int clock,
      unsigned int expected_refresh_rate, unsigned int v_sync,
      unsigned int cpu_percent)
{
   unsigned int own = (clock / expected_refresh_rate) / (v_sync + 1);
   if (cpu_percent <= 100)
      return own;
   return (unsigned int)((uint64_t)own * cpu_percent / 100);
}

/* Vertical blanks a second for a field of delay counts */
VI_PACE_INLINE double vi_pace_refresh_rate(unsigned int clock, unsigned int delay,
      unsigned int rate, unsigned int cpu_percent)
{
   if (rate <= 60 && cpu_percent <= 100)
      return (double)clock / (double)delay;
   if (rate < 60)
      rate = 60;
   if (cpu_percent < 100)
      cpu_percent = 100;
   return (double)clock * rate * cpu_percent / (6000.0 * (double)delay);
}

/* The vertical blanks a second a region's usual field gives at the pace:
 * V_SYNC 0x20D, or 0x271 for PAL */
VI_PACE_INLINE double vi_pace_standard_rate(unsigned int clock,
      unsigned int expected_refresh_rate, unsigned int v_sync,
      unsigned int rate, unsigned int cpu_percent)
{
   return vi_pace_refresh_rate(clock, (v_sync + 1)
         * vi_pace_count_per_scanline(clock, expected_refresh_rate, v_sync,
            cpu_percent), rate, cpu_percent);
}

/* The frame rate to declare: a frontend may start its video over for a new
 * one, and between a progressive and an interlaced field all that differs
 * is what the count of a scanline is rounded by, under a thousandth. Such
 * a difference goes into the declared sample rate instead, so that a frame
 * has as many samples as it is given. */
VI_PACE_INLINE double vi_pace_declared_rate(double actual, double standard)
{
   double apart = actual - standard;
   if (apart < 0.0)
      apart = -apart;
   if (actual <= 0.0 || apart <= standard / 1000.0)
      return standard;
   return actual;
}

/* A duration in counts of the console's own, at the pace: what takes so
 * long outside the machine (the DAC playing samples) takes more counts
 * while more of them go by a second */
VI_PACE_INLINE uint64_t vi_pace_counts(uint64_t counts, unsigned int rate,
      unsigned int cpu_percent)
{
   if (rate < 60)
      rate = 60;
   if (cpu_percent < 100)
      cpu_percent = 100;
   return counts * rate * cpu_percent / 6000;
}

/* And the other way: counts at the pace, in the console's own */
VI_PACE_INLINE uint64_t vi_pace_own_counts(uint64_t counts, unsigned int rate,
      unsigned int cpu_percent)
{
   if (rate < 60)
      rate = 60;
   if (cpu_percent < 100)
      cpu_percent = 100;
   return counts * 6000 / ((uint64_t)rate * cpu_percent);
}

#endif
