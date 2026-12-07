/* Killer Instinct Gold: FPS Unlock, the game's side.
 *
 * The game's main loop (0x80010298) takes a message at each vertical blank
 * and goes through once for it: a tick of the game (0x8001178C: the pads,
 * and in a fight the fight's own tick at 0x801AE454) and the picture drawn
 * from what the tick left. Paused, it goes through without the tick and
 * draws the same picture again.
 *
 * With the console's vertical blank at 90 or 120 a second a tick is due at
 * 60 of them. kig_retrace_c, in the game's scheduler, counts the vertical
 * blanks against the rate and hands the game's loops the message of those
 * a tick is due at: the main loop's and the menus' own run as they always
 * did. From a fight the main loop asks for the ones between as well. At one between two
 * ticks of a fight it goes through as it does paused, without the pause's
 * box, and draws what the last tick left; anywhere else it goes back to its
 * wait and the picture stays.
 *
 * A tick's own picture is the game's, of what the tick left, at the
 * vertical blank it always came at: nothing is shown later than the game
 * shows it. So that the pictures move at the vertical blanks between, too,
 * the picture there is drawn with everything put ahead of where the last
 * tick left it, by as much of that tick's own step as the time since: where
 * each thing stood before the tick is kept, and where the camera was before
 * its step. A tick that comes late for where the vertical blanks fall
 * (kig_send_c) has its own picture put ahead by that much too. The next
 * vertical blank puts all of it back before anything else runs. Nothing the
 * game counts or decides runs more than once a tick, and it goes on from
 * what its own tick and the camera's own step left.
 *
 * The addresses in these comments are the USA 1.0 cartridge's; the code
 * is built for each of the four with its own (kig_versions.h).
 *
 * Built for the VR4300 and kept at the foot of the main thread's stack
 * (0x80007E30 to 0x8000BE30; the game is not seen to use more than 4 KiB
 * of its 16); see build.sh. */

#include "kig_versions.h"

/* KIG_OF(x): x of the cartridge this is built for */
#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)              KIG_CAT(KIG_, KV, x)

typedef unsigned int kig_u32;
typedef int kig_s32;
typedef unsigned char kig_u8;

#define KIGF_TICK        ((void (*)(void))KIG_OF(TICK))
/* osSendMesg, and the main loop's queue */
#define KIGF_SEND        ((int (*)(void *, void *, int))0x80003910)
#define KIGF_QUEUE       ((void *)KIG_OF(QUEUE))
/* the camera's step, from what the renderer goes by of the two fighters */
#define KIGF_CAMERA      ((void (*)(kig_s32 *, kig_s32 *))KIG_OF(CAMERA))
/* where the camera is and where it is going: ten floats */
#define KIGF_VIEW        ((float *)KIG_OF(VIEW))
#define KIGF_CAMERA_WORDS 10
/* A camera that moved further than this in a tick was put there */
#define KIGF_VIEW_MAX    32.0f

/* The audio thread's work at a vertical blank: what the DAC is short of
 * made and handed over, and everything of the sound that goes by time
 * stepped once. 0 where it made nothing */
#define KIGF_AUDIO       ((int (*)(void *, void *))KIG_OF(AUDIO))
/* How much it keeps ahead of the DAC, and the least it makes at once */
#define KIGF_AUDIO_AHEAD (*(kig_s32 *)KIG_OF(AHEAD))
#define KIGF_AUDIO_LEAST (*(const kig_s32 *)KIG_OF(LEAST))
/* (less this, for what the DAC plays between being handed that and being
 * asked: the game has no room for more at once than it keeps ahead) */
#define KIGF_AUDIO_MARGIN 32
/* AI_STATUS: the DAC has something to play */
#define KIGF_AI_BUSY     (*(volatile kig_u32 *)0xA450000Cu & 0x40000000u)
/* The main loop's two calls for the sounds of the place a fight is at,
 * each stepping what it counts by one */
#define KIGF_SOUND1      ((void (*)(void))KIG_OF(SOUND1))
#define KIGF_SOUND2      ((void (*)(void))KIG_OF(SOUND2))

#define KIGF_PAUSE       (*(volatile kig_u8 *)KIG_OF(PAUSE))
/* A message a tick of the fight asks the next picture for ("READY" and
 * the like): where on the screen, nonzero. The picture's code (0x800269AC)
 * draws it and, where the game is not paused, takes the word back
 * (0x800257E4) */
#define KIGF_MESSAGE     (*(volatile kig_u32 *)KIG_OF(MESSAGE))
/* The fight's things, the two fighters first: 0x100 bytes each, in use
 * while the first word is not 0, with where each is at 4, 8 and 0xC and
 * where on the screen the last picture had it at 0x68, 0x6C and 0x70 */
#define KIGF_FIGHTERS    ((kig_s32 *)KIG_OF(FIGHTERS))
#define KIGF_FIGHTER_WORDS 0x40
#define KIGF_THINGS      41
/* What flies off a hit and the like: 200 of 0x1C bytes, in use while the
 * first byte is not 0, with where each is at 4, 8 and 0xC */
#define KIGF_SPARKS      ((kig_s32 *)KIG_OF(SPARKS))
#define KIGF_SPARK_WORDS 7
#define KIGF_SPARKS_N    200
/* (no place before the tick) */
#define KIGF_SPARK_NEW   ((kig_s32)0x80000000)
/* The weather, snow and the like: 200 of 12 bytes after the things, the
 * first word where a flake is - down the screen in its upper half, across
 * in its lower - and the second what the tick adds to that. One that
 * comes to the bottom is put back at the top. */
#define KIGF_WEATHER     ((kig_u32 *)KIGF_FIGHTERS + 0x4060 / 4)
#define KIGF_WEATHER_WORDS 3
#define KIGF_WEATHER_N   200
/* A flake that moved further than this in a tick was put there */
#define KIGF_FLAKE_MAX   0x2000
/* what the renderer goes by of each fighter: the tick's last work is to
 * copy it there */
#define KIGF_SHOWN       ((kig_s32 *)KIG_OF(SHOWN))
#define KIGF_SHOWN_WORDS 0x0C
/* The fight's tick as it is while the fight's code is the code in memory */
#define KIGF_FIGHT_TICK0 (*(kig_u32 *)KIG_OF(FIGHT0))
#define KIGF_FIGHT_TICK1 (*(kig_u32 *)KIG_OF(FIGHT1))

/* A fighter that moved further than this in a tick was put there */
#define KIGF_MOVE_MAX    0x4000

/* What the code keeps, in two places: the recompiler makes the code
 * again whenever something is written to the 4 KiB of memory it lies in,
 * so nothing kept shares those with it (kig_fps.ld). */
struct kig_fps
{
   kig_u32 kf_rate;      /* the core's: vertical blanks a second, 0 for off */
   kig_u32 kf_idle;      /* off, and nothing is as it is not the game's: for the core */
   kig_u32 kf_acc;       /* how late the last tick ran, in parts of the rate */
   kig_u32 kf_between;   /* this vertical blank is between two ticks of a fight */
   kig_u32 kf_placed;    /* the fighters are where the picture wants them */
   kig_u32 kf_forced;    /* the pause flag stands for more than a pause */
   kig_u32 kf_pause;     /* the game's own pause flag meanwhile */
   kig_u32 kf_kept;      /* where things stood before the last tick is known */
   kig_u32 kf_ticked;    /* this vertical blank had a tick */
   kig_u32 kf_audio_acc; /* the audio thread's sixtieths owed */
   float kf_view_prev[KIGF_CAMERA_WORDS]; /* the camera before its last step */
   float kf_view[KIGF_CAMERA_WORDS];      /* what its step left */
   kig_u32 kf_shown[2][KIGF_SHOWN_WORDS]; /* what the tick left the renderer */
   /* each fighter as it was put ahead: its first word and where it stands */
   kig_s32 kf_ahead[2][4];
   /* the scheduler's side (kig_retrace_c): sixtieths owed in parts of the
    * rate, the vertical blanks it handed the main loop's queue for a tick
    * and for a picture between two, how late the last tick's was and how
    * far along the last one between */
   kig_u32 kf_sched_acc;
   kig_u32 kf_tick_sent;
   kig_u32 kf_between_sent;
   kig_u32 kf_tick_late;
   kig_u32 kf_between_part;
   /* the main loop's side: those it has taken, and whether it wants the
    * next vertical blank between two ticks */
   kig_u32 kf_tick_seen;
   kig_u32 kf_between_seen;
   kig_u32 kf_want;
   /* the message the last tick asked its picture for */
   kig_u32 kf_message;
};

/* The rest, read only while kf_placed or kf_kept says it holds something */
struct kig_fps_big
{
   /* each thing before the tick: its first word and where it stood */
   kig_s32 kfb_prev[KIGF_THINGS][4];
   /* and what the tick left of the things after the fighters: where each
    * is and where on the screen */
   kig_s32 kfb_things[KIGF_THINGS - 2][6];
   /* where each spark was before the tick, then how far ahead of where
    * the tick left it the picture has it */
   kig_s32 kfb_sparks[KIGF_SPARKS_N][3];
   /* where each flake was before the tick, then where the tick left it */
   kig_u32 kfb_weather[KIGF_WEATHER_N];
   /* what the tick left of each fighter: where it is and where on the
    * screen */
   kig_s32 kfb_fighters[2][6];   /* how far the camera's second half stepped away from its first at the
    * tick before the last */
   float kfb_view_apart[KIGF_CAMERA_WORDS / 2];
};

extern struct kig_fps_big kig_big;
extern struct kig_fps kig;

static int kig_in_fight(void)
{
   return KIGF_FIGHT_TICK0 == 0x40086000u && KIGF_FIGHT_TICK1 == 0x11000007u;
}

/* What the last vertical blank changed for its picture, back: where
 * things stand, and where on the screen the picture put them, which the
 * fight reads at its next tick. Only where the fighters are still as they
 * were put: the game can begin another fight in the time between (it
 * loads the next opponent from the loop, not from the tick), and what was
 * kept is then of a fight that is over. */
static void kig_restore(void)
{
   unsigned i, j;

   if (kig.kf_placed)
   {
      int same = 1;

      for (i = 0; i < 2; i++)
      {
         const kig_s32 *o = KIGF_FIGHTERS + i * 0x40;
         for (j = 0; j < 4; j++)
            if (o[j] != kig.kf_ahead[i][j])
               same = 0;
      }
      for (i = 0; same && i < 2; i++)
      {
         kig_u32 *o = (kig_u32 *)KIGF_FIGHTERS + i * 0x40;
         kig_u32 *s = (kig_u32 *)KIGF_SHOWN + i * KIGF_SHOWN_WORDS;
         for (j = 0; j < 3; j++)
         {
            o[1 + j]    = (kig_u32)kig_big.kfb_fighters[i][j];
            o[0x1A + j] = (kig_u32)kig_big.kfb_fighters[i][3 + j];
         }
         for (j = 0; j < KIGF_SHOWN_WORDS; j++)
            s[j] = kig.kf_shown[i][j];
      }
      for (i = 2; same && i < KIGF_THINGS; i++)
      {
         kig_s32 *o = KIGF_FIGHTERS + i * 0x40;
         if (o[0] != kig_big.kfb_prev[i][0])
            continue;
         for (j = 0; j < 3; j++)
         {
            o[1 + j]    = kig_big.kfb_things[i - 2][j];
            o[0x1A + j] = kig_big.kfb_things[i - 2][3 + j];
         }
      }
      for (i = 0; same && i < KIGF_SPARKS_N; i++)
      {
         kig_s32 *p = KIGF_SPARKS + i * KIGF_SPARK_WORDS;
         for (j = 0; j < 3; j++)
            p[1 + j] -= kig_big.kfb_sparks[i][j];
      }
      for (i = 0; same && i < KIGF_WEATHER_N; i++)
         KIGF_WEATHER[i * KIGF_WEATHER_WORDS] = kig_big.kfb_weather[i];
      for (j = 0; same && j < KIGF_CAMERA_WORDS; j++)
         KIGF_VIEW[j] = kig.kf_view[j];
      kig.kf_placed = 0;
   }
   if (kig.kf_forced)
   {
      /* (the message was asked for again for that picture, and as paused
       * the picture's code left the word) */
      if (kig.kf_message && KIGF_MESSAGE == kig.kf_message)
         KIGF_MESSAGE = 0;
      KIGF_PAUSE    = (kig_u8)kig.kf_pause;
      kig.kf_forced = 0;
   }
}

/* Fighters, things, sparks, weather and camera ahead of where the last
 * tick left them, by part of rate of that tick's own step; what the tick
 * left kept for kig_restore. A fighter standing on the ground (height 0)
 * stays on it, and one that would go through it stops at it. */
static void kig_ahead(kig_s32 part, kig_s32 rate)
{
   unsigned i, j;
   float t = (float)part / (float)rate;

   for (j = 0; j < KIGF_CAMERA_WORDS; j++)
   {
      float left     = KIGF_VIEW[j];
      float d        = left - kig.kf_view_prev[j];
      kig.kf_view[j] = left;
      if (j >= KIGF_CAMERA_WORDS / 2)
      {
         /* The second half is the first with the screen's shake on it,
          * and a shake jumps: it is not on its way anywhere. This half
          * goes ahead as the first does, and by its own step away from
          * the first only as far as the tick before stepped away the
          * same way. */
         unsigned k  = j - KIGF_CAMERA_WORDS / 2;
         float first = kig.kf_view[k] - kig.kf_view_prev[k];
         float apart = d - first;
         float was   = kig_big.kfb_view_apart[k];
         if (apart > 0.0f && was > 0.0f)
            d = first + (apart < was ? apart : was);
         else if (apart < 0.0f && was < 0.0f)
            d = first + (apart > was ? apart : was);
         else
            d = first;
      }
      if (d > -KIGF_VIEW_MAX && d < KIGF_VIEW_MAX)
         KIGF_VIEW[j] = left + d * t;
   }
   for (i = 0; i < 2; i++)
   {
      kig_s32 *o = KIGF_FIGHTERS + i * 0x40;
      kig_s32 *s = KIGF_SHOWN + i * KIGF_SHOWN_WORDS;
      for (j = 0; j < 3; j++)
      {
         kig_big.kfb_fighters[i][j]     = o[1 + j];
         kig_big.kfb_fighters[i][3 + j] = o[0x1A + j];
      }
      for (j = 0; j < KIGF_SHOWN_WORDS; j++)
         kig.kf_shown[i][j] = (kig_u32)s[j];
      for (j = 0; j < 4; j++)
         kig.kf_ahead[i][j] = o[j];
      if (!o[0] || o[0] != kig_big.kfb_prev[i][0])
         continue;
      for (j = 0; j < 3; j++)
      {
         kig_s32 left = o[1 + j];
         kig_s32 d    = left - kig_big.kfb_prev[i][1 + j];
         if (d && d > -KIGF_MOVE_MAX && d < KIGF_MOVE_MAX)
         {
            kig_s32 at = left + d * part / rate;
            if (j == 2 && (!left || (left < 0) != (at < 0)))
               at = left ? 0 : left;
            o[1 + j]              = at;
            s[j]                  = at;
            kig.kf_ahead[i][1 + j] = at;
         }
      }
   }
   /* the other things: one that was there before the tick, and the same */
   for (i = 2; i < KIGF_THINGS; i++)
   {
      kig_s32 *o = KIGF_FIGHTERS + i * 0x40;
      for (j = 0; j < 3; j++)
      {
         kig_big.kfb_things[i - 2][j]     = o[1 + j];
         kig_big.kfb_things[i - 2][3 + j] = o[0x1A + j];
      }
      if (!o[0] || o[0] != kig_big.kfb_prev[i][0])
      {
         /* (as it is now, for kig_restore) */
         kig_big.kfb_prev[i][0] = o[0];
         continue;
      }
      for (j = 0; j < 3; j++)
      {
         kig_s32 d = o[1 + j] - kig_big.kfb_prev[i][1 + j];
         if (d > -KIGF_MOVE_MAX && d < KIGF_MOVE_MAX)
            o[1 + j] += d * part / rate;
      }
   }
   for (i = 0; i < KIGF_SPARKS_N; i++)
   {
      kig_s32 *p = KIGF_SPARKS + i * KIGF_SPARK_WORDS;
      int here   = *(const kig_u8 *)p && kig_big.kfb_sparks[i][0] != KIGF_SPARK_NEW;
      for (j = 0; j < 3; j++)
      {
         kig_s32 d     = p[1 + j] - kig_big.kfb_sparks[i][j];
         kig_s32 ahead = 0;
         if (here && d > -KIGF_MOVE_MAX && d < KIGF_MOVE_MAX)
            ahead = d * part / rate;
         kig_big.kfb_sparks[i][j] = ahead;
         p[1 + j]                += ahead;
      }
   }
   for (i = 0; i < KIGF_WEATHER_N; i++)
   {
      kig_u32 *p    = KIGF_WEATHER + i * KIGF_WEATHER_WORDS;
      kig_u32 left  = *p;
      kig_u32 from  = kig_big.kfb_weather[i];
      kig_s32 down  = (short)((left >> 16) - (from >> 16));
      kig_s32 over  = (short)(left - from);
      kig_big.kfb_weather[i] = left;
      if (down > -KIGF_FLAKE_MAX && down < KIGF_FLAKE_MAX
            && over > -KIGF_FLAKE_MAX && over < KIGF_FLAKE_MAX)
         *p = (((left >> 16) + (kig_u32)(down * part / rate)) << 16)
            | ((left + (kig_u32)(over * part / rate)) & 0xFFFF);
   }
   /* (where things stood before the tick is used up: once a tick) */
   kig.kf_kept   = 0;
   kig.kf_placed = 1;
}

/* In place of the scheduler's handing of the vertical blank's message to
 * a queue (0x800020D8, osSendMesg with its arguments set). Every loop of
 * the game that takes that message from the main loop's queue runs once
 * for it: the main loop, and the loops the menus have of their own. So
 * the queue is handed the message at 60 of the vertical blanks a second,
 * and at one between two of those only when the main loop has asked for
 * it, which it does from a fight, for the one picture. Everything else
 * runs as often as it ever did. */
int kig_retrace_c(void *queue, void *message, int flags)
{
   kig_u32 rate = kig.kf_rate;
   kig_u32 acc  = kig.kf_sched_acc;
   int full;

   if (queue != KIGF_QUEUE || !rate)
   {
      /* off, and a loop that is not the main loop has the queue: nothing
       * is as it is not the game's, which the core waits to hear */
      if (!rate && !kig.kf_placed && !kig.kf_forced)
         kig.kf_idle = 1;
      return KIGF_SEND(queue, message, flags);
   }
   if (acc >= rate)
      acc = 0;
   acc += 60;
   if (acc >= rate)
   {
      acc              -= rate;
      kig.kf_sched_acc  = acc;
      full              = KIGF_SEND(queue, message, flags);
      if (!full)
      {
         kig.kf_tick_late = acc;
         kig.kf_tick_sent++;
      }
      return full;
   }
   kig.kf_sched_acc = acc;
   if (!kig.kf_want)
      return 0;
   full = KIGF_SEND(queue, message, flags);
   if (!full)
   {
      kig.kf_want         = 0;
      kig.kf_between_part = acc;
      kig.kf_between_sent++;
   }
   return full;
}

/* Nonzero where the loop is to go through for this vertical blank */
int kig_vblank_c(void)
{
   kig_u32 rate = kig.kf_rate;

   kig_restore();
   kig.kf_between = 0;
   kig.kf_ticked  = 0;
   /* off: the core takes the ways in here back when it reads this. Until
    * then the game's own loop */
   kig.kf_idle    = !rate;
   if (!rate)
   {
      kig.kf_kept = 0;
      return 1;
   }
   /* (more than the queue holds were not for this loop: a menu's took
    * them) */
   if (kig.kf_tick_sent - kig.kf_tick_seen > 8)
      kig.kf_tick_seen = kig.kf_tick_sent - 1;
   if (kig.kf_tick_sent != kig.kf_tick_seen
         || kig.kf_between_sent == kig.kf_between_seen)
   {
      /* a tick's, or one handed over before the scheduler was asked */
      if (kig.kf_tick_sent != kig.kf_tick_seen)
         kig.kf_tick_seen++;
      kig.kf_acc  = kig.kf_tick_late;
      kig.kf_want = kig_in_fight();
      return 1;
   }
   kig.kf_between_seen = kig.kf_between_sent;
   if (!kig_in_fight() || KIGF_PAUSE)
      return 0;
   /* as paused, for all that goes by the flag but the pause's box, with
    * everything as far ahead as the time since the tick */
   if (kig.kf_kept)
      kig_ahead((kig_s32)kig.kf_between_part, (kig_s32)rate);
   kig.kf_pause   = KIGF_PAUSE;
   kig.kf_forced  = 1;
   kig.kf_between = 1;
   KIGF_PAUSE     = 2;
   return 1;
}

/* The pause flag as the game left it */
int kig_paused(void)
{
   return kig.kf_forced ? (int)kig.kf_pause : KIGF_PAUSE;
}

/* In place of the calls of the tick: where everything stands before it */
void kig_tick_c(void)
{
   unsigned i, j;

   if (kig.kf_between)
      return;
   kig.kf_kept = 0;
   if (kig.kf_rate > 60 && kig_in_fight())
   {
      for (i = 0; i < KIGF_THINGS; i++)
         for (j = 0; j < 4; j++)
            kig_big.kfb_prev[i][j] = KIGF_FIGHTERS[i * 0x40 + j];
      for (i = 0; i < KIGF_SPARKS_N; i++)
      {
         const kig_s32 *p = KIGF_SPARKS + i * KIGF_SPARK_WORDS;
         for (j = 0; j < 3; j++)
            kig_big.kfb_sparks[i][j] = p[1 + j];
         if (!*(const kig_u8 *)p)
            kig_big.kfb_sparks[i][0] = KIGF_SPARK_NEW;
      }
      for (i = 0; i < KIGF_WEATHER_N; i++)
         kig_big.kfb_weather[i] = KIGF_WEATHER[i * KIGF_WEATHER_WORDS];
      /* (the camera as the tick before left it, against as it was before
       * that tick) */
      for (j = 0; j < KIGF_CAMERA_WORDS / 2; j++)
         kig_big.kfb_view_apart[j] =
            (KIGF_VIEW[j + KIGF_CAMERA_WORDS / 2] - kig.kf_view_prev[j + KIGF_CAMERA_WORDS / 2])
            - (KIGF_VIEW[j] - kig.kf_view_prev[j]);
      for (j = 0; j < KIGF_CAMERA_WORDS; j++)
         kig.kf_view_prev[j] = KIGF_VIEW[j];
      kig.kf_kept   = 1;
      kig.kf_ticked = 1;
   }
   KIGF_TICK();
}

/* In place of the main loop's call of the camera's step (0x80010854),
 * which follows the tick where a picture is drawn: where the camera was
 * before it. (A tick without a picture has its step elsewhere: the camera
 * is then put ahead by what it moved since the tick before.) */
void kig_camera_c(kig_s32 *first, kig_s32 *second)
{
   unsigned j;

   if (kig.kf_kept)
      for (j = 0; j < KIGF_CAMERA_WORDS; j++)
         kig.kf_view_prev[j] = KIGF_VIEW[j];
   KIGF_CAMERA(first, second);
}

/* In place of the main loop's handing of the picture's list to the RSP
 * (0x800115A4). At a rate the ticks do not fall evenly in - one and a
 * half times the console's - every other tick comes a third of its time
 * late, the vertical blank it was due before having gone by. Its picture
 * is then drawn that much ahead as well, so that things move as far from
 * each picture to the next. The fight reads at its next tick what the
 * tick's own picture left (where on the screen each thing came), so the
 * loop has gone through once as the game's own: the list it made is
 * dropped here, everything is put ahead and the loop goes through again
 * as it does paused, for the list that is handed over. Nonzero for that:
 * back into the loop. */
int kig_send_c(void)
{
   kig_u32 rate = kig.kf_rate;
   kig_u32 late = kig.kf_acc;

   if (!kig.kf_ticked || !kig.kf_kept || !late || late >= rate
         || kig.kf_forced || !kig_in_fight() || KIGF_PAUSE)
      return 0;
   kig.kf_ticked = 0;
   kig_ahead((kig_s32)late, (kig_s32)rate);
   kig.kf_pause   = KIGF_PAUSE;
   kig.kf_forced  = 1;
   kig.kf_between = 1;
   KIGF_PAUSE     = 2;
   return 1;
}

/* In place of the audio thread's call of its work at a vertical blank
 * (0x8002AFA8): that at 60 of them a second and no more, counted apart
 * from the main loop's as the thread runs apart from it. The game steps
 * its music and the rest of its sound once for each call, however little
 * the DAC was short of.
 *
 * The work hands the DAC what the call before made, asks how much the DAC
 * has left and makes what brings that to what it keeps ahead. With the DAC
 * run dry it is asked just after it took a whole call's worth, the game
 * makes its least, which is less than a call's time, and the DAC runs dry
 * again before the next call, for good. The pace changing under it, or a
 * savestate, is enough to start that, so a call that finds the DAC dry
 * and has something to hand it keeps that much more ahead. */
int kig_audio_c(void *first, void *second)
{
   kig_u32 rate  = kig.kf_rate;
   kig_u32 acc   = kig.kf_audio_acc;
   kig_s32 ahead = KIGF_AUDIO_AHEAD;
   kig_s32 more  = 0;
   int made;

   if (rate)
   {
      if (acc >= rate)
         acc = 0;
      acc += 60;
      if (acc < rate)
      {
         kig.kf_audio_acc = acc;
         return 0;
      }
      kig.kf_audio_acc = acc - rate;
      if (second && !KIGF_AI_BUSY)
         more = KIGF_AUDIO_LEAST - KIGF_AUDIO_MARGIN;
   }
   KIGF_AUDIO_AHEAD = ahead + more;
   made             = KIGF_AUDIO(first, second);
   KIGF_AUDIO_AHEAD = ahead;
   return made;
}

/* In place of the main loop's two calls for the sounds of the place
 * (0x80010810 and 0x80010BF8): not where the loop goes through again for
 * a picture between two ticks, as they count the times through */
void kig_sound1_c(void)
{
   if (!kig.kf_forced)
      KIGF_SOUND1();
}

/* The second comes after the fight's tick and before the picture is
 * made: the message that tick asked the picture for is known here, and a
 * picture between two ticks asks for the same again, as the tick's own
 * picture took the word back */
void kig_sound2_c(void)
{
   if (!kig.kf_forced)
   {
      kig.kf_message = KIGF_MESSAGE;
      KIGF_SOUND2();
   }
   else if (kig.kf_message && !KIGF_MESSAGE)
      KIGF_MESSAGE = kig.kf_message;
}
