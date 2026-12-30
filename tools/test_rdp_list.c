/* RDP command lists read where they are (Graphics/RDP/RDP_state.c): every
 * command runs once, whole and in order, however the list is cut up and
 * wherever it lies; and when a frame made of lists is one to show. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../Graphics/RDP/RDP_state.h"
#include "../Graphics/RSP/RSP_state.h"

#define RDRAM_BYTES 0x800000
#define MAX_RUN     4096

GFX_INFO gfx_info;
RSPInfo __RSP;

void RSP_CheckDLCounter(void)
{
}

static unsigned int regs[4]; /* CURRENT, END, STATUS, START */
static uint32_t dmem[0x1000 / 4];
static uint32_t *rdram;
static uint32_t ran[MAX_RUN];
static unsigned ran_words, borrowed, failed;

static unsigned words_of(unsigned cmd)
{
   static const unsigned triangles[8] = { 8, 12, 24, 28, 24, 28, 40, 44 };
   if (cmd >= 0x08 && cmd <= 0x0f)
      return triangles[cmd - 8];
   return cmd == 0x24 || cmd == 0x25 ? 4 : 2;
}

static void check(int ok, const char *what)
{
   if (ok)
      return;
   failed++;
   printf("FAILED: %s\n", what);
}

/* what is seen ahead of each command: the first word of the next, or 0 */
static uint32_t ahead[MAX_RUN][2];
static unsigned looks;

static void command(uint32_t w0, uint32_t w1)
{
   const unsigned cmd   = (w0 >> 24) & 0x3f;
   const unsigned words = words_of(cmd);
   const char *at       = (const char*)__RDP.cmd;

   check(w0 == __RDP.cmd[0] && w1 == __RDP.cmd[1] && __RSP.w0 == w0 && __RSP.w1 == w1, "the first two words");
   check(__RSP.cmd == cmd && __RSP.bLLE, "the command and the kind of list");
   if (words == 4)
      check(__RDP.w2 == __RDP.cmd[2] && __RDP.w3 == __RDP.cmd[3], "a rectangle's other two");
   if (   (at >= (const char*)rdram && at < (const char*)rdram + RDRAM_BYTES)
       || (at >= (const char*)dmem && at < (const char*)dmem + sizeof(dmem)))
      borrowed++;
   if (ran_words + words <= MAX_RUN)
      memcpy(ran + ran_words, __RDP.cmd, words * 4);
   ran_words += words;
   if (looks < MAX_RUN)
   {
      uint32_t at = 0, next = 0, second = 0;
      ahead[looks][0] = RDP_PeekCommand(&at, &next, &second) ? next : 0;
      ahead[looks][1] = ahead[looks][0] && RDP_PeekCommand(&at, &next, &second) ? next : 0;
      looks++;
   }
}

static bool feed(uint32_t from, uint32_t to)
{
   RDPCommand commands[64];
   unsigned i;
   bool any;

   for (i = 0; i < 64; i++)
      commands[i] = command;
   regs[0] = from;
   regs[1] = to;
   any = RDP_ProcessList(commands);
   check(!any || regs[0] == to, "CURRENT is END after a list");
   check(!__RSP.bLLE, "the end of a list");
   return any;
}

/* one of every command and some more, ending in a sync full */
static unsigned make_list(uint32_t *list, unsigned *commands)
{
   unsigned n = 0, i, k;

   for (i = 0; i < 90; i++)
   {
      const unsigned cmd   = i == 89 ? 0x29 : i < 64 ? (i * 37 + 8) & 63 : 8 + (i & 7);
      const unsigned words = words_of(cmd);
      for (k = 0; k < words; k++)
         list[n + k] = (uint32_t)(n + k) * 0x9E3779B1u;
      list[n] = (list[n] & 0xffffff) | (uint32_t)(cmd | (i & 1 ? 0xc0 : 0)) << 24;
      n += words;
   }
   *commands = 90;
   return n;
}

static void check_ran(const uint32_t *list, unsigned words, const char *what)
{
   check(ran_words == words && !memcmp(ran, list, words * 4), what);
   check(__RDP.cmd_ptr == 0, "nothing left of a whole list");
   ran_words = 0;
}

static void test_lists(void)
{
   static uint32_t list[MAX_RUN];
   unsigned commands, i, step;
   const unsigned words = make_list(list, &commands);

   /* whole, in RDRAM: none is copied */
   memcpy(rdram + 0x1000 / 4, list, words * 4);
   borrowed = 0;
   feed(0x1000, 0x1000 + words * 4);
   check_ran(list, words, "a whole list");
   check(borrowed == commands, "a whole list is read where it is");

   /* in two, cut anywhere */
   for (i = 2; i < words; i += 2)
   {
      feed(0x1000, 0x1000 + i * 4);
      feed(0x1000 + i * 4, 0x1000 + words * 4);
      check_ran(list, words, "a list in two");
   }

   /* in small pieces, through DMEM, over its end */
   for (step = 2; step <= 48; step += 2)
   {
      uint32_t at = 0xf80;
      regs[2] = 1;
      for (i = 0; i < words; i += step)
      {
         const unsigned n = words - i < step ? words - i : step;
         unsigned k;
         for (k = 0; k < n; k++)
            dmem[((at >> 2) + k) & 0x3ff] = list[i + k];
         feed(at, at + n * 4);
         at = (at + n * 4) & 0xfff;
      }
      regs[2] = 0;
      check_ran(list, words, "a list in pieces through DMEM");
   }

   /* a KSEG address, and over the end of RDRAM */
   for (i = 0; i < words; i++)
      rdram[(0x7fff00 / 4 + i) & (RDRAM_BYTES / 4 - 1)] = list[i];
   feed(0xa07fff00u, 0xa07fff00u + words * 4);
   check_ran(list, words, "a list over the end of RDRAM");

   /* the last command of RDRAM: nothing past it is read */
   rdram[RDRAM_BYTES / 4 - 2] = 0x27000000;
   rdram[RDRAM_BYTES / 4 - 1] = 0x12345678;
   feed(0x7ffff8, 0x800000);
   check_ran(rdram + RDRAM_BYTES / 4 - 2, 2, "the last command of RDRAM");

   check(!feed(0x2000, 0x2000) && !feed(0x2000, 0x1000) && !ran_words, "no list");

   /* a reset forgets the half of a command */
   rdram[0x1000 / 4] = 0x0f000000;
   feed(0x1000, 0x1010);
   RDP_ResetList();
   rdram[0x1000 / 4] = 0x27000000;
   feed(0x1000, 0x1008);
   check_ran(rdram + 0x1000 / 4, 2, "a list after a reset");
}

static void one(unsigned cmd)
{
   rdram[0x1000 / 4] = (uint32_t)cmd << 24;
   feed(0x1000, 0x1008);
   ran_words = 0;
}

static void test_frames(void)
{
   RDP_ResetList();
   check(!RDP_FrameDue(), "no list, no frame");

   /* a program that never sends a sync full */
   one(0x36);
   check(RDP_FrameDue(), "a list without a sync full");
   check(!RDP_FrameDue(), "the same frame once");
   one(0x36);
   check(RDP_FrameDue(), "the next of them");

   /* one that does: not half a frame, unless it stops there */
   one(0x36);
   one(0x29);
   check(RDP_FrameDue(), "a sync full");
   one(0x36);
   check(!RDP_FrameDue(), "half a frame");
   one(0x36);
   check(!RDP_FrameDue(), "still half a frame");
   one(0x29);
   one(0x36);
   check(RDP_FrameDue(), "a frame, and the next begun");
   one(0x29);
   check(RDP_FrameDue(), "the next");
   one(0x36);
   check(!RDP_FrameDue(), "a last list");
   check(RDP_FrameDue(), "a last list without a sync full");
   check(!RDP_FrameDue(), "and no more");

   /* which list a frame begins with */
   RDP_ResetList();
   check(RDP_FrameBegins(), "the first list of all");
   one(0x36);
   check(!RDP_FrameBegins(), "one that goes on");
   one(0x29);
   check(RDP_FrameBegins(), "the one after a sync full, before it is shown");
   one(0x36);
   check(!RDP_FrameBegins() && RDP_FrameDue(), "the next is under way as it is shown");
   check(!RDP_FrameBegins(), "and still after");
   check(!RDP_FrameDue() || RDP_FrameBegins(), "over once no list comes");
   RDP_ResetList();
   one(0x36);
   check(!RDP_FrameBegins() && RDP_FrameDue() && RDP_FrameBegins(), "without a sync full, shown is over");
}

/* triangles in a display list: @halves commands before the last */
static bool half1(unsigned halves)
{
   unsigned i;
   const uint32_t first = 0xcf123456u;

   for (i = 0; i < halves; i++)
   {
      rdram[0x3000 / 4 + 2 * i]     = (i + 1 == halves ? 0xb3000000u : 0xb4000000u);
      rdram[0x3000 / 4 + 2 * i + 1] = i + 1;
   }
   __RSP.PCi   = 0;
   __RSP.PC[0] = 0x3000;
   __RSP.w0    = 0xb4000000u;
   __RSP.w1    = first;
   __RSP.count = -1;
   return RDP_Half1(first);
}

static void test_half1(void)
{
   check(half1(RDP_CMD_WORDS - 1), "a triangle in a display list");
   check(__RSP.cmd == 0x0f && __RSP.w0 == 0xcf123456u && __RSP.w1 == 1
         && __RDP.cmd[0] == 0xcf123456u && __RDP.cmd[RDP_CMD_WORDS - 1] == RDP_CMD_WORDS - 1, "its words");
   check(!half1(RDP_CMD_WORDS), "one too long");
   check(!half1(3000), "one far too long");
}

/* an image, a rectangle of four words, a sync and a fill, handed over whole and
 * in two pieces */
static void test_ahead(void)
{
   static const uint32_t list[10] = {
      0x3f10013fu, 0x00100000u, 0x24000000u, 0, 0, 0, 0xe7000000u, 0, 0xf6000000u, 0 };
   uint32_t at = 0, w0, w1;
   memcpy(rdram + 0x4000 / 4, list, sizeof(list));
   regs[2] = 0;
   looks   = 0;
   feed(0x4000, 0x4028);
   check(looks == 4 && ahead[0][0] == 0xe4000000u && ahead[0][1] == 0xe7000000u, "past a rectangle, with a display list's top bits");
   check(ahead[2][0] == 0xf6000000u && !ahead[2][1] && !ahead[3][0], "and not past the end");
   looks = 0;
   feed(0x4000, 0x4010);
   check(looks == 1 && ahead[0][0] == 0xe4000000u && !ahead[0][1], "nor past a piece");
   feed(0x4010, 0x4028);
   check(looks == 4 && ahead[1][0] == 0xe7000000u && ahead[1][1] == 0xf6000000u, "a command of two pieces has the second's behind it");
   check(!RDP_PeekCommand(&at, &w0, &w1), "nothing without a list");
}

int main(void)
{
   rdram = (uint32_t*)calloc(1, RDRAM_BYTES);
   if (!rdram)
      return 1;
   gfx_info.RDRAM           = (unsigned char*)rdram;
   gfx_info.DMEM            = (unsigned char*)dmem;
   gfx_info.DPC_CURRENT_REG = &regs[0];
   gfx_info.DPC_END_REG     = &regs[1];
   gfx_info.DPC_STATUS_REG  = &regs[2];
   gfx_info.DPC_START_REG   = &regs[3];
   RDP_ResetList();
   test_lists();
   test_frames();
   test_half1();
   test_ahead();
   free(rdram);
   printf("%u failed\n", failed);
   return failed != 0;
}
