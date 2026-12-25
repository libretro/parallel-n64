/* test_cart_eeprom -- EEPROM block reads over the joybus.
 *
 *  - an 8-byte read returns the block with no error;
 *  - a longer read (libdragon asks for 9) returns the block too, leaves the
 *    bytes past it alone and sets the timeout bit;
 *  - a shorter read fails and returns nothing.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include "../mupen64plus-core/src/device/cart/cart.c"
#include "../mupen64plus-core/src/device/cart/eeprom.c"

#include <stdio.h>

void DebugMessage(int level, const char *message, ...) { (void)level; (void)message; }

/* the rest of the unit's callees, never reached here */
m64p_rom_settings ROM_SETTINGS;
void init_af_rtc(struct af_rtc* r, void* c, const struct clock_backend_interface* i) { (void)r; (void)c; (void)i; }
void poweron_af_rtc(struct af_rtc* r) { (void)r; }
void af_rtc_read_block(struct af_rtc* r, uint8_t b, uint8_t* d, uint8_t* s) { (void)r; (void)b; (void)d; (void)s; }
void af_rtc_write_block(struct af_rtc* r, uint8_t b, const uint8_t* d, uint8_t* s) { (void)r; (void)b; (void)d; (void)s; }
void init_cart_rom(struct cart_rom* c, uint8_t* r, size_t n, struct r4300_core* k, struct pi_controller* p) { (void)c; (void)r; (void)n; (void)k; (void)p; }
void poweron_cart_rom(struct cart_rom* c) { (void)c; }
void init_flashram(struct flashram* f, uint32_t t, void* s, const struct storage_backend_interface* i) { (void)f; (void)t; (void)s; (void)i; }
void poweron_flashram(struct flashram* f) { (void)f; }
void read_flashram(void* o, uint32_t a, uint32_t* v) { (void)o; (void)a; (void)v; }
void write_flashram(void* o, uint32_t a, uint32_t v, uint32_t m) { (void)o; (void)a; (void)v; (void)m; }
void init_sram(struct sram* s, void* t, const struct storage_backend_interface* i) { (void)s; (void)t; (void)i; }
void read_sram(void* o, uint32_t a, uint32_t* v) { (void)o; (void)a; (void)v; }
void write_sram(void* o, uint32_t a, uint32_t v, uint32_t m) { (void)o; (void)a; (void)v; (void)m; }
#define DMA_STUBS(dev) \
    unsigned int dev##_dma_read(void* o, const uint8_t* d, uint32_t da, uint32_t ca, uint32_t n) { (void)o; (void)d; (void)da; (void)ca; (void)n; return 0; } \
    unsigned int dev##_dma_write(void* o, uint8_t* d, uint32_t da, uint32_t ca, uint32_t n) { (void)o; (void)d; (void)da; (void)ca; (void)n; return 0; }
DMA_STUBS(cart_rom)
DMA_STUBS(flashram)
DMA_STUBS(sram)

static uint8_t s_mem[0x200];

static uint8_t* mem_data(const void* storage) { return (uint8_t*)storage; }
static size_t mem_size(const void* storage) { (void)storage; return sizeof(s_mem); }
static void mem_save(void* storage, size_t start, size_t size)
{
    (void)storage; (void)start; (void)size;
}

static const struct storage_backend_interface s_imem =
{
    mem_data, mem_size, mem_save
};

static struct cart s_cart;
static uint8_t s_reply[16];
static int s_failures;

#define CHECK(cond, what) \
    do { if (!(cond)) { printf("FAIL: %s\n", what); s_failures++; } } while (0)

/* read block 5 asking for `size` bytes; returns the Rx byte */
static uint8_t read_block(uint8_t size)
{
    const uint8_t tx = 2;
    const uint8_t tx_buf[2] = { JCMD_EEPROM_READ, 5 };
    uint8_t rx = size;

    memset(s_reply, 0xaa, sizeof(s_reply));
    g_ijoybus_device_cart.process(&s_cart, &tx, tx_buf, &rx, s_reply);
    return rx;
}

int main(void)
{
    unsigned i;

    for (i = 0; i < sizeof(s_mem); i++)
        s_mem[i] = (uint8_t)(i * 7 + 1);
    init_eeprom(&s_cart.eeprom, JDT_EEPROM_4K, s_mem, &s_imem);

    CHECK(read_block(8) == 8, "EEPROM: an 8-byte read has no error");
    CHECK(memcmp(s_reply, s_mem + 5 * 8, 8) == 0, "EEPROM: an 8-byte read returns the block");

    CHECK(read_block(9) == (9 | 0x40), "EEPROM: a 9-byte read times out");
    CHECK(memcmp(s_reply, s_mem + 5 * 8, 8) == 0, "EEPROM: a 9-byte read returns the block");
    CHECK(s_reply[8] == 0xaa, "EEPROM: a 9-byte read leaves the ninth byte");

    CHECK(read_block(7) == (7 | 0x40), "EEPROM: a 7-byte read fails");
    CHECK(s_reply[0] == 0xaa, "EEPROM: a 7-byte read returns nothing");

    if (s_failures) {
        printf("test_cart_eeprom: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("test_cart_eeprom: all checks passed\n");
    return 0;
}
