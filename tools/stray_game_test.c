/* stray_game_test -- games that run off into memory with nothing in it.
 *
 *   stray_game_test rom KIND FILE   write the test cartridge
 *   stray_game_test check RAMDUMP   check RAM after the "slide" one
 *
 * A console goes on, and so do its frames: retro_run has to come back with
 * every CPU core, and with no page of code more for every one passed.
 *
 *   fault    an instruction that is reserved, and no exception handler there
 *   again    the same, where the handler is an exception itself
 *   slot     the same, where the handler is a jump back to its own start, with
 *            an exception in the delay slot
 *   nothing  a jump past the RDRAM, where no memory answers
 *   cart     a jump past the end of the cartridge
 *   slide    a jump into 2 MB of zeros with code behind them, which has to be
 *            reached, and its time to have passed
 *
 * `make check-stray-game` runs them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROM_SIZE  0x100000
#define MARK      0x300
#define TIME      0x304
#define SLID      (0x200000 / 4)   /* instructions */

static unsigned char rom_[ROM_SIZE];
static unsigned at_ = 0x40;

static void op(unsigned long w)
{
   rom_[at_++] = (unsigned char)(w >> 24);
   rom_[at_++] = (unsigned char)(w >> 16);
   rom_[at_++] = (unsigned char)(w >> 8);
   rom_[at_++] = (unsigned char)w;
}

static void jump(unsigned long to)
{
   op(0x3c0d0000UL | to >> 16);    /* lui t5; ori t5; jr t5; nop */
   op(0x35ad0000UL | (to & 0xffff));
   op(0x01a00008UL);
   op(0);
}

static int make_rom(const char *kind, const char *path)
{
   static const unsigned long behind[] = {
      0x400b4800UL,                /* mfc0 t3, Count */
      0x3c08a000UL,                /* lui  t0, 0xa000 */
      0x016c5823UL,                /* subu t3, t3, t4 */
      0xad0b0000UL | TIME,         /* sw   t3, TIME(t0) */
      0x34091234UL,                /* ori  t1, zero, 0x1234 */
      0xad090000UL | MARK,         /* sw   t1, MARK(t0) */
      0x1000ffffUL,                /* b    . */
      0
   };
   unsigned i;
   FILE *f;
   memcpy(rom_, "\x80\x37\x12\x40\0\0\0\0\x80\0\x04\0", 12);
   memcpy(rom_ + 0x20, "STRAY GAME TEST     ", 20);
   rom_[0x3e] = 'E';
   op(0x3c08a440UL);               /* the VI goes: V_INTR 0, V_SYNC 525 */
   op(0xad00000cUL);
   op(0x3409020dUL);
   op(0xad090018UL);
   if (!strcmp(kind, "fault"))
      op(0x49000000UL);
   else if (!strcmp(kind, "again"))
   {
      op(0x3c0aa000UL);            /* lui t2, 0xa000 */
      op(0x34090034UL);            /* ori t1, zero, TEQ zero, zero */
      op(0xad490180UL);            /* sw  t1, 0x180(t2) */
      op(0x49000000UL);
   }
   else if (!strcmp(kind, "slot"))
   {
      op(0x3c0aa000UL);            /* lui t2, 0xa000 */
      op(0x3c090800UL);            /* lui t1; ori t1: j 0x80000180 */
      op(0x35290060UL);
      op(0xad490180UL);            /* sw  t1, 0x180(t2) */
      op(0x34090034UL);            /* ori t1, zero, TEQ zero, zero */
      op(0xad490184UL);            /* sw  t1, 0x184(t2) */
      op(0x49000000UL);
   }
   else if (!strcmp(kind, "nothing"))
      jump(0x80900000UL);
   else if (!strcmp(kind, "cart"))
      jump(0x90000000UL + ROM_SIZE);
   else if (!strcmp(kind, "slide"))
   {
      op(0x3c0aa050UL);            /* lui t2, 0xa050 */
      for (i = 0; i < sizeof(behind) / sizeof(behind[0]); i++)
      {
         op(0x3c090000UL | behind[i] >> 16);
         op(0x35290000UL | (behind[i] & 0xffff));
         op(0xad490000UL | i * 4);
      }
      op(0x400c4800UL);            /* mfc0 t4, Count */
      jump(0x80300000UL);
   }
   else
      return 2;
   if (!(f = fopen(path, "wb")) || fwrite(rom_, 1, ROM_SIZE, f) != ROM_SIZE)
      return 1;
   return fclose(f) != 0;
}

/* RDRAM is dumped in the host's word order */
static unsigned word(FILE *f, long at)
{
   unsigned v = 0;
   if (fseek(f, at, SEEK_SET) || fread(&v, 4, 1, f) != 1)
      return 0;
   return v;
}

int main(int argc, char **argv)
{
   if (argc == 4 && !strcmp(argv[1], "rom"))
      return make_rom(argv[2], argv[3]);
   if (argc == 3 && !strcmp(argv[1], "check"))
   {
      FILE *f = fopen(argv[2], "rb");
      unsigned mark, passed;
      if (!f)
         return 1;
      mark   = word(f, MARK);
      passed = word(f, TIME);
      fclose(f);
      if (mark != 0x1234)
      {
         printf("FAIL: the code behind the zeros was not reached\n");
         return 1;
      }
      /* (one or two cycles of COUNT an instruction, by core and option) */
      if (passed < SLID / 2 || passed > SLID * 3)
      {
         printf("FAIL: %u of COUNT for %u instructions\n", passed, SLID);
         return 1;
      }
      printf("ok: %u of COUNT for %u instructions\n", passed, SLID);
      return 0;
   }
   fprintf(stderr, "usage: %s rom KIND FILE | check RAMDUMP\n", argv[0]);
   return 2;
}
