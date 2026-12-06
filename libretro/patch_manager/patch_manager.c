#include <string.h>

#include "patch_manager.h"

#define COUNT(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))

/* jal to an address in the game's segment */
#define JAL(a) (0x0C000000u | (((a) & 0x0FFFFFFFu) >> 2))
#define J(a)   (0x08000000u | (((a) & 0x0FFFFFFFu) >> 2))

/* ---- Killer Instinct Gold: USA 1.0, 1.1 and 1.2, Europe -----------------
 *
 * FPS Unlock. The game runs a tick at every vertical blank and draws a
 * picture with it: 60 a second, 50 on the European cartridge. Its main
 * loop (0x80010298 of the USA 1.0 cartridge, in the code it inflates to
 * 0x8000F960 as it starts) takes a message at each vertical blank, counts
 * the pictures the RDP has not finished, and at a vertical blank that
 * finds two of them still out runs the tick without drawing one: the CPU
 * had no time left for it.
 *
 * Every setting gives the CPU twice the time or more between two vertical
 * blanks, so the tick and its picture fit and every tick is drawn. The
 * other two run the console's vertical blank at one and a half times and
 * twice its own rate, and the loop is pointed at kigold/kig_fps.c, which
 * has it run a tick at the console's own rate, go through as it does
 * paused at the other vertical blanks, and draw a fight's fighters,
 * things, sparks, weather and camera in between where a tick found them
 * and where it left them. The game's ticks, the pad they read and all they count
 * are the game's own, as often as they ever were.
 * docs/kigold-fps-unlock.md has the game's side of it and what was
 * measured.
 *
 * The four cartridges have the same code at other addresses
 * (kigold/kig_versions.h), and the patch's code is built for each. The
 * checks are the loop's count, its branch to the tick without a picture
 * and the tick's first word. */
#include "kigold/kig_versions.h"
#include "kigold/kig_fps_code.h"

/* The code's setting is vertical blanks for each 60 of the console's own.
 * At one and a half times the rate every other tick has the loop go
 * through twice in a vertical blank: three times the CPU's time there */
static const patch_manager_value_t kigold_fps_values[] = {
   {"60",  "60fps",  60,  60,  200},
   {"90",  "90fps",  90,  90,  300},
   {"120", "120fps", 120, 120, 200}
};

/* The European cartridge's, of a console at 50 */
static const patch_manager_value_t kigold_fps_values_pal[] = {
   {"60",  "50fps",  60,  60,  200},
   {"90",  "75fps",  90,  90,  300},
   {"120", "100fps", 120, 120, 200}
};

#define KIGOLD_FPS_INFO \
   "The game leaves a step's picture out when the console's CPU has no " \
   "time left for it. Every setting gives the CPU at least twice the " \
   "time, so every step is drawn. The two higher settings run the " \
   "console's vertical blank at one and a half times and twice its own " \
   "rate and draw fights at each one: fighters, thrown things, sparks, " \
   "weather and the camera move every frame between the game's steps, " \
   "which run, and read the controls, as often as before."

#define KIGOLD(v, V, values) \
static const patch_manager_write_t kigold_##v##_checks[] = { \
   {KIG_##V##_CHECK1_AT, 0, 0x28410002u},            /* slti $at, $v0, 2 */ \
   {KIG_##V##_CHECK2_AT, 0, KIG_##V##_CHECK2_WORD},  /* beqz $at, ...    */ \
   {KIG_##V##_TICK,      0, 0x27BDFF90u}             /* addiu $sp, -0x70 */ \
}; \
static const patch_manager_write_t kigold_##v##_writes[] = { \
   /* lw $v0, ...($v0): the pictures still with the RDP */ \
   {KIG_##V##_VBLANK_AT, JAL(KIG_VBLANK), KIG_##V##_VBLANK_WORD}, \
   /* the calls of the tick, with a picture and without */ \
   {KIG_##V##_TICK1_AT, JAL(KIG_TICK), JAL(KIG_##V##_TICK)}, \
   {KIG_##V##_TICK2_AT, JAL(KIG_TICK), JAL(KIG_##V##_TICK)}, \
   /* the call of the camera's step, where a picture is drawn */ \
   {KIG_##V##_CAMERA_AT, JAL(KIG_CAMERA), JAL(KIG_##V##_CAMERA)}, \
   /* jal 0x80003910: the picture's list handed to the RSP */ \
   {KIG_##V##_SEND_AT, JAL(KIG_SEND), 0x0C000E44u}, \
   /* the branch past the pause's box when not paused */ \
   {KIG_##V##_BOX_AT, J(KIG_PAUSE_BOX), KIG_##V##_BOX_WORD}, \
   /* the audio thread's call of its work at a vertical blank */ \
   {KIG_##V##_AUDIO_AT, JAL(KIG_AUDIO), JAL(KIG_##V##_AUDIO)}, \
   /* the main loop's two calls for the sounds of the place */ \
   {KIG_##V##_SOUND1_AT, JAL(KIG_SOUND1), JAL(KIG_##V##_SOUND1)}, \
   {KIG_##V##_SOUND2_AT, JAL(KIG_SOUND2), JAL(KIG_##V##_SOUND2)} \
}; \
static const patch_manager_patch_t kigold_##v##_patches[] = { \
   { \
      "parallel-n64-patch-kigold-fps", \
      "FPS Unlock", \
      KIGOLD_FPS_INFO, \
      values, \
      kigold_##v##_checks, \
      kigold_##v##_writes, \
      kig_fps_code_##v, \
      KIG_FPS_CODE, \
      KIG_FPS_STATE, \
      KIG_FPS_RATE, \
      KIG_FPS_IDLE, \
      COUNT(kig_fps_code_##v), \
      KIG_FPS_STATE_WORDS, \
      3, \
      COUNT(kigold_##v##_checks), \
      COUNT(kigold_##v##_writes) \
   } \
}

KIGOLD(r0, R0, kigold_fps_values);
KIGOLD(r1, R1, kigold_fps_values);
KIGOLD(r2, R2, kigold_fps_values);
KIGOLD(eu, EU, kigold_fps_values_pal);

/* ---------------------------------------------------------------------- */

static const patch_manager_game_t patch_manager_games[] = {
   {KIG_R0_CRC1, KIG_R0_CRC2, "Killer Instinct Gold (USA) (v1.0)",
      kigold_r0_patches, COUNT(kigold_r0_patches)},
   {KIG_R1_CRC1, KIG_R1_CRC2, "Killer Instinct Gold (USA) (v1.1)",
      kigold_r1_patches, COUNT(kigold_r1_patches)},
   {KIG_R2_CRC1, KIG_R2_CRC2, "Killer Instinct Gold (USA) (v1.2)",
      kigold_r2_patches, COUNT(kigold_r2_patches)},
   {KIG_EU_CRC1, KIG_EU_CRC2, "Killer Instinct Gold (Europe)",
      kigold_eu_patches, COUNT(kigold_eu_patches)}
};

#define PATCH_MANAGER_MAX_PATCHES 8

static const patch_manager_game_t *pm_game;
/* For each patch of the game 1 + the value it is set to, 0 for off */
static unsigned pm_selected[PATCH_MANAGER_MAX_PATCHES];
/* Whether the patch is in the game's memory, as the last frame found it:
 * what it asks of the console counts only then */
static unsigned char pm_in[PATCH_MANAGER_MAX_PATCHES];

const patch_manager_game_t *patch_manager_find(uint32_t crc1, uint32_t crc2)
{
   unsigned i;

   for (i = 0; i < COUNT(patch_manager_games); i++)
      if (patch_manager_games[i].pmg_crc1 == crc1
            && patch_manager_games[i].pmg_crc2 == crc2)
         return &patch_manager_games[i];
   return NULL;
}

void patch_manager_set_game(const patch_manager_game_t *game)
{
   pm_game = game;
   memset(pm_selected, 0, sizeof(pm_selected));
   memset(pm_in, 0, sizeof(pm_in));
}

const patch_manager_game_t *patch_manager_game(void)
{
   return pm_game;
}

void patch_manager_select(unsigned patch, const char *value)
{
   const patch_manager_patch_t *p;
   unsigned i;

   if (!pm_game || patch >= pm_game->pmg_num_patches
         || patch >= PATCH_MANAGER_MAX_PATCHES)
      return;
   p                  = &pm_game->pmg_patches[patch];
   pm_selected[patch] = 0;
   if (!value)
      return;
   for (i = 0; i < p->pmp_num_values; i++)
      if (!strcmp(p->pmp_values[i].pmv_value, value))
         pm_selected[patch] = i + 1;
}

static const patch_manager_value_t *pm_value(unsigned patch)
{
   if (!pm_selected[patch])
      return NULL;
   return &pm_game->pmg_patches[patch].pmp_values[pm_selected[patch] - 1];
}

/* The setting of a patch that is in */
static const patch_manager_value_t *pm_value_in(unsigned patch)
{
   return pm_in[patch] ? pm_value(patch) : NULL;
}

unsigned patch_manager_rate(void)
{
   unsigned i;
   unsigned rate = 60;

   if (!pm_game)
      return rate;
   for (i = 0; i < pm_game->pmg_num_patches && i < PATCH_MANAGER_MAX_PATCHES; i++)
   {
      const patch_manager_value_t *v = pm_value_in(i);
      if (v && v->pmv_rate > rate)
         rate = v->pmv_rate;
   }
   return rate;
}

unsigned patch_manager_cpu_percent(void)
{
   unsigned i;
   unsigned percent = 100;

   if (!pm_game)
      return percent;
   for (i = 0; i < pm_game->pmg_num_patches && i < PATCH_MANAGER_MAX_PATCHES; i++)
   {
      const patch_manager_value_t *v = pm_value_in(i);
      if (v && v->pmv_cpu_percent > percent)
         percent = v->pmv_cpu_percent;
   }
   return percent;
}

/* The word at a KSEG0 address; 0 outside the memory there is */
static uint32_t pm_read(const uint32_t *ram, size_t words, uint32_t address)
{
   size_t i = (address & 0x1FFFFFFFu) >> 2;
   return i < words ? ram[i] : 0;
}

static void pm_write(uint32_t *ram, size_t words, uint32_t address,
      uint32_t value)
{
   size_t i = (address & 0x1FFFFFFFu) >> 2;
   if (i < words)
      ram[i] = value;
}

/* Is the code the patch is for the one in memory */
static int pm_checks_hold(const uint32_t *ram, size_t words,
      const patch_manager_patch_t *p)
{
   unsigned i;

   for (i = 0; i < p->pmp_num_checks; i++)
      if (pm_read(ram, words, p->pmp_checks[i].pmw_address) != p->pmp_checks[i].pmw_original)
         return 0;
   return 1;
}

/* Does every write of the patch find the word it replaces (on 0) or the
 * word it puts there (on 1)? */
static int pm_writes_are(const uint32_t *ram, size_t words,
      const patch_manager_patch_t *p, int on)
{
   unsigned i;

   for (i = 0; i < p->pmp_num_writes; i++)
      if (pm_read(ram, words, p->pmp_writes[i].pmw_address)
            != (on ? p->pmp_writes[i].pmw_value : p->pmp_writes[i].pmw_original))
         return 0;
   return 1;
}

static void pm_write_all(uint32_t *ram, size_t words,
      const patch_manager_patch_t *p, int on,
      void (*code_written)(uint32_t address, uint32_t words))
{
   unsigned i;

   for (i = 0; i < p->pmp_num_writes; i++)
   {
      pm_write(ram, words, p->pmp_writes[i].pmw_address,
            on ? p->pmp_writes[i].pmw_value : p->pmp_writes[i].pmw_original);
      code_written(p->pmp_writes[i].pmw_address, 1);
   }
}

/* The patch's code where it is not there yet, and its setting. Nonzero
 * where code was written */
static int pm_code(uint32_t *ram, size_t words, const patch_manager_patch_t *p,
      const patch_manager_value_t *v)
{
   unsigned j;
   int written = 0;

   for (j = 0; j < p->pmp_code_words; j++)
      if (pm_read(ram, words, p->pmp_code_address + 4 * j) != p->pmp_code[j])
      {
         pm_write(ram, words, p->pmp_code_address + 4 * j, p->pmp_code[j]);
         written = 1;
      }
   if (p->pmp_code_words && pm_read(ram, words, p->pmp_param_address) != v->pmv_param)
      pm_write(ram, words, p->pmp_param_address, v->pmv_param);
   return written;
}

int patch_manager_frame(uint32_t *ram, size_t words,
      void (*code_written)(uint32_t address, uint32_t words))
{
   unsigned i;
   int changed = 0;

   if (!pm_game || !ram)
      return 0;
   for (i = 0; i < pm_game->pmg_num_patches && i < PATCH_MANAGER_MAX_PATCHES; i++)
   {
      const patch_manager_patch_t *p = &pm_game->pmg_patches[i];
      const patch_manager_value_t *v = pm_value(i);
      unsigned char in               = 0;

      if (pm_checks_hold(ram, words, p))
      {
         if (!v)
         {
            /* Off: the game's own words back, once the code has undone
             * what it does between two frames. The patch's code stays,
             * for the processor may be in it; nothing calls it again */
            if (p->pmp_num_writes && pm_writes_are(ram, words, p, 1))
            {
               if (!p->pmp_idle_address)
                  pm_write_all(ram, words, p, 0, code_written);
               else if (pm_read(ram, words, p->pmp_param_address) != 0)
               {
                  pm_write(ram, words, p->pmp_idle_address, 0);
                  pm_write(ram, words, p->pmp_param_address, 0);
               }
               else if (pm_read(ram, words, p->pmp_idle_address) == 1)
                  pm_write_all(ram, words, p, 0, code_written);
            }
         }
         else if (pm_writes_are(ram, words, p, 0))
         {
            /* The game as it loads: what the code keeps cleared, the code,
             * then the way into it */
            unsigned j;
            for (j = 0; j < p->pmp_state_words; j++)
               pm_write(ram, words, p->pmp_state_address + 4 * j, 0);
            if (pm_code(ram, words, p, v))
               code_written(p->pmp_code_address, p->pmp_code_words);
            pm_write_all(ram, words, p, 1, code_written);
            in = 1;
         }
         else if (pm_writes_are(ram, words, p, 1))
         {
            /* On already, as in a savestate: this setting, and the code
             * again where the game wrote over it */
            if (pm_code(ram, words, p, v))
               code_written(p->pmp_code_address, p->pmp_code_words);
            in = 1;
         }
      }
      if (in != pm_in[i])
      {
         pm_in[i] = in;
         changed  = 1;
      }
   }
   return changed;
}
