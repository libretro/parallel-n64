/* A held frontend clock must give the same RTC readings in every host zone. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <libretro.h>

#include "api/callbacks.h"
#include "backends/clock_ctime_plus_delta.h"
#include "backends/libretro_clock.h"
#include "device/cart/af_rtc.h"
#include "device/gb/mbc3_rtc.h"

/* 2024-01-01 00:00:00 UTC, 05:30:00 on the frontend's clock. */
static const int64_t start = 1704067200;
static const int32_t utc_offset = 19800;
static bool has_start;
static bool has_current;
static int64_t current;
static int32_t current_utc_offset;
static unsigned current_calls;

void DebugMessage(int level, const char* message, ...)
{
    (void)level;
    (void)message;
    assert(!"Unexpected RTC diagnostic");
}

static bool RETRO_CALLCONV get_start(struct retro_calendar_time* time)
{
    if (!has_start)
        return false;
    time->sec = start;
    time->nsec = 0;
    time->utc_offset = utc_offset;
    return true;
}

static bool RETRO_CALLCONV get_current(struct retro_calendar_time* time)
{
    ++current_calls;
    if (!has_current)
        return false;
    time->sec = current;
    time->nsec = 0;
    time->utc_offset = current_utc_offset;
    return true;
}

static bool RETRO_CALLCONV environment(unsigned cmd, void* data)
{
    struct retro_calendar_time_interface* iface = data;
    assert(cmd == RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE);
    assert(iface->interface_version == 1);
    iface->get_start_time = get_start;
    iface->get_current_time = get_current;
    return true;
}

static bool RETRO_CALLCONV old_environment(unsigned cmd, void* data)
{
    (void)cmd;
    (void)data;
    return false;
}

static void advance(struct clock_libretro* clock, unsigned count, unsigned rate)
{
    unsigned i;
    for (i = 0; i < count; ++i)
        clock_libretro_vi(clock, rate);
}

static void test_held_clock(unsigned rate)
{
    struct clock_libretro clock = {0};
    struct af_rtc cart;
    struct mbc3_rtc gb;
    uint8_t bcd[8];
    uint8_t status = 0xff;
    const uint8_t expected[] = {0x01, 0x30, 0x85, 0x01, 0x01, 0x01, 0x24, 0x01};

    current_calls = 0;
    has_current = false;
    assert(clock_libretro_start(&clock));
    init_af_rtc(&cart, &clock, &g_iclock_libretro);
    poweron_af_rtc(&cart);
    init_mbc3_rtc(&gb, &clock, &g_iclock_libretro);
    poweron_mbc3_rtc(&gb);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 0);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_MINUTES) == 0);

    advance(&clock, rate - 1, rate);
    assert(clock.sec == start);
    assert(!clock_libretro_resync(&clock));
    assert(current_calls == 1);
    assert(clock.phase == 1800 - 1800 / rate);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 0);

    clock_libretro_vi(&clock, rate);
    assert(clock.sec == start + 1);
    assert(clock.phase == 0);
    af_rtc_read_block(&cart, 2, bcd, &status);
    assert(status == 0 && memcmp(bcd, expected, sizeof(bcd)) == 0);
    latch_mbc3_rtc_regs(&gb, 1);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 1);
    advance(&clock, rate, rate);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 1);
    latch_mbc3_rtc_regs(&gb, 0);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 2);
    assert(current_calls == 1);
}

static void test_pace_change(void)
{
    struct clock_libretro clock = {0};
    assert(clock_libretro_start(&clock));
    advance(&clock, 60, 120);
    advance(&clock, 29, 60);
    assert(clock.sec == start);
    advance(&clock, 1, 60);
    assert(clock.sec == start + 1);

    advance(&clock, 25, 75);
    clock_libretro_restore(&clock, start, utc_offset, clock.phase);
    advance(&clock, 59, 90);
    assert(clock.sec == start);
    advance(&clock, 1, 90);
    assert(clock.sec == start + 1);
}

static void test_mbc3_after_2038(void)
{
    struct clock_libretro clock = {0};
    struct mbc3_rtc gb;
    int64_t last = INT64_C(2208988795);

    assert(clock_libretro_start(&clock));
    init_mbc3_rtc(&gb, &clock, &g_iclock_libretro);
    poweron_mbc3_rtc(&gb);
    gb.last_time = last;
    clock_libretro_restore(&clock, INT64_C(2208988800), 0, 0);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 5);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_DAYS_H) == 0);
    assert(gb.last_time == INT64_C(2208988800));
}

static void test_live_clock_and_restore(void)
{
    const unsigned rate = 60;
    struct clock_libretro clock = {0};
    current_calls = 0;
    has_current = true;
    current = start + 3600;
    current_utc_offset = -12600;
    assert(clock_libretro_start(&clock));
    assert(clock.sec == start && clock.utc_offset == utc_offset);

    advance(&clock, rate, rate);
    assert(clock.sec == start + 1);
    assert(current_calls == 0);

    advance(&clock, rate - 1, rate);
    assert(clock_libretro_resync(&clock));
    assert(clock.sec == current && clock.utc_offset == current_utc_offset);
    assert(clock.phase == 0);
    assert(current_calls == 1);
    clock_libretro_vi(&clock, rate);
    assert(clock.sec == current && clock.phase == 30);

    clock_libretro_restore(&clock, start + 1, utc_offset, 1770);
    assert(clock.sec == start + 1 && clock.utc_offset == utc_offset);
    clock_libretro_vi(&clock, rate);
    assert(clock.sec == start + 2 && clock.phase == 0);
    assert(current_calls == 1);
}

static void assert_epoch(const struct tm* date)
{
    assert(date && date->tm_year == 70 && date->tm_mon == 0 && date->tm_mday == 1);
    assert(date->tm_hour == 0 && date->tm_min == 0 && date->tm_sec == 0);
}

static void test_calendar_dates(void)
{
    struct clock_libretro clock = {0};
    const struct tm* date;
    time_t negative = (time_t)-2;
    int supports_negative = negative < 0 && gmtime(&negative) != NULL;

    assert(clock_libretro_start(&clock));
    clock_libretro_restore(&clock, -1, -1, 0);
    date = g_iclock_libretro.local_time(&clock, g_iclock_libretro.get_time(&clock));
    if (supports_negative) {
        assert(date && date->tm_year == 69 && date->tm_mon == 11 && date->tm_mday == 31);
        assert(date->tm_hour == 23 && date->tm_min == 59 && date->tm_sec == 58);
    } else {
        assert_epoch(date);
    }

    clock_libretro_restore(&clock, INT64_MAX, 0, 0);
    assert_epoch(g_iclock_libretro.local_time(&clock, g_iclock_libretro.get_time(&clock)));
    assert(g_iclock_libretro.get_time(&clock) == INT64_MAX);

    clock_libretro_restore(&clock, INT64_MAX, 1, 1770);
    assert_epoch(g_iclock_libretro.local_time(&clock, g_iclock_libretro.get_time(&clock)));
    clock_libretro_vi(&clock, 60);
    assert(clock.sec == INT64_MAX && clock.phase == 0);
    clock_libretro_restore(&clock, INT64_MIN, -1, 0);
    assert_epoch(g_iclock_libretro.local_time(&clock, g_iclock_libretro.get_time(&clock)));
}

static void test_extreme_rtc_dates(void)
{
    struct clock_libretro clock = {0};
    struct af_rtc cart;
    struct mbc3_rtc gb;
    const uint8_t epoch[] = {0, 0, 0x80, 1, 4, 1, 0x70, 0};
    uint8_t bcd[8];
    uint8_t status = 0xff;

    assert(clock_libretro_start(&clock));
    init_af_rtc(&cart, &clock, &g_iclock_libretro);
    poweron_af_rtc(&cart);
    init_mbc3_rtc(&gb, &clock, &g_iclock_libretro);
    poweron_mbc3_rtc(&gb);

    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 0);
    clock.sec = INT64_MIN;
    clock.utc_offset = 0;
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 0);
    af_rtc_read_block(&cart, 2, bcd, &status);
    assert(status == 0 && memcmp(bcd, epoch, sizeof(bcd)) == 0);
    clock.sec = INT64_MAX;
    af_rtc_read_block(&cart, 2, bcd, &status);
    assert(status == 0 && memcmp(bcd, epoch, sizeof(bcd)) == 0);
    assert(read_mbc3_rtc_regs(&gb, MBC3_RTC_SECONDS) == 15);
}

static void test_fallback(void)
{
    struct clock_libretro clock = {0};
    time_t before, fallback, stamp;
    struct tm expected;
    const struct tm* local;

    assert(clock_libretro_start(&clock));
    advance(&clock, 5, 60);
    assert(!clock_libretro_query(old_environment));
    assert(!clock_libretro_start(&clock));
    assert(!clock.active && clock.sec == 0 && clock.utc_offset == 0 && clock.phase == 0);
    assert(!clock_libretro_resync(&clock));

    assert(clock_libretro_query(environment));
    assert(clock_libretro_start(&clock));
    has_start = false;
    assert(!clock_libretro_start(&clock));
    assert(!clock.active && clock.sec == 0 && clock.utc_offset == 0 && clock.phase == 0);
    advance(&clock, 60, 60);
    assert(clock.sec == 0 && clock.phase == 0);

    before = time(NULL);
    fallback = g_iclock_ctime_plus_delta.get_time(NULL);
    assert(fallback >= before && fallback <= time(NULL));
    stamp = (time_t)start;
    expected = *localtime(&stamp);
    local = g_iclock_ctime_plus_delta.local_time(NULL, stamp);
    assert(local && local->tm_hour == expected.tm_hour && local->tm_mday == expected.tm_mday);
}

int main(void)
{
    has_start = true;
    assert(clock_libretro_query(environment));
    test_mbc3_after_2038();
    test_pace_change();
    test_live_clock_and_restore();
    test_calendar_dates();
    test_extreme_rtc_dates();
    test_held_clock(50);
    test_held_clock(60);
    test_held_clock(75);
    test_held_clock(90);
    test_held_clock(100);
    test_held_clock(120);
    test_fallback();
    puts("calendar time: PAL/NTSC, cart BCD, MBC3, reset, restore, date limits and fallback passed");
    return 0;
}
