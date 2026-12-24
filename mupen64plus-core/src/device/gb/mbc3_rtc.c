/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - mbc3_rtc.c                                              *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2016 Bobby Smiles                                       *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "mbc3_rtc.h"
#include "backends/api/clock_backend.h"
#include <string.h>

/* TODO: halt bit is not implemented */

static void update_rtc_regs(struct mbc3_rtc* rtc)
{
    /* compute elapsed time since last update */
    int64_t now = rtc->iclock->get_time(rtc->clock);
    uint64_t diff = now > rtc->last_time ? (uint64_t)now - (uint64_t)rtc->last_time : 0;
    rtc->last_time = now;

    /* increment regs */
    if (diff > 0) {
        uint64_t days;
        rtc->regs[MBC3_RTC_SECONDS] += (int)(diff % 60);
        if (rtc->regs[MBC3_RTC_SECONDS] >= 60) {
            rtc->regs[MBC3_RTC_SECONDS] -= 60;
            ++rtc->regs[MBC3_RTC_MINUTES];
        }
        diff /= 60;

        rtc->regs[MBC3_RTC_MINUTES] += (int)(diff % 60);
        if (rtc->regs[MBC3_RTC_MINUTES] >= 60) {
            rtc->regs[MBC3_RTC_MINUTES] -= 60;
            ++rtc->regs[MBC3_RTC_HOURS];
        }
        diff /= 60;

        rtc->regs[MBC3_RTC_HOURS] += (int)(diff % 24);
        if (rtc->regs[MBC3_RTC_HOURS] >= 24) {
            rtc->regs[MBC3_RTC_HOURS] -= 24;
            diff += 24;
        }
        diff /= 24;

        /* update days counter */
        days = (((rtc->regs[MBC3_RTC_DAYS_H] & 0x01) << 8) | rtc->regs[MBC3_RTC_DAYS_L])
            + diff;

        rtc->regs[MBC3_RTC_DAYS_L] = days & 0xff;
        rtc->regs[MBC3_RTC_DAYS_H] = (rtc->regs[MBC3_RTC_DAYS_H] & ~0x01) | ((days >> 8) & 0x01);

        /* set carry bit if days overflow */
        if (days > 511) { rtc->regs[MBC3_RTC_DAYS_H] |= 0x80; }
    }
}

void init_mbc3_rtc(struct mbc3_rtc* rtc,
                   void* clock,
                   const struct clock_backend_interface* iclock)
{
    rtc->clock = clock;
    rtc->iclock = iclock;
}

void poweron_mbc3_rtc(struct mbc3_rtc* rtc)
{
    memset(rtc->regs, 0, MBC3_RTC_REGS_COUNT);
    memset(rtc->latched_regs, 0, MBC3_RTC_REGS_COUNT);
    rtc->latch = 0;
    rtc->last_time = 0;

    /* No saved clock: count from the host's epoch, so that time passes
     * between launches. Older saves set their time against this count with
     * its days cut to 8 bits, and the rest is not an overflow. */
    update_rtc_regs(rtc);
    rtc->regs[MBC3_RTC_DAYS_H] = 0;
}

/* 1997-01-01: SameBoy also takes an earlier time for no clock */
#define MBC3_RTC_MIN_TIME UINT64_C(852076800)

static void put_le32(uint8_t* dst, uint32_t value)
{
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
    dst[2] = (uint8_t)(value >> 16);
    dst[3] = (uint8_t)(value >> 24);
}

static uint32_t get_le32(const uint8_t* src)
{
    return src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

void save_mbc3_rtc(const struct mbc3_rtc* rtc, uint8_t* dst)
{
    uint64_t time = (uint64_t)rtc->last_time;
    int i;

    for (i = 0; i < MBC3_RTC_REGS_COUNT; ++i) {
        uint32_t value = rtc->regs[i];

        /* VBA-M keeps all nine day bits here */
        if (i == MBC3_RTC_DAYS_L)
            value |= (uint32_t)(rtc->regs[MBC3_RTC_DAYS_H] & 0x01) << 8;

        put_le32(dst + 4 * i, value);
        put_le32(dst + 4 * (MBC3_RTC_REGS_COUNT + i), value);
    }
    put_le32(dst + 40, (uint32_t)time);
    put_le32(dst + 44, (uint32_t)(time >> 32));
}

int load_mbc3_rtc(struct mbc3_rtc* rtc, const uint8_t* src)
{
    static const uint8_t mask[MBC3_RTC_REGS_COUNT] = { 0x3f, 0x3f, 0x1f, 0xff, 0xc1 };
    uint64_t time = get_le32(src + 40) | ((uint64_t)get_le32(src + 44) << 32);
    int i;

    /* nothing saved, saved while the host's clock was not set, or padding */
    if (time < MBC3_RTC_MIN_TIME || time > INT64_MAX)
        return 0;

    for (i = 0; i < MBC3_RTC_REGS_COUNT; ++i)
        rtc->regs[i] = src[4 * i] & mask[i];
    rtc->last_time = (time_t)time;
    return 1;
}

uint8_t read_mbc3_rtc_regs(struct mbc3_rtc* rtc, unsigned int reg)
{
    if (rtc->latch) {
        return rtc->latched_regs[reg];
    }

    update_rtc_regs(rtc);
    return rtc->regs[reg];
}

void write_mbc3_rtc_regs(struct mbc3_rtc* rtc, unsigned int reg, uint8_t value)
{
    /* the time up to now belongs to the old value */
    update_rtc_regs(rtc);
    rtc->regs[reg] = value;
}

void latch_mbc3_rtc_regs(struct mbc3_rtc* rtc, uint8_t data)
{
    if (rtc->latch == 0 && data == 1) {
        update_rtc_regs(rtc);
        memcpy(rtc->latched_regs, rtc->regs, MBC3_RTC_REGS_COUNT);
    }

    rtc->latch = data & 0x1;
}
