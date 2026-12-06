/* Killer Instinct Gold (USA, 1.0): FPS Unlock, the game's side.
 *
 * The game's main loop (0x80010298) takes a message at each vertical blank
 * and goes through once for it: a tick of the game (0x8001178C: the pads,
 * and in a fight the fight's own tick at 0x801AE454) and the picture drawn
 * from what the tick left. Paused, it goes through without the tick and
 * draws the same picture again.
 *
 * With the console's vertical blank at 90 or 120 a second a tick is due at
 * 60 of them. kig_vblank_c counts the vertical blanks against the rate. At
 * one a tick is due at the loop runs as it always did. At one between two
 * ticks of a fight it goes through as it does paused, without the pause's
 * box, and draws what the last tick left; anywhere else it goes back to its
 * wait and the picture stays.
 *
 * So that the pictures move at every vertical blank, a tick's own picture
 * is not drawn where the tick left things but part of the way there from
 * where it found them: where the two fighters stood before the tick and
 * where the camera was before its step are kept, and after them fighters
 * and camera are put in between for the drawing, as far along as the
 * vertical blank is in time. The next vertical blank puts them back before
 * anything else runs. Nothing the game counts or decides runs more than
 * once a tick, and it goes on from what its own tick and the camera's own
 * step left.
 *
 * The addresses in these comments are the USA 1.0 cartridge's; the code
 * is built for each of the four with its own (kig_versions.h).
 *
 * Built for the VR4300 and kept at the foot of the main thread's stack
 * (0x80007E30 to 0x8000BE30; the game is not seen to use more than 4 KiB
 * of its 16); see build.sh. */

#include "kig_versions.h"

/* K(x): x of the cartridge this is built for */
#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define K(x)              KIG_CAT(KIG_, KV, x)

typedef unsigned int u32;
typedef int s32;
typedef unsigned char u8;

#define TICK        ((void (*)(void))K(TICK))
/* the camera's step, from what the renderer goes by of the two fighters */
#define CAMERA      ((void (*)(s32 *, s32 *))K(CAMERA))
/* where the camera is and where it is going: ten floats */
#define VIEW        ((float *)K(VIEW))
#define CAMERA_WORDS 10
/* A camera that moved further than this in a tick was put there */
#define VIEW_MAX    32.0f
/* what the renderer goes by, worked out again from where a fighter is */
#define SHOWN_DERIVE ((void (*)(s32 *))K(DERIVE))

#define PAUSE       (*(volatile u8 *)K(PAUSE))
/* The fight's things, the two fighters first: 0x100 bytes each, in use
 * while the first word is not 0, with where each is at 4, 8 and 0xC and
 * where on the screen the last picture had it at 0x68, 0x6C and 0x70 */
#define FIGHTERS    ((s32 *)K(FIGHTERS))
#define FIGHTER_WORDS 0x40
#define THINGS      41
/* What flies off a hit and the like: 200 of 0x1C bytes, in use while the
 * first byte is not 0, with where each is at 4, 8 and 0xC */
#define SPARKS      ((s32 *)K(SPARKS))
#define SPARK_WORDS 7
#define SPARKS_N    200
/* (no place before the tick) */
#define SPARK_NEW   ((s32)0x80000000)
/* The weather, snow and the like: 200 of 12 bytes after the things, the
 * first word where a flake is - down the screen in its upper half, across
 * in its lower - and the second what the tick adds to that. One that
 * comes to the bottom is put back at the top. */
#define WEATHER     ((u32 *)FIGHTERS + 0x4060 / 4)
#define WEATHER_WORDS 3
#define WEATHER_N   200
/* A flake that moved further than this in a tick was put there */
#define FLAKE_MAX   0x2000
/* what the renderer goes by of each fighter: the tick's last work is to
 * copy it there */
#define SHOWN       ((s32 *)K(SHOWN))
#define SHOWN_WORDS 0x0C
/* The fight's tick as it is while the fight's code is the code in memory */
#define FIGHT_TICK0 (*(u32 *)K(FIGHT0))
#define FIGHT_TICK1 (*(u32 *)K(FIGHT1))

/* A fighter that moved further than this in a tick was put there */
#define MOVE_MAX    0x4000

struct kig_fps
{
   u32 rate;      /* the core's: vertical blanks a second, 0 for off */
   u32 idle;      /* off, and nothing is as it is not the game's: for the core */
   u32 acc;       /* sixtieths owed, in parts of the rate */
   u32 between;   /* this vertical blank is between two ticks of a fight */
   u32 placed;    /* the fighters are where the picture wants them */
   u32 forced;    /* the pause flag stands for more than a pause */
   u32 pause;     /* the game's own pause flag meanwhile */
   u32 part;      /* the tick's picture is this far along, of the rate */
   u32 twice;     /* the loop goes through twice for this tick */
   /* each thing before the tick: its first word and where it stood */
   s32 prev[THINGS][4];
   /* and what the tick left of the things after the fighters: where each
    * is and where on the screen */
   s32 things[THINGS - 2][6];
   /* where each spark was before the tick, then how far back from where
    * the tick left it the picture has it */
   s32 sparks[SPARKS_N][3];
   /* where each flake was before the tick, then where the tick left it */
   u32 weather[WEATHER_N];
   float view_prev[CAMERA_WORDS]; /* and the camera before its step */
   float view[CAMERA_WORDS];      /* what its step left */
   u32 fighters[2][FIGHTER_WORDS]; /* what the tick left */
   u32 shown[2][SHOWN_WORDS];
};

extern struct kig_fps kig;

static int kig_in_fight(void)
{
   return FIGHT_TICK0 == 0x40086000u && FIGHT_TICK1 == 0x11000007u;
}

/* What the last vertical blank changed for its picture, back */
static void kig_restore(void)
{
   unsigned i, j;

   if (kig.placed)
   {
      for (i = 0; i < 2; i++)
      {
         u32 *o = (u32 *)FIGHTERS + i * 0x40;
         u32 *s = (u32 *)SHOWN + i * SHOWN_WORDS;
         for (j = 0; j < FIGHTER_WORDS; j++)
            o[j] = kig.fighters[i][j];
         for (j = 0; j < SHOWN_WORDS; j++)
            s[j] = kig.shown[i][j];
      }
      for (i = 2; i < THINGS; i++)
      {
         s32 *o = FIGHTERS + i * 0x40;
         for (j = 0; j < 3; j++)
         {
            o[1 + j]    = kig.things[i - 2][j];
            o[0x1A + j] = kig.things[i - 2][3 + j];
         }
      }
      for (i = 0; i < SPARKS_N; i++)
      {
         s32 *p = SPARKS + i * SPARK_WORDS;
         for (j = 0; j < 3; j++)
            p[1 + j] += kig.sparks[i][j];
      }
      for (i = 0; i < WEATHER_N; i++)
         WEATHER[i * WEATHER_WORDS] = kig.weather[i];
      for (j = 0; j < CAMERA_WORDS; j++)
         VIEW[j] = kig.view[j];
      kig.placed = 0;
   }
   if (kig.forced)
   {
      PAUSE      = (u8)kig.pause;
      kig.forced = 0;
   }
}

/* Nonzero where the loop is to go through for this vertical blank */
int kig_vblank_c(void)
{
   u32 rate = kig.rate;
   u32 acc  = kig.acc;

   kig_restore();
   kig.between = 0;
   kig.part    = 0;
   kig.twice   = 0;
   /* off: the core takes the ways in here back when it reads this. Until
    * then the game's own loop */
   kig.idle    = !rate;
   if (!rate)
      return 1;
   if (acc >= rate)
      acc = 0;
   acc += 60;
   if (acc >= rate)
   {
      kig.acc = acc - rate;
      return 1;
   }
   kig.acc = acc;
   if (!kig_in_fight() || PAUSE)
      return 0;
   /* as paused, for all that goes by the flag but the pause's box */
   kig.pause   = PAUSE;
   kig.forced  = 1;
   kig.between = 1;
   PAUSE       = 2;
   return 1;
}

/* The pause flag as the game left it */
int kig_paused(void)
{
   return kig.forced ? (int)kig.pause : PAUSE;
}

/* In place of the calls of the tick */
void kig_tick_c(void)
{
   unsigned i, j;
   u32 rate = kig.rate;
   /* how far along this vertical blank's picture is from the tick before
    * to this one, in parts of the rate */
   u32 part = kig.acc + rate - 60;

   if (kig.between)
      return;
   kig.part  = 0;
   kig.twice = 0;
   if (rate && part && part < rate && kig_in_fight())
   {
      kig.part = part;
      /* a tick is due at the next vertical blank too: see kig_send_c */
      kig.twice = kig.acc + 60 >= rate;
      for (i = 0; i < THINGS; i++)
         for (j = 0; j < 4; j++)
            kig.prev[i][j] = FIGHTERS[i * 0x40 + j];
      for (i = 0; i < SPARKS_N; i++)
      {
         const s32 *p = SPARKS + i * SPARK_WORDS;
         for (j = 0; j < 3; j++)
            kig.sparks[i][j] = p[1 + j];
         if (!*(const u8 *)p)
            kig.sparks[i][0] = SPARK_NEW;
      }
      for (i = 0; i < WEATHER_N; i++)
         kig.weather[i] = WEATHER[i * WEATHER_WORDS];
   }
   TICK();
}

/* Fighters, things and camera in between where the tick found them and
 * where it left them, what it left kept for kig_restore */
static void kig_place(void)
{
   unsigned i, j;
   s32 rate = (s32)kig.rate;
   s32 part = (s32)kig.part;
   float t  = (float)part / (float)rate;

   for (j = 0; j < CAMERA_WORDS; j++)
   {
      float to    = VIEW[j];
      float d     = to - kig.view_prev[j];
      kig.view[j] = to;
      if (d > -VIEW_MAX && d < VIEW_MAX)
         VIEW[j] = kig.view_prev[j] + d * t;
   }
   for (i = 0; i < 2; i++)
   {
      s32 *o = FIGHTERS + i * 0x40;
      s32 *s = SHOWN + i * SHOWN_WORDS;
      for (j = 0; j < FIGHTER_WORDS; j++)
         kig.fighters[i][j] = (u32)o[j];
      for (j = 0; j < SHOWN_WORDS; j++)
         kig.shown[i][j] = (u32)s[j];
      for (j = 0; j < 3; j++)
      {
         s32 from = kig.prev[i][1 + j];
         s32 d    = o[1 + j] - from;
         if (d > -MOVE_MAX && d < MOVE_MAX)
         {
            s32 at   = from + d * part / rate;
            o[1 + j] = at;
            s[j]     = at;
         }
      }
   }
   /* the other things: one that was there before the tick, and the same */
   for (i = 2; i < THINGS; i++)
   {
      s32 *o = FIGHTERS + i * 0x40;
      for (j = 0; j < 3; j++)
      {
         kig.things[i - 2][j]     = o[1 + j];
         kig.things[i - 2][3 + j] = o[0x1A + j];
      }
      if (!o[0] || o[0] != kig.prev[i][0])
         continue;
      for (j = 0; j < 3; j++)
      {
         s32 from = kig.prev[i][1 + j];
         s32 d    = o[1 + j] - from;
         if (d > -MOVE_MAX && d < MOVE_MAX)
            o[1 + j] = from + d * part / rate;
      }
   }
   for (i = 0; i < SPARKS_N; i++)
   {
      s32 *p   = SPARKS + i * SPARK_WORDS;
      int here = *(const u8 *)p && kig.sparks[i][0] != SPARK_NEW;
      for (j = 0; j < 3; j++)
      {
         s32 d    = p[1 + j] - kig.sparks[i][j];
         s32 back = 0;
         if (here && d > -MOVE_MAX && d < MOVE_MAX)
            back = d * (rate - part) / rate;
         kig.sparks[i][j] = back;
         p[1 + j]        -= back;
      }
   }
   for (i = 0; i < WEATHER_N; i++)
   {
      u32 *p    = WEATHER + i * WEATHER_WORDS;
      u32 to    = *p;
      u32 from  = kig.weather[i];
      s32 down  = (short)((to >> 16) - (from >> 16));
      s32 over  = (short)(to - from);
      kig.weather[i] = to;
      if (down > -FLAKE_MAX && down < FLAKE_MAX
            && over > -FLAKE_MAX && over < FLAKE_MAX)
         *p = (((from >> 16) + (u32)(down * part / rate)) << 16)
            | ((from + (u32)(over * part / rate)) & 0xFFFF);
   }
   kig.part   = 0;
   kig.placed = 1;
}

/* In place of the main loop's call of the camera's step (0x80010854),
 * which follows the tick where a picture is drawn: the camera's step from
 * where the tick left the fighters, and then, where this picture is the
 * only one drawn of the tick, everything put in between for it */
void kig_camera_c(s32 *first, s32 *second)
{
   unsigned j;

   if (!kig.part || !kig_in_fight())
   {
      kig.part = 0;
      CAMERA(first, second);
      return;
   }
   for (j = 0; j < CAMERA_WORDS; j++)
      kig.view_prev[j] = VIEW[j];
   CAMERA(first, second);
   if (!kig.twice)
   {
      kig_place();
      /* what the renderer goes by, from where the fighters are now */
      SHOWN_DERIVE(SHOWN);
      SHOWN_DERIVE(SHOWN + SHOWN_WORDS);
   }
}

/* In place of the main loop's handing of the picture's list to the RSP
 * (0x800115A4). The fight reads at its next tick what the last picture
 * left: where on the screen each thing came. A vertical blank between two
 * ticks draws what the tick left, and leaves what the game's own picture
 * would. Where the next vertical blank has a tick of its own (one of
 * three at 90) there is no such picture: there the loop went through once
 * as the game's own, the list it made is dropped here, everything is put
 * in between and the loop goes through again as it does paused, for the
 * list that is handed over. Nonzero for that: back into the loop. */
int kig_send_c(void)
{
   if (kig.twice != 1 || !kig.part || !kig_in_fight() || PAUSE)
   {
      kig.twice = 0;
      return 0;
   }
   kig.twice = 2;
   kig_place();
   kig.pause   = PAUSE;
   kig.forced  = 1;
   kig.between = 1;
   PAUSE       = 2;
   return 1;
}
