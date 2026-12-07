/* Killer Instinct Gold's FPS Unlock: the code the core writes into the
 * game's memory (libretro/patch_manager/kigold), run here for what it
 * does at the game's vertical blanks.
 *
 *   make platform=unix test_kigold_guest && ./test_kigold_guest
 *
 * The code is the VR4300's, so this steps it: the instructions a C
 * compiler makes of integer code, in memory laid out as the game's, with
 * the game's own functions it calls standing as returns. Each of the four
 * cartridges' code is run. An instruction not known here fails the check
 * that ran into it, with its word. */
#include <stdio.h>
#include <string.h>

#include "patch_manager/patch_manager.h"
#include "patch_manager/kigold/kig_fps_code.h"
#include "patch_manager/kigold/kig_versions.h"

static int kgt_failures;
#define KGT_CHECK(c, what) do { if (!(c)) { printf("FAIL (line %d, %s): %s\n", __LINE__, kgt_name, what); kgt_failures++; } } while (0)

#define KGT_RAM_WORDS 0x100000u   /* 4 MiB */
static uint32_t kgt_ram[KGT_RAM_WORDS];
static const char *kgt_name;
#define KGT_W(address) kgt_ram[((address) & 0x3FFFFFu) >> 2]

/* where a call made from here returns to, and the stack */
#define KGT_DONE  0x803F0000u
#define KGT_STACK 0x803E0000u

static uint32_t kgt_reg[32];
static uint32_t kgt_hi, kgt_lo;
static uint32_t kgt_freg[32];   /* the FPU's registers, single precision's bits */
static int kgt_fcond;
static int kgt_bad;

static float kgt_float(uint32_t bits)
{
   float f;
   memcpy(&f, &bits, 4);
   return f;
}

static uint32_t kgt_bits(float f)
{
   uint32_t bits;
   memcpy(&bits, &f, 4);
   return bits;
}

static uint32_t kgt_load(uint32_t address, unsigned bytes)
{
   uint32_t word = KGT_W(address);
   unsigned at   = address & 3;
   if (bytes == 4)
      return word;
   if (bytes == 2)
      return (word >> ((2 - at) * 8)) & 0xFFFFu;
   return (word >> ((3 - at) * 8)) & 0xFFu;
}

static void kgt_store(uint32_t address, unsigned bytes, uint32_t value)
{
   uint32_t *word = &KGT_W(address);
   unsigned at    = address & 3;
   if (bytes == 4)
      *word = value;
   else if (bytes == 2)
   {
      unsigned shift = (2 - at) * 8;
      *word = (*word & ~(0xFFFFu << shift)) | ((value & 0xFFFFu) << shift);
   }
   else
   {
      unsigned shift = (3 - at) * 8;
      *word = (*word & ~(0xFFu << shift)) | ((value & 0xFFu) << shift);
   }
}

/* One instruction at pc; where the next is. *taken says whether a branch
 * or jump goes to *target after the instruction that follows it, and
 * *skip that the one that follows is not to run (a likely branch not
 * taken). */
static void kgt_step(uint32_t pc, int *taken, uint32_t *target, int *skip)
{
   uint32_t op     = KGT_W(pc);
   unsigned rs     = (op >> 21) & 31, rt = (op >> 16) & 31, rd = (op >> 11) & 31;
   unsigned shift  = (op >> 6) & 31;
   uint32_t imm    = op & 0xFFFFu;
   uint32_t simm   = (imm & 0x8000u) ? (imm | 0xFFFF0000u) : imm;
   uint32_t branch = pc + 4 + (simm << 2);
   uint32_t s      = kgt_reg[rs], t = kgt_reg[rt];
   int cond        = -1, likely = 0, link = 0;

   *taken = 0;
   *skip  = 0;
   switch (op >> 26)
   {
      case 0:
         switch (op & 63)
         {
            case 0x00: kgt_reg[rd] = t << shift; break;
            case 0x02: kgt_reg[rd] = t >> shift; break;
            case 0x03: kgt_reg[rd] = (uint32_t)((int32_t)t >> shift); break;
            case 0x04: kgt_reg[rd] = t << (s & 31); break;
            case 0x06: kgt_reg[rd] = t >> (s & 31); break;
            case 0x07: kgt_reg[rd] = (uint32_t)((int32_t)t >> (s & 31)); break;
            case 0x08: *taken = 1; *target = s; break;
            case 0x09: *taken = 1; *target = s; kgt_reg[rd] = pc + 8; break;
            case 0x10: kgt_reg[rd] = kgt_hi; break;
            case 0x12: kgt_reg[rd] = kgt_lo; break;
            case 0x18:
            {
               int32_t a = (int32_t)s, b = (int32_t)t;
               /* (the product's low word is all the code here takes) */
               kgt_lo = (uint32_t)a * (uint32_t)b;
               kgt_hi = 0;
               break;
            }
            case 0x19: kgt_lo = s * t; kgt_hi = 0; break;
            case 0x1A:
               if (t)
               {
                  kgt_lo = (uint32_t)((int32_t)s / (int32_t)t);
                  kgt_hi = (uint32_t)((int32_t)s % (int32_t)t);
               }
               break;
            case 0x1B:
               if (t)
               {
                  kgt_lo = s / t;
                  kgt_hi = s % t;
               }
               break;
            case 0x20: case 0x21: kgt_reg[rd] = s + t; break;
            case 0x22: case 0x23: kgt_reg[rd] = s - t; break;
            case 0x24: kgt_reg[rd] = s & t; break;
            case 0x25: kgt_reg[rd] = s | t; break;
            case 0x26: kgt_reg[rd] = s ^ t; break;
            case 0x27: kgt_reg[rd] = ~(s | t); break;
            case 0x2A: kgt_reg[rd] = (int32_t)s < (int32_t)t; break;
            case 0x2B: kgt_reg[rd] = s < t; break;
            default: kgt_bad = 1; break;
         }
         break;
      case 1:
         if (rt == 0 || rt == 2)
            cond = (int32_t)s < 0;
         else if (rt == 1 || rt == 3)
            cond = (int32_t)s >= 0;
         else
            kgt_bad = 1;
         likely = (rt & 2) != 0;
         break;
      case 2: *taken = 1; *target = (pc & 0xF0000000u) | ((op & 0x3FFFFFFu) << 2); break;
      case 3: *taken = 1; *target = (pc & 0xF0000000u) | ((op & 0x3FFFFFFu) << 2); link = 1; break;
      case 4: cond = s == t; break;
      case 5: cond = s != t; break;
      case 6: cond = (int32_t)s <= 0; break;
      case 7: cond = (int32_t)s > 0; break;
      case 20: cond = s == t; likely = 1; break;
      case 21: cond = s != t; likely = 1; break;
      case 22: cond = (int32_t)s <= 0; likely = 1; break;
      case 23: cond = (int32_t)s > 0; likely = 1; break;
      case 8: case 9: kgt_reg[rt] = s + simm; break;
      case 10: kgt_reg[rt] = (int32_t)s < (int32_t)simm; break;
      case 11: kgt_reg[rt] = s < simm; break;
      case 12: kgt_reg[rt] = s & imm; break;
      case 13: kgt_reg[rt] = s | imm; break;
      case 14: kgt_reg[rt] = s ^ imm; break;
      case 15: kgt_reg[rt] = imm << 16; break;
      case 32:
      {
         uint32_t v = kgt_load(s + simm, 1);
         kgt_reg[rt] = (v & 0x80u) ? (v | 0xFFFFFF00u) : v;
         break;
      }
      case 33:
      {
         uint32_t v = kgt_load(s + simm, 2);
         kgt_reg[rt] = (v & 0x8000u) ? (v | 0xFFFF0000u) : v;
         break;
      }
      case 17:
         /* the FPU, single precision: what kig_fps.c's arithmetic comes to */
         if (rs == 0)
            kgt_reg[rt] = kgt_freg[rd];
         else if (rs == 4)
            kgt_freg[rd] = t;
         else if (rs == 8)
         {
            cond   = (rt & 1) ? kgt_fcond : !kgt_fcond;
            likely = (rt & 2) != 0;
         }
         else if (rs == 16)
         {
            float a = kgt_float(kgt_freg[rd]), b = kgt_float(kgt_freg[rt]);
            switch (op & 63)
            {
               case 0: kgt_freg[shift] = kgt_bits(a + b); break;
               case 1: kgt_freg[shift] = kgt_bits(a - b); break;
               case 2: kgt_freg[shift] = kgt_bits(a * b); break;
               case 3: kgt_freg[shift] = kgt_bits(a / b); break;
               case 6: kgt_freg[shift] = kgt_freg[rd]; break;
               case 7: kgt_freg[shift] = kgt_bits(-a); break;
               case 0x32: kgt_fcond = a == b; break;
               case 0x3C: kgt_fcond = a < b; break;
               case 0x3E: kgt_fcond = a <= b; break;
               default: kgt_bad = 1; break;
            }
         }
         else if (rs == 20 && (op & 63) == 0x20)
            kgt_freg[shift] = kgt_bits((float)(int32_t)kgt_freg[rd]);
         else
            kgt_bad = 1;
         break;
      case 49: kgt_freg[rt] = kgt_load(s + simm, 4); break;
      case 57: kgt_store(s + simm, 4, kgt_freg[rt]); break;
      case 35: kgt_reg[rt] = kgt_load(s + simm, 4); break;
      case 36: kgt_reg[rt] = kgt_load(s + simm, 1); break;
      case 37: kgt_reg[rt] = kgt_load(s + simm, 2); break;
      case 40: kgt_store(s + simm, 1, t); break;
      case 41: kgt_store(s + simm, 2, t); break;
      case 43: kgt_store(s + simm, 4, t); break;
      default: kgt_bad = 1; break;
   }
   if (link)
      kgt_reg[31] = pc + 8;
   if (cond >= 0)
   {
      if (cond)
      {
         *taken  = 1;
         *target = branch;
      }
      else if (likely)
         *skip = 1;
   }
   kgt_reg[0] = 0;
   if (kgt_bad)
      printf("FAIL (%s): an instruction this does not step, %08X at %08X\n",
            kgt_name, (unsigned)op, (unsigned)pc);
}

/* Runs from entry as called with three arguments; where it left: the
 * return address given it, or other, which a way in jumps to instead */
static uint32_t kgt_call(uint32_t entry, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t other)
{
   uint32_t pc = entry;
   unsigned steps;

   kgt_reg[4]  = a0;
   kgt_reg[5]  = a1;
   kgt_reg[6]  = a2;
   kgt_reg[29] = KGT_STACK;
   kgt_reg[31] = KGT_DONE;
   for (steps = 0; steps < 200000 && !kgt_bad; steps++)
   {
      int taken, skip, taken2, skip2;
      uint32_t target = 0, target2 = 0;

      if (pc == KGT_DONE || pc == other)
         return pc;
      kgt_step(pc, &taken, &target, &skip);
      if (skip)
      {
         pc += 8;
         continue;
      }
      if (!taken)
      {
         pc += 4;
         continue;
      }
      /* the instruction after a branch runs before where it goes */
      kgt_step(pc + 4, &taken2, &target2, &skip2);
      pc = target;
   }
   kgt_bad = 1;
   return 0;
}

struct kgt_version
{
   const char *kv_name;
   const uint32_t *kv_code;
   unsigned kv_words;
   uint32_t kv_queue, kv_wait, kv_pause, kv_message, kv_fight0, kv_fight1;
   uint32_t kv_tick, kv_sound1, kv_sound2, kv_camera, kv_view;
};

#define KGT_VERSION(name, v, code) \
   { name, code, sizeof(code) / 4, KIG_##v##_QUEUE, KIG_##v##_WAIT, KIG_##v##_PAUSE, \
     KIG_##v##_MESSAGE, KIG_##v##_FIGHT0, KIG_##v##_FIGHT1, KIG_##v##_TICK, \
     KIG_##v##_SOUND1, KIG_##v##_SOUND2, KIG_##v##_CAMERA, KIG_##v##_VIEW }

static const struct kgt_version kgt_versions[] = {
   KGT_VERSION("USA 1.0", R0, kig_fps_code_r0),
   KGT_VERSION("USA 1.1", R1, kig_fps_code_r1),
   KGT_VERSION("USA 1.2", R2, kig_fps_code_r2),
   KGT_VERSION("Europe", EU, kig_fps_code_eu)
};

/* A function of the game's that returns, with nothing in $v0 */
static void kgt_returns(uint32_t address)
{
   KGT_W(address)     = 0x03E00008u;   /* jr $ra */
   KGT_W(address + 4) = 0x00001025u;   /* move $v0, $zero */
}

/* The scheduler at a vertical blank, then the main loop's question;
 * nonzero where the loop goes through for it */
static int kgt_vblank(const struct kgt_version *v)
{
   kgt_call(KIG_RETRACE, v->kv_queue, 0, 0, 0);
   return kgt_call(KIG_VBLANK, 0, 0, 0, v->kv_wait) == KGT_DONE;
}

/* A tick's pass through the loop, the fight's tick asking the picture
 * for message (or for none), and every vertical blank after it up to the
 * next tick's: how many pictures there were between */
static unsigned kgt_tick(const struct kgt_version *v, uint32_t message)
{
   unsigned i, between = 0;

   KGT_CHECK(!kgt_load(v->kv_pause, 1) && !KGT_W(v->kv_message),
         "a tick's vertical blank: the pause flag and the message's word as the game left them");
   KGT_W(v->kv_message) = message;
   kgt_call(KIG_SOUND2, 0, 0, 0, 0);
   KGT_CHECK(KGT_W(v->kv_message) == message, "the tick's own picture: the message as the tick left it");
   /* (the picture's code draws it and, not paused, takes the word back) */
   KGT_W(v->kv_message) = 0;
   for (i = 0; i < 8; i++)
   {
      if (!kgt_vblank(v))
         continue;
      if (kgt_load(v->kv_pause, 1) != 2)
         return between;
      between++;
      KGT_CHECK(!KGT_W(v->kv_message), "a picture between two ticks begins with no message asked for");
      kgt_call(KIG_SOUND2, 0, 0, 0, 0);
      KGT_CHECK(KGT_W(v->kv_message) == message, "a picture between two ticks shows what the tick asked for, no more");
   }
   KGT_CHECK(0, "a tick's vertical blank follows");
   return between;
}

/* A tick's pass through the loop with a picture: the tick, the camera's
 * step leaving the camera's first word at along, its fourth at height and
 * the same two of its second half - the first with the screen's shake on
 * it - at along and height + shake. Then every vertical blank up to the
 * next tick's; got is those four as the picture between has them. Nonzero
 * where there was one. */
static int kgt_camera_tick(const struct kgt_version *v, float along, float height, float shake, float *got)
{
   unsigned i;
   int between = 0;

   kgt_call(KIG_TICK, 0, 0, 0, 0);
   kgt_call(KIG_CAMERA, 0, 0, 0, 0);
   KGT_W(v->kv_view + 4 * 0) = kgt_bits(along);
   KGT_W(v->kv_view + 4 * 3) = kgt_bits(height);
   KGT_W(v->kv_view + 4 * 5) = kgt_bits(along);
   KGT_W(v->kv_view + 4 * 8) = kgt_bits(height + shake);
   kgt_call(KIG_SOUND2, 0, 0, 0, 0);
   for (i = 0; i < 8; i++)
   {
      if (!kgt_vblank(v))
         continue;
      if (kgt_load(v->kv_pause, 1) != 2)
      {
         KGT_CHECK(kgt_float(KGT_W(v->kv_view + 4 * 0)) == along
               && kgt_float(KGT_W(v->kv_view + 4 * 3)) == height
               && kgt_float(KGT_W(v->kv_view + 4 * 5)) == along
               && kgt_float(KGT_W(v->kv_view + 4 * 8)) == height + shake,
               "a tick's vertical blank: the camera as its step left it");
         return between;
      }
      between = 1;
      got[0]  = kgt_float(KGT_W(v->kv_view + 4 * 0));
      got[1]  = kgt_float(KGT_W(v->kv_view + 4 * 3));
      got[2]  = kgt_float(KGT_W(v->kv_view + 4 * 5));
      got[3]  = kgt_float(KGT_W(v->kv_view + 4 * 8));
   }
   KGT_CHECK(0, "a tick's vertical blank follows");
   return between;
}

/* The camera in the pictures between two ticks, at twice the game's
 * rate: half a step ahead. (Every figure here is one a float holds.) */
static void kgt_camera(const struct kgt_version *v)
{
   float got[4];

   kgt_camera_tick(v, 100.0f, 6.375f, 0.0f, got);
   kgt_camera_tick(v, 101.0f, 6.375f, 0.0f, got);
   KGT_CHECK(kgt_camera_tick(v, 102.0f, 6.375f, 0.0f, got), "a picture between two ticks");
   KGT_CHECK(got[0] == 102.5f && got[2] == 102.5f && got[1] == 6.375f && got[3] == 6.375f,
         "the camera goes ahead by half of its last step, both halves");
   /* the screen shakes: the second half jumps by it */
   kgt_camera_tick(v, 103.0f, 6.375f, 0.25f, got);
   KGT_CHECK(got[0] == 103.5f && got[2] == 103.5f && got[1] == 6.375f,
         "the camera goes on ahead while the screen shakes");
   KGT_CHECK(got[3] == 6.625f, "a shake's jump is not gone ahead with");
   kgt_camera_tick(v, 104.0f, 6.375f, -0.125f, got);
   KGT_CHECK(got[3] == 6.25f && got[2] == 104.5f, "nor one the other way");
   kgt_camera_tick(v, 105.0f, 6.375f, -0.125f, got);
   KGT_CHECK(got[3] == 6.25f && got[2] == 105.5f, "a shake held is held");
   kgt_camera_tick(v, 106.0f, 6.375f, 0.0f, got);
   KGT_CHECK(got[3] == 6.375f && got[2] == 106.5f, "its end is a jump as well");
   /* the second half leaving the first steadily is on its way */
   kgt_camera_tick(v, 107.0f, 6.375f, 0.25f, got);
   kgt_camera_tick(v, 108.0f, 6.375f, 0.5f, got);
   KGT_CHECK(got[3] == 7.0f && got[2] == 108.5f,
         "the second half goes ahead by its own step where the tick before stepped the same way");
   kgt_camera_tick(v, 109.0f, 6.375f, 1.0f, got);
   KGT_CHECK(got[3] == 7.5f, "and by no more than the tick before did");
}

static void kgt_run(const struct kgt_version *v, uint32_t rate)
{
   unsigned i, between;
   uint32_t pause_word = v->kv_pause & ~3u;

   kgt_name = v->kv_name;
   kgt_bad  = 0;
   memset(kgt_ram, 0, sizeof(kgt_ram));
   memset(kgt_reg, 0, sizeof(kgt_reg));
   for (i = 0; i < v->kv_words; i++)
      KGT_W(KIG_FPS_CODE + 4 * i) = v->kv_code[i];
   kgt_returns(0x80003910u);   /* osSendMesg: taken */
   kgt_returns(v->kv_tick);
   kgt_returns(v->kv_sound1);
   kgt_returns(v->kv_sound2);
   kgt_returns(v->kv_camera);
   /* a fight's code in memory, the game not paused */
   KGT_W(v->kv_fight0) = 0x40086000u;
   KGT_W(v->kv_fight1) = 0x11000007u;
   KGT_W(KIG_FPS_RATE) = rate;

   /* past the vertical blank the loop had before the scheduler was asked,
    * to a tick's */
   for (i = 0; i < 4 && !kgt_vblank(v); i++)
      ;
   KGT_CHECK(i < 4, "the loop goes through");
   kgt_tick(v, 0);

   between  = kgt_tick(v, 0xA000u);
   between += kgt_tick(v, 0xB000u);
   KGT_CHECK(between == (rate == 120 ? 2u : rate == 90 ? 1u : 0u),
         "a picture between every two ticks at twice the rate, every other two at one and a half, none at the game's");
   kgt_tick(v, 0);
   kgt_tick(v, 0);
   kgt_tick(v, 0xC000u);
   if (rate == 120)
      kgt_camera(v);
   KGT_CHECK(!kgt_load(v->kv_pause, 1) && !KGT_W(v->kv_message),
         "after it all: the pause flag and the message's word as the game left them");
   KGT_CHECK((KGT_W(pause_word) & ~(0xFFu << ((3 - (v->kv_pause & 3)) * 8))) == 0,
         "nothing beside the pause flag written");
   KGT_CHECK(!kgt_bad, "the code ran to its end");
}

int main(void)
{
   unsigned i;

   for (i = 0; i < sizeof(kgt_versions) / sizeof(kgt_versions[0]); i++)
   {
      kgt_run(&kgt_versions[i], 120);
      kgt_run(&kgt_versions[i], 90);
      kgt_run(&kgt_versions[i], 60);
   }
   if (kgt_failures)
   {
      printf("test_kigold_guest: %d failed\n", kgt_failures);
      return 1;
   }
   printf("test_kigold_guest: ok\n");
   return 0;
}
