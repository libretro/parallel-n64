/* test_gb_cart_clock -- the MBC3 clock through the Transfer Pak.
 *
 *  - the pak writes 32 bytes at a time, and Pokemon Stadium 2's GB Tower
 *    sends the 0 and the 1 that latch the clock in one such block: every
 *    block has to latch again;
 *  - the day counter has nine bits and a carry, however the day ends;
 *  - the clock counts from the host's time at power on, with no carry.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backends/api/clock_backend.h"
#include "backends/api/storage_backend.h"
#include "device/gb/gb_cart.h"

#define BLOCK 0x20
#define RAM_SIZE 0x8000
#define DAY 86400

enum { REG_SECONDS = 0x08, REG_MINUTES, REG_HOURS, REG_DAYS_L, REG_DAYS_H };

void DebugMessage(int level, const char *message, ...)
{
    (void)level; (void)message;
}

static uint8_t s_rom[0x8000];
static uint8_t s_ram[RAM_SIZE];
static time_t s_now;

static uint8_t* mem_data(const void* storage) { return (uint8_t*)storage; }

static size_t mem_size(const void* storage)
{
    return (storage == s_rom) ? sizeof(s_rom) : sizeof(s_ram);
}

static void mem_save(void* storage, size_t start, size_t size)
{
    (void)storage; (void)start; (void)size;
}

static const struct storage_backend_interface s_imem =
{
    mem_data, mem_size, mem_save
};

static time_t clock_now(void* clock) { (void)clock; return s_now; }

static const struct clock_backend_interface s_iclock = { clock_now };

static void init_rom(void* user_data, void** storage, const struct storage_backend_interface** istorage)
{
    (void)user_data;
    *storage = s_rom;
    *istorage = &s_imem;
}

static void init_ram(void* user_data, size_t ram_size, void** storage, const struct storage_backend_interface** istorage)
{
    (void)user_data; (void)ram_size;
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

static void poweron(struct gb_cart* cart, time_t now)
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

static void test_latch(struct gb_cart* cart)
{
    uint8_t before, after;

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
    const time_t now = (time_t)20807 * DAY + 13 * 3600 + 45 * 60 + 30;

    poweron(cart, now);
    check_clock(cart, "no saved clock", 71, 13, 45, 30);
    poweron(cart, now + DAY + 2 * 3600);
    check_clock(cart, "no saved clock, a day later", 72, 15, 45, 30);
}

static void test_days(struct gb_cart* cart)
{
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

    if (s_failures)
    {
        fprintf(stderr, "test_gb_cart_clock: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("test_gb_cart_clock: all checks passed\n");
    return 0;
}
