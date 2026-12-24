/* test_gb_cart_clock -- the MBC3 clock through the Transfer Pak.
 *
 *  - the pak writes 32 bytes at a time, and Pokemon Stadium 2's GB Tower
 *    sends the 0 and the 1 that latch the clock in one such block: every
 *    block has to latch again;
 *  - the day counter has nine bits and a carry, however the day ends;
 *  - the clock is kept in the 48 bytes after the RAM and runs on from there
 *    at the next power on;
 *  - a save without a clock counts from the host's time, with no carry.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backends/api/clock_backend.h"
#include "backends/api/storage_backend.h"
#include "device/gb/gb_cart.h"

#define BLOCK 0x20
#define RAM_SIZE 0x8000
#define CLOCK_SIZE 48
#define DAY 86400

enum { REG_SECONDS = 0x08, REG_MINUTES, REG_HOURS, REG_DAYS_L, REG_DAYS_H };

void DebugMessage(int level, const char *message, ...)
{
    (void)level; (void)message;
}

static uint8_t s_rom[0x8000];
static uint8_t s_ram[RAM_SIZE + CLOCK_SIZE];
static size_t s_ram_size;
static size_t s_save_start;
static size_t s_save_size;
static int64_t s_now;

static uint8_t* mem_data(const void* storage) { return (uint8_t*)storage; }

static size_t mem_size(const void* storage)
{
    return (storage == s_rom) ? sizeof(s_rom) : s_ram_size;
}

static void mem_save(void* storage, size_t start, size_t size)
{
    (void)storage;
    s_save_start = start;
    s_save_size = size;
}

static const struct storage_backend_interface s_imem =
{
    mem_data, mem_size, mem_save
};

static int64_t clock_now(void* clock) { (void)clock; return s_now; }

static const struct clock_backend_interface s_iclock = { clock_now };

static void init_rom(void* user_data, void** storage, const struct storage_backend_interface** istorage)
{
    (void)user_data;
    *storage = s_rom;
    *istorage = &s_imem;
}

static void init_ram(void* user_data, size_t ram_size, void** storage, const struct storage_backend_interface** istorage)
{
    (void)user_data;
    s_ram_size = ram_size;
    *storage = s_ram;
    *istorage = &s_imem;
}

static void release(void* user_data) { (void)user_data; }

static int s_failures;

static void CHECK(int cond, const char* fmt, ...)
{
    va_list ap;

    if (cond)
        return;
    ++s_failures;
    fputs("FAIL: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static void fill(struct gb_cart* cart, uint16_t address, uint8_t value)
{
    uint8_t block[BLOCK];

    memset(block, value, BLOCK);
    write_gb_cart(cart, address, block, BLOCK);
}

/* 16 zeros and 16 ones in one block, as GB Tower latches */
static void latch(struct gb_cart* cart)
{
    uint8_t block[BLOCK];

    memset(block, 0, BLOCK / 2);
    memset(block + BLOCK / 2, 1, BLOCK / 2);
    write_gb_cart(cart, 0x6000, block, BLOCK);
}

static uint8_t read_reg(struct gb_cart* cart, uint8_t reg)
{
    uint8_t block[BLOCK];

    memset(block, 0xee, BLOCK);
    fill(cart, 0x4000, reg);
    read_gb_cart(cart, 0xa000, block, BLOCK);
    return block[0];
}

static void write_reg(struct gb_cart* cart, uint8_t reg, uint8_t value)
{
    fill(cart, 0x4000, reg);
    fill(cart, 0xa000, value);
}

static void poweron(struct gb_cart* cart, int64_t now)
{
    s_now = now;
    poweron_gb_cart(cart);
    fill(cart, 0x0000, 0x0a);
    latch(cart);
}

static void set_clock(struct gb_cart* cart, unsigned int days, uint8_t hours, uint8_t minutes, uint8_t seconds)
{
    write_reg(cart, REG_SECONDS, seconds);
    write_reg(cart, REG_MINUTES, minutes);
    write_reg(cart, REG_HOURS, hours);
    write_reg(cart, REG_DAYS_L, days & 0xff);
    write_reg(cart, REG_DAYS_H, days >> 8);
}

static void check_clock(struct gb_cart* cart, const char* what, unsigned int days, uint8_t hours, uint8_t minutes, uint8_t seconds)
{
    unsigned int d, h, m, s;

    latch(cart);
    d = read_reg(cart, REG_DAYS_L) | (read_reg(cart, REG_DAYS_H) << 8);
    h = read_reg(cart, REG_HOURS);
    m = read_reg(cart, REG_MINUTES);
    s = read_reg(cart, REG_SECONDS);
    CHECK(d == days && h == hours && m == minutes && s == seconds,
            "%s: day %04x %02u:%02u:%02u, expected %04x %02u:%02u:%02u",
            what, d, h, m, s, days, hours, minutes, seconds);
}

static void forget_clock(void) { memset(s_ram + RAM_SIZE, 0, CLOCK_SIZE); }

static void test_latch(struct gb_cart* cart)
{
    uint8_t before, after;

    forget_clock();
    poweron(cart, 1000);
    write_reg(cart, REG_DAYS_H, 0xc1);
    latch(cart);
    after = read_reg(cart, REG_DAYS_H);
    CHECK(after == 0xc1, "day register read %02x after a latch, expected c1", after);

    write_reg(cart, REG_SECONDS, 10);
    latch(cart);
    before = read_reg(cart, REG_SECONDS);
    s_now += 5;
    after = read_reg(cart, REG_SECONDS);
    CHECK(after == before, "latched seconds moved from %u to %u", before, after);
    latch(cart);
    after = read_reg(cart, REG_SECONDS);
    CHECK(after == 15, "seconds read %u after a latch 5 s later, expected 15", after);
}

static void test_no_saved_clock(struct gb_cart* cart)
{
    /* 20807 days since 1970, 71 in the low byte */
    const int64_t now = (int64_t)20807 * DAY + 13 * 3600 + 45 * 60 + 30;

    forget_clock();
    poweron(cart, now);
    check_clock(cart, "no saved clock", 71, 13, 45, 30);
    forget_clock();
    poweron(cart, now + DAY + 2 * 3600);
    check_clock(cart, "no saved clock, a day later", 72, 15, 45, 30);
}

static void test_days(struct gb_cart* cart)
{
    forget_clock();
    poweron(cart, 1000);
    set_clock(cart, 255, 23, 59, 59);
    s_now += 1;
    check_clock(cart, "midnight after day 255", 256, 0, 0, 0);
    set_clock(cart, 300, 0, 0, 0);
    s_now += DAY;
    check_clock(cart, "a day after day 300", 301, 0, 0, 0);
    set_clock(cart, 511, 23, 59, 59);
    s_now += 1;
    check_clock(cart, "midnight after day 511", 0x8000, 0, 0, 0);
}

static void test_write(struct gb_cart* cart)
{
    forget_clock();
    poweron(cart, 1000);
    set_clock(cart, 0, 0, 0, 0);
    s_now += 3600;
    write_reg(cart, REG_HOURS, 0);
    check_clock(cart, "hour written an hour after the last latch", 0, 0, 0, 0);
}

static void test_saved_clock(struct gb_cart* cart)
{
    /* the registers twice, then Unix time 0x6a000000 */
    static const uint8_t clock[CLOCK_SIZE] = {
        10,0,0,0, 20,0,0,0, 3,0,0,0, 4,1,0,0, 1,0,0,0,
        10,0,0,0, 20,0,0,0, 3,0,0,0, 4,1,0,0, 1,0,0,0,
        0,0,0,0x6a, 0,0,0,0
    };
    const int64_t now = 0x6a000000;
    uint8_t before[CLOCK_SIZE];
    uint8_t block[BLOCK];

    forget_clock();
    poweron(cart, now);
    s_save_size = 0;
    set_clock(cart, 260, 3, 20, 10);
    CHECK(s_save_start == RAM_SIZE && s_save_size == CLOCK_SIZE,
            "a register write saved %u bytes at %x", (unsigned)s_save_size, (unsigned)s_save_start);
    CHECK(memcmp(s_ram + RAM_SIZE, clock, CLOCK_SIZE) == 0, "the saved clock is not as expected");

    poweron(cart, now + 2 * DAY + 3600);
    check_clock(cart, "saved clock, two days later", 262, 4, 20, 10);
    poweron(cart, now + 2 * DAY + 3601);
    check_clock(cart, "powered on again", 262, 4, 20, 11);

    /* its latched half can be older */
    memcpy(s_ram + RAM_SIZE, clock, CLOCK_SIZE);
    memset(s_ram + RAM_SIZE + 20, 0xff, 20);
    poweron(cart, now + 60);
    check_clock(cart, "clock from another emulator", 260, 3, 21, 10);

    /* RAM bank 4 of a 32 KiB cart would start at the clock */
    memcpy(before, s_ram + RAM_SIZE, CLOCK_SIZE);
    fill(cart, 0x4000, 4);
    fill(cart, 0xa000, 0x55);
    CHECK(memcmp(before, s_ram + RAM_SIZE, CLOCK_SIZE) == 0, "a RAM write reached the clock");
    memset(block, 0xee, BLOCK);
    read_gb_cart(cart, 0xa000, block, BLOCK);
    CHECK(block[0] == 0xee, "a RAM read reached the clock");
    fill(cart, 0x0000, 0);
    read_gb_cart(cart, 0xa000, block, BLOCK);
    CHECK(block[0] == 0xff, "disabled RAM read %02x, expected ff", block[0]);
}

static void test_saved_clock_after_2038(struct gb_cart* cart)
{
    /* 2040-01-01, past 32 bits of signed seconds */
    const int64_t now = INT64_C(2208988800);

    forget_clock();
    poweron(cart, now);
    set_clock(cart, 300, 1, 2, 3);
    poweron(cart, now + DAY + 5);
    check_clock(cart, "clock saved in 2040, a day later", 301, 1, 2, 8);
}

static void test_bad_saved_clock(struct gb_cart* cart)
{
    const int64_t now = (int64_t)20807 * DAY;
    uint8_t* clock = s_ram + RAM_SIZE;

    forget_clock();
    poweron(cart, 1000);
    poweron(cart, now);
    check_clock(cart, "saved while the host's clock was not set", 71, 0, 0, 0);

    memset(clock, 0xff, CLOCK_SIZE);
    poweron(cart, now);
    check_clock(cart, "save padded with ff", 71, 0, 0, 0);

    forget_clock();
    poweron(cart, now);
    memset(clock, 0xff, 20);
    poweron(cart, now);
    latch(cart);
    CHECK(read_reg(cart, REG_HOURS) == 0x1f && read_reg(cart, REG_DAYS_H) == 0xc1,
            "bits the clock does not have were loaded");
}

int main(void)
{
    struct gb_cart cart;

    s_rom[0x147] = 0x10; /* MBC3 + RTC + RAM + battery */
    s_rom[0x149] = 0x03; /* 32 KiB */

    memset(&cart, 0, sizeof(cart));
    init_gb_cart(&cart, NULL, init_rom, release, NULL, init_ram, release,
            NULL, &s_iclock, NULL, NULL, NULL, NULL);
    CHECK(cart.read_gb_cart != NULL, "cart did not load");
    if (cart.read_gb_cart == NULL)
        return 1;

    test_latch(&cart);
    test_no_saved_clock(&cart);
    test_days(&cart);
    test_write(&cart);
    test_saved_clock(&cart);
    test_saved_clock_after_2038(&cart);
    test_bad_saved_clock(&cart);

    if (s_failures)
    {
        fprintf(stderr, "test_gb_cart_clock: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("test_gb_cart_clock: all checks passed\n");
    return 0;
}
