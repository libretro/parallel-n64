/* The Patch Manager (libretro/patch_manager) and the pace it runs the
 * console at (device/rcp/vi/vi_pace.h).
 *
 *   make platform=unix test_patch_manager && ./test_patch_manager
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "patch_manager/patch_manager.h"
#include "device/rcp/vi/vi_pace.h"
#include "patch_manager/kigold/kig_fps_code.h"
#include "patch_manager/sm64/sm64_xpak_code.h"

static int failures;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL (line %d): %s\n", __LINE__, what); failures++; } } while (0)

#define RAM_WORDS 0x100000u   /* 4 MiB */
#define RAM_WORDS_XPAK 0x200000u   /* with the Expansion Pak */
static uint32_t ram[RAM_WORDS_XPAK];
#define W(address) ram[((address) & 0x1FFFFFFFu) >> 2]

static unsigned written_runs, written_words;
static uint32_t written_last;
static void code_written(uint32_t address, uint32_t words)
{
   written_runs++;
   written_words += words;
   written_last   = address;
}

/* A patch with words of its own, as a later setting will have */
static const patch_manager_write_t t_checks[] = { {0x80010000u, 0, 0x11111111u} };
static const patch_manager_write_t t_writes[] = {
   {0x80010010u, 0x0C002000u, 0x0C001000u},
   {0x80010020u, 0x00000000u, 0x0C001234u}
};
static const uint32_t t_code[] = { 0x03E00008u, 0x00000000u, 0x24020001u };
static const patch_manager_value_t t_values[] = {
   {"90", "90fps", 3, 90, 150}, {"120", "120fps", 4, 120, 200}
};
static const patch_manager_part_t t_part = {
   t_checks, t_writes, t_code, 0x80008000u, 0x80008100u, 0x80008100u, 0, 3, 2, 1, 2
};
/* and a part of two patches: a word of the game, nothing else */
static const patch_manager_write_t t_shared_writes[] = { {0x80010030u, 0x0C002222u, 0x0C001111u} };
static const patch_manager_part_t t_shared = {
   NULL, t_shared_writes, NULL, 0, 0, 0, 0, 0, 0, 0, 1
};
static const patch_manager_part_t *const t_parts[]       = { &t_part, &t_shared };
static const patch_manager_part_t *const t_other_parts[] = { &t_shared };
static const patch_manager_value_t t_other_values[] = { {"enabled", "ON", 0, 0, 0} };
static const patch_manager_patch_t t_patches[] = {
   {"t-key", "T", "t", t_values, NULL, t_parts, 2, 2},
   {"t-other", "O", "o", t_other_values, "enabled", t_other_parts, 1, 1}
};
static const patch_manager_game_t t_game = {1, 2, "test", t_patches, 2, 0x80008000u, 0x80009000u};

/* Killer Instinct Gold's main loop as the game inflates it, or not */
static void kigold_code(int there)
{
   W(0x800020D8u) = there ? 0x0C000E44u : 0;
   W(0x80010310u) = there ? 0x28410002u : 0;
   W(0x80010314u) = there ? 0x102004C2u : 0;
   W(0x8001178Cu) = there ? 0x27BDFF90u : 0;
   W(0x80010308u) = there ? 0x8C42A414u : 0;
   W(0x800105C0u) = there ? 0x0C0045E3u : 0;
   W(0x80011630u) = there ? 0x0C0045E3u : 0;
   W(0x80010854u) = there ? 0x0C00AEF4u : 0;
   W(0x800115A4u) = there ? 0x0C000E44u : 0;
   W(0x80010E9Cu) = there ? 0x530000F0u : 0;
   /* the audio thread's call of its work, the loop's two for the sounds of the place */
   W(0x8002AFA8u) = there ? 0x0C00AC0Du : 0;
   W(0x80010810u) = there ? 0x0C00A1C2u : 0;
   W(0x80010BF8u) = there ? 0x0C00A1F5u : 0;
   /* the sprite decoder and the buffers' turn, and their calls */
   W(0x800310C0u) = there ? 0x27BDFFD0u : 0;
   W(0x800310C4u) = there ? 0xAFB00028u : 0;
   W(0x800310C8u) = there ? 0x00808025u : 0;
   W(0x800310CCu) = there ? 0x3C048005u : 0;
   W(0x8001D080u) = there ? 0x3C0E8005u : 0;
   W(0x80010A34u) = there ? 0x0C007420u : 0;
   W(0x8001DE34u) = there ? 0x0C00C430u : 0;
   W(0x8001CF5Cu) = there ? 0x3C07003Au : 0;
   W(0x8001CF70u) = there ? 0x34E74000u : 0;
   /* the inflater's way in and its codes */
   W(0x80000900u) = there ? 0x3C028001u : 0;
   W(0x80000904u) = there ? 0x2442BF80u : 0;
   W(0x80000908u) = there ? 0xAC440000u : 0;
   W(0x8000093Cu) = there ? 0x0C000744u : 0;
   W(0x80000FA0u) = there ? 0x27BDFFA0u : 0;
   W(0x80000FA4u) = there ? 0xAFBE0038u : 0;
   W(0x80000FA8u) = there ? 0x3C1E8000u : 0;
   W(0x80000FACu) = there ? 0x27DE6630u : 0;
   W(0x800012E8u) = there ? 0x0C000C54u : 0;
   /* the read of a long run of the cartridge, a vertical blank a part */
   W(0x800007B4u) = there ? 0x27BDFF88u : 0;
   W(0x80000800u) = there ? 0x3C178001u : 0;
   W(0x80000840u) = there ? 0x3C140001u : 0;
   W(0x80000854u) = there ? 0x0C000C04u : 0;
   W(0x80000868u) = there ? 0x85CF0000u : 0;
   W(0x80000874u) = there ? 0x15E10012u : 0;
   W(0x8000089Cu) = there ? 0x0C000BC0u : 0;
}

#define T_JAL(a) (0x0C000000u | (((a) & 0x0FFFFFFFu) >> 2))
#define T_J(a)   (0x08000000u | (((a) & 0x0FFFFFFFu) >> 2))

int main(void)
{
   const patch_manager_game_t *kig = patch_manager_find(0x9E8FE2BAu, 0x8B270770u);

   /* ---- which cartridge ---- */
   CHECK(kig && kig->pmg_num_patches == 4, "Killer Instinct Gold 1.0 is known");
   CHECK(kig && kig->pmg_patches[3].pmp_default && !strcmp(kig->pmg_patches[3].pmp_default, "auto")
         && !strcmp(kig->pmg_patches[3].pmp_label, "Expansion Pak Enhancements")
         && kig->pmg_patches[3].pmp_parts[0]->pmt_min_words == 0x200000u,
         "Expansion Pak Enhancements starts at Auto, and needs the Expansion Pak's memory");
   CHECK(kig && !kig->pmg_patches[2].pmp_default && !strcmp(kig->pmg_patches[2].pmp_label, "Reduce Audio Latency"),
         "Reduce Audio Latency starts off");
   CHECK(kig && !kig->pmg_patches[0].pmp_default && kig->pmg_patches[1].pmp_default
         && !strcmp(kig->pmg_patches[1].pmp_default, "enabled")
         && !strcmp(kig->pmg_patches[1].pmp_label, "Code Optimizations"),
         "FPS Unlock starts off, Code Optimizations on");
   CHECK(kig && kig->pmg_patches[0].pmp_num_parts == 5 && kig->pmg_patches[1].pmp_num_parts == 4
         && kig->pmg_patches[0].pmp_parts[1] == kig->pmg_patches[1].pmp_parts[0]
         && kig->pmg_patches[0].pmp_parts[2] == kig->pmg_patches[1].pmp_parts[1]
         && kig->pmg_patches[0].pmp_parts[3] == kig->pmg_patches[1].pmp_parts[2]
         && kig->pmg_patches[0].pmp_parts[4] == kig->pmg_patches[1].pmp_parts[3],
         "and the sprites decompressed once, the cache left alone, the faster inflater and the read "
         "without waits are parts of both");
   CHECK(kig && kig->pmg_patches[3].pmp_num_parts == 2
         && kig->pmg_patches[3].pmp_parts[1] == kig->pmg_patches[1].pmp_parts[2]
         && kig->pmg_patches[3].pmp_parts[1]->pmt_min_words == 0,
         "and the faster inflater of Expansion Pak Enhancements too");
   {
      /* the other three cartridges: each its own places, its own code */
      const patch_manager_game_t *r1 = patch_manager_find(0x9E8FCDFAu, 0x49F5652Bu);
      const patch_manager_game_t *r2 = patch_manager_find(0xF908CA4Cu, 0x36464327u);
      const patch_manager_game_t *eu = patch_manager_find(0x979B263Eu, 0xF8470004u);
      CHECK(r1 && r2 && eu && r1 != kig && r2 != r1 && eu != r2, "and 1.1, 1.2 and the European one");
      CHECK(r1 && r1->pmg_patches[0].pmp_parts[0]->pmt_writes[1].pmw_address == 0x8001032Cu
            && r2 && r2->pmg_patches[0].pmp_parts[0]->pmt_writes[1].pmw_address == 0x8001036Cu
            && eu && eu->pmg_patches[0].pmp_parts[0]->pmt_writes[1].pmw_address == 0x8001034Cu, "by their own addresses");
      CHECK(r2 && r2->pmg_patches[0].pmp_parts[0]->pmt_code != kig->pmg_patches[0].pmp_parts[0]->pmt_code
            && r2->pmg_patches[0].pmp_parts[0]->pmt_code[0] == kig->pmg_patches[0].pmp_parts[0]->pmt_code[0],
            "with code built for each, entered at the same places");
      CHECK(eu && !strcmp(eu->pmg_patches[0].pmp_values[2].pmv_label, "100fps") && eu->pmg_patches[0].pmp_values[2].pmv_rate == 120
            && !strcmp(kig->pmg_patches[0].pmp_values[2].pmv_label, "120fps"),
            "a European console's twice is 100 a second");
   }
   CHECK(!patch_manager_find(0x9E8FE2BAu, 0), "by both check words");
   CHECK(!patch_manager_find(0, 0), "and no other cartridge");
   CHECK(patch_manager_rate() == 60 && patch_manager_cpu_percent() == 100
         && !patch_manager_frame(ram, RAM_WORDS, code_written), "no game: the console's pace");

   /* ---- Killer Instinct Gold: FPS Unlock ---- */
   patch_manager_set_game(kig);
   CHECK(patch_manager_game() == kig, "the game is set");
   patch_manager_select(0, "120");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written)
         && patch_manager_rate() == 60 && patch_manager_cpu_percent() == 100
         && W(KIG_FPS_CODE) == 0, "its loop not in memory yet: the console's pace, nothing written");
   kigold_code(1);
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written), "the loop is there: the patch goes in");
   CHECK(patch_manager_rate() == 120 && patch_manager_cpu_percent() == 200, "120 a second, twice the CPU's time");
   CHECK(W(KIG_FPS_CODE) == kig_fps_code_r0[0]
         && W(KIG_FPS_CODE + 4 * (sizeof(kig_fps_code_r0) / 4 - 1)) == kig_fps_code_r0[sizeof(kig_fps_code_r0) / 4 - 1],
         "its code");
   CHECK(W(KIG_FPS_RATE) == 120, "the rate, for the code");
   CHECK(W(0x800020D8u) == T_JAL(KIG_RETRACE), "the scheduler asks before it hands a queue the vertical blank's message");
   CHECK(W(0x80010308u) == T_JAL(KIG_VBLANK), "the loop asks at each vertical blank");
   CHECK(W(0x800105C0u) == T_JAL(KIG_TICK) && W(0x80011630u) == T_JAL(KIG_TICK), "both calls of the tick");
   CHECK(W(0x80010854u) == T_JAL(KIG_CAMERA), "the camera's step");
   CHECK(W(0x800115A4u) == T_JAL(KIG_SEND), "the picture's list handed over");
   CHECK(W(0x80010E9Cu) == T_J(KIG_PAUSE_BOX), "the pause's box");
   CHECK(W(0x80010A34u) == T_JAL(KIG_ROTATE) && W(0x8001DE34u) == T_JAL(KIG_DECODE),
         "and its other part: the sprites decompressed once");
   CHECK(W(0x8002AFA8u) == T_JAL(KIG_AUDIO), "the audio thread's work: 60 times a second whatever the rate");
   CHECK(W(0x80010810u) == T_JAL(KIG_SOUND1) && W(0x80010BF8u) == T_JAL(KIG_SOUND2),
         "the sounds of the place: once a tick");
   CHECK(KIG_FPS_STATE >= 0x80007E40u
         && KIG_FPS_STATE + 4 * KIG_FPS_STATE_WORDS <= KIG_SPRITES_STATE
         && KIG_SPRITES_STATE + 4 * KIG_SPRITES_STATE_WORDS <= KIG_FPS_CODE,
         "what the core clears lies before the code, each part's own");
   CHECK(!(KIG_FPS_CODE & 0xFFFu)
         && sizeof(kig_fps_code_r0) <= 0x1000u && sizeof(kig_fps_code_r1) <= 0x1000u
         && sizeof(kig_fps_code_r2) <= 0x1000u && sizeof(kig_fps_code_eu) <= 0x1000u
         && (KIG_FPS_STATE >> 12) < (KIG_FPS_CODE >> 12) && KIG_FPS_BIG >= KIG_FPS_CODE + 0x1000u,
         "FPS Unlock's code has 4 KiB to itself: nothing kept is written beside it, which would have the recompiler make it again");
   CHECK(KIG_SPRITES_CODE >= KIG_FPS_BIG + 0x12E8u
         && KIG_SPRITES_CODE + sizeof(kig_sprites_code_r0) <= KIG_FPS_END
         && KIG_SPRITES_CODE + sizeof(kig_sprites_code_eu) <= KIG_FPS_END,
         "the sprites' code lies after what FPS Unlock keeps");
   CHECK(W(KIG_SPRITES_CODE) == kig_sprites_code_r0[0], "and is in with it");
   CHECK(KIG_FPS_END <= 0x8000A800u,
         "all of it under 0x8000A800 of the main thread's stack, which is used from 0x8000B060 up");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written), "and stays in");
   patch_manager_select(0, "90");
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) == 0 && W(KIG_FPS_RATE) == 90
         && patch_manager_rate() == 90 && patch_manager_cpu_percent() == 300,
         "90: the rate's word, the console's rate, three times the CPU's time");
   patch_manager_select(0, "60");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(KIG_FPS_RATE) == 60 && patch_manager_rate() == 60 && patch_manager_cpu_percent() == 200,
         "60: the console's rate, twice the CPU's time");
   /* off, in two steps: the code undoes what it does between two frames
    * and says so, then its ways in are taken back */
   patch_manager_select(0, "disabled");
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && patch_manager_cpu_percent() == 100
         && patch_manager_rate() == 60, "off: the console's pace at once");
   CHECK(W(KIG_FPS_RATE) == 0 && W(0x80010308u) == T_JAL(KIG_VBLANK), "the code is told, its ways in still there");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010308u) == T_JAL(KIG_VBLANK),
         "and stay until it answers");
   patch_manager_select(0, "120");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(KIG_FPS_RATE) == 120 && patch_manager_rate() == 120, "on again meanwhile: as it was");
   patch_manager_select(0, "disabled");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   W(KIG_FPS_IDLE) = 1;
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written)
         && W(0x80010308u) == 0x8C42A414u && W(0x800105C0u) == 0x0C0045E3u && W(0x80011630u) == 0x0C0045E3u
         && W(0x80010854u) == 0x0C00AEF4u && W(0x800115A4u) == 0x0C000E44u && W(0x80010E9Cu) == 0x530000F0u
         && W(0x8002AFA8u) == 0x0C00AC0Du && W(0x80010810u) == 0x0C00A1C2u && W(0x80010BF8u) == 0x0C00A1F5u
         && W(0x800020D8u) == 0x0C000E44u,
         "off: out, the game's words back");
   CHECK(W(0x80010A34u) == 0x0C007420u && W(0x8001DE34u) == 0x0C00C430u,
         "the sprites' part went out at once: it has nothing to undo");

   /* ---- Code Optimizations, and the part it has with FPS Unlock ---- */
   patch_manager_select(1, "enabled");
   written_runs = 0;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written)
         && W(0x80010A34u) == T_JAL(KIG_ROTATE) && W(0x8001DE34u) == T_JAL(KIG_DECODE)
         && W(0x80010308u) == 0x8C42A414u && patch_manager_rate() == 60 && patch_manager_cpu_percent() == 100,
         "Code Optimizations alone: the sprites' part and no other, at the console's pace");
   W(KIG_SPRITES_STATE + 4) = 0x12345678u;
   patch_manager_select(0, "120");
   written_runs = 0;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010308u) == T_JAL(KIG_VBLANK)
         && W(0x80010A34u) == T_JAL(KIG_ROTATE) && W(KIG_SPRITES_STATE + 4) == 0x12345678u
         && written_runs == 10,
         "FPS Unlock too: its own ten words, the part they share left as it is");
   patch_manager_select(1, "disabled");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010A34u) == T_JAL(KIG_ROTATE)
         && W(0x8001DE34u) == T_JAL(KIG_DECODE), "Code Optimizations off with FPS Unlock on: the part stays");
   patch_manager_select(1, "enabled");
   patch_manager_select(0, "disabled");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   W(KIG_FPS_IDLE) = 1;
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(0x80010308u) == 0x8C42A414u && W(0x80010A34u) == T_JAL(KIG_ROTATE)
         && W(KIG_SPRITES_STATE + 4) == 0x12345678u, "FPS Unlock off with Code Optimizations on: the same");
   patch_manager_select(1, "disabled");
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written)
         && W(0x80010A34u) == 0x0C007420u && W(0x8001DE34u) == 0x0C00C430u, "both off: out");
   patch_manager_select(1, "enabled");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(KIG_SPRITES_STATE + 4) == 0, "in again: what the part keeps is cleared");
   patch_manager_select(1, "disabled");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   W(KIG_FPS_STATE + 0x20) = 0x12345678u;
   patch_manager_select(0, "120");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(KIG_FPS_STATE + 0x20) == 0 && W(KIG_FPS_IDLE) == 0 && W(KIG_FPS_RATE) == 120,
         "in again: what the code keeps is cleared");
   patch_manager_select(0, "no such value");
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && patch_manager_rate() == 60,
         "a value it has none for is off");
   patch_manager_select(0, "120");
   patch_manager_frame(ram, RAM_WORDS, code_written);
   kigold_code(0);
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && patch_manager_rate() == 60
         && W(0x80010308u) == 0, "other code where the loop was: out, and that code left alone");
   patch_manager_select(0, NULL);
   patch_manager_select(7, "60");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written), "a patch it has not is nothing");
   CHECK(!patch_manager_frame(NULL, 0, code_written), "nor is no memory");

   /* ---- a patch with words and code of its own ---- */
   memset(ram, 0, sizeof(ram));
   patch_manager_set_game(&t_game);
   CHECK(patch_manager_rate() == 60, "a game set has every patch off");
   patch_manager_select(0, "120");
   W(0x80010010u) = 0x0C001000u;
   W(0x80010020u) = 0x0C001234u;
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010010u) == 0x0C001000u
         && W(0x80008000u) == 0, "without its check nothing is written");
   W(0x80010030u) = 0x0C001111u;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010030u) == 0x0C002222u
         && patch_manager_rate() == 60, "but a part that needs no check goes in, and the pace is not yet the patch's");
   W(0x80010000u) = 0x11111111u;
   W(0x80008104u) = 0x55555555u;
   written_runs = written_words = 0;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written), "with it the patch goes in");
   CHECK(W(0x80010010u) == 0x0C002000u && W(0x80010020u) == 0, "its words");
   CHECK(W(0x80008000u) == 0x03E00008u && W(0x80008008u) == 0x24020001u, "its code");
   CHECK(W(0x80008100u) == 4 && W(0x80008104u) == 0, "its setting, in what it keeps, cleared");
   CHECK(written_runs == 3 && written_words == 5, "the processor is told of the code and of each word");
   CHECK(W(0x80010030u) == 0x0C002222u, "the part it shares was in already");
   CHECK(patch_manager_rate() == 120 && patch_manager_cpu_percent() == 200, "its pace");
   written_runs = 0;
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && written_runs == 0, "nothing more the next frame");
   patch_manager_select(0, "90");
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80008100u) == 3
         && patch_manager_rate() == 90 && patch_manager_cpu_percent() == 150, "another setting: its word and pace");
   W(0x80008004u) = 0xDEADBEEFu;
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(0x80008004u) == 0 && written_runs == 1 && written_last == 0x80008000u, "code the game wrote over is put back");
   /* half of it gone, as a game loading other code over it: left alone */
   W(0x80010020u) = 0x12345678u;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && patch_manager_rate() == 60
         && W(0x80010010u) == 0x0C002000u, "words that are neither the game's nor the patch's: out, untouched");
   W(0x80010020u) = 0;
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(patch_manager_rate() == 90, "and in again as they come back");
   patch_manager_select(0, NULL);
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010010u) == 0x0C001000u
         && W(0x80010020u) == 0x0C001234u && patch_manager_rate() == 60, "off: the game's words back");
   CHECK(W(0x80008000u) == 0x03E00008u, "the code stays: the processor may be in it");
   CHECK(W(0x80010030u) == 0x0C001111u, "and the part it shared is out with it");
   /* a part of two patches: in while either is on, written once */
   patch_manager_select(1, "enabled");
   written_runs = 0;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010030u) == 0x0C002222u && written_runs == 1
         && W(0x80010010u) == 0x0C001000u, "the other patch alone: the shared part, once");
   patch_manager_select(0, "120");
   written_runs = 0;
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(0x80010030u) == 0x0C002222u && W(0x80010010u) == 0x0C002000u && written_runs == 2,
         "both: the first patch's own words written, the shared one not again");
   patch_manager_select(1, NULL);
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(0x80010030u) == 0x0C002222u, "one of the two off: still in");
   patch_manager_select(0, NULL);
   patch_manager_frame(ram, RAM_WORDS, code_written);
   CHECK(W(0x80010030u) == 0x0C001111u && W(0x80010010u) == 0x0C001000u, "both off: out");
   /* a savestate of another build's making: its jump where this one's goes */
   patch_manager_select(0, "120");
   W(0x80010010u) = 0x0C002040u;   /* jal 0x80008100: into the patch's memory, not this build's word */
   written_runs = 0;
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010010u) == 0x0C002000u
         && patch_manager_rate() == 120, "another build's jump is given back to the game and this build's goes in");
   W(0x80010020u) = 0x0C001234u;   /* and one of its two words the game's, one the patch's */
   CHECK(!patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010010u) == 0x0C002000u
         && W(0x80010020u) == 0 && patch_manager_rate() == 120, "some words in and some not: all in again");
   W(0x80010010u) = 0x0C123456u;   /* a jump elsewhere: the game's own doing */
   CHECK(patch_manager_frame(ram, RAM_WORDS, code_written) && W(0x80010010u) == 0x0C123456u
         && patch_manager_rate() == 60, "a jump elsewhere is left alone, and the part is out");
   W(0x80010010u) = 0x0C001000u;
   patch_manager_frame(ram, RAM_WORDS, code_written);
   patch_manager_select(0, NULL);
   patch_manager_frame(ram, RAM_WORDS, code_written);
   /* memory that ends before the patch's addresses */
   patch_manager_select(0, "120");
   CHECK(!patch_manager_frame(ram, 0x1000, code_written) && W(0x80010010u) == 0x0C001000u, "a word outside the memory is not there");
   patch_manager_set_game(NULL);

   /* ---- the pace ---- */
   {
      /* NTSC: the VI clock, 60 expected, V_SYNC 0x20D */
      const unsigned clock = 48681812u;
      unsigned line  = vi_pace_count_per_scanline(clock, 60, 0x20D, 100);
      unsigned delay = 0x20E * line;
      double own     = vi_pace_refresh_rate(clock, delay, 60, 100);
      unsigned line2 = vi_pace_count_per_scanline(clock, 60, 0x20D, 200);
      unsigned line3 = vi_pace_count_per_scanline(clock, 60, 0x20D, 150);
      double r;

      CHECK(delay == 811092u, "the console's own field");
      CHECK(fabs(own - (double)clock / 811092.0) < 1e-9, "and its own rate");
      CHECK(line2 == 2 * line, "twice the CPU's time: a field of twice the counts");
      r = vi_pace_refresh_rate(clock, 0x20E * line2, 60, 200);
      CHECK(r > own * 0.999999 && r < own * 1.000001, "at the same rate");
      r = vi_pace_refresh_rate(clock, 0x20E * line3, 90, 150);
      CHECK(r > own * 1.5 * 0.99999 && r < own * 1.5 * 1.00001, "90: one and a half times the vertical blanks");
      r = vi_pace_refresh_rate(clock, 0x20E * line2, 120, 200);
      CHECK(r > own * 2 * 0.999999 && r < own * 2 * 1.000001, "120: twice");
      /* the rate a frontend is told */
      r = vi_pace_standard_rate(clock, 60, 0x20D, 60, 100);
      CHECK(fabs(r - own) < 1e-9, "the usual field's rate is the console's own");
      CHECK(vi_pace_declared_rate(0.0, r) == r, "and declared before the game has set V_SYNC");
      CHECK(vi_pace_declared_rate(vi_pace_standard_rate(clock, 60, 0x20C, 60, 100), r) == r,
            "and for a field one half line shorter");
      CHECK(vi_pace_declared_rate(vi_pace_standard_rate(clock, 60, 0x20D, 120, 200), r) > 119.0,
            "but not for a patch's twice as many");
      CHECK(fabs(vi_pace_declared_rate((double)clock / (1500.0 * 525.0), (double)clock / (1500.0 * 526.0))
            - (double)clock / (1500.0 * 525.0)) < 1e-9, "nor where V_SYNC itself moves it");
      CHECK(vi_pace_counts(4520000u, 60, 100) == 4520000u, "the DAC's counts are the console's at its own pace");
      CHECK(vi_pace_count_per_scanline(clock, 60, 0x20D, 0) == line && vi_pace_counts(4520000u, 0, 0) == 4520000u
            && vi_pace_refresh_rate(clock, delay, 0, 0) == own, "a pace never set is the console's");
      CHECK(vi_pace_counts(4520000u, 120, 200) == 4 * 4520000u, "and four times as many at 120 with twice the CPU's time");
      CHECK(vi_pace_own_counts(4 * 4520000u, 120, 200) == 4520000u && vi_pace_own_counts(4520000u, 60, 100) == 4520000u
            && vi_pace_own_counts(4520000u, 0, 0) == 4520000u,
            "and back: a field's silence is as long at any pace");
      CHECK(vi_pace_counts(0x3FFFFu * 0x4000u / 4, 120, 400) == (uint64_t)(0x3FFFFu * 0x4000u / 4) * 8,
            "the longest transfer does not wrap");
   }

   /* ---- Killer Instinct Gold: the cache routines return at once ---- */
   {
      static const struct { uint32_t c1, c2, wball; } kig_carts[] = {
         {0x9E8FE2BAu, 0x8B270770u, 0x80036DC0u},  /* USA 1.0 */
         {0x9E8FCDFAu, 0x49F5652Bu, 0x80036E20u},  /* USA 1.1 */
         {0xF908CA4Cu, 0x36464327u, 0x80036CA0u},  /* USA 1.2 */
         {0x979B263Eu, 0xF8470004u, 0x80036E10u}   /* Europe */
      };
      unsigned c, p;
      for (c = 0; c < sizeof(kig_carts) / sizeof(kig_carts[0]); c++)
         for (p = 0; p < 2; p++)
         {
            /* through Code Optimizations, then through FPS Unlock alone */
            const patch_manager_game_t *kg = patch_manager_find(kig_carts[c].c1, kig_carts[c].c2);
            const patch_manager_part_t *cp;
            unsigned k;
            CHECK(kg != NULL, "each Killer Instinct Gold cartridge");
            if (!kg)
               continue;
            cp = kg->pmg_patches[1].pmp_parts[1];
            CHECK(cp->pmt_num_writes == 3 && !cp->pmt_code && cp->pmt_writes[0].pmw_address == kig_carts[c].wball,
                  "three routines, words alone, the whole cache's at the cartridge's own place");
            memset(ram, 0, sizeof(ram));
            for (k = 0; k < cp->pmt_num_writes; k++)
               W(cp->pmt_writes[k].pmw_address) = cp->pmt_writes[k].pmw_original;
            patch_manager_set_game(kg);
            patch_manager_select(p ? 0 : 1, p ? "60" : "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(kig_carts[c].wball) == cp->pmt_writes[0].pmw_original,
                  "the inflated code not there yet: nothing written");
            for (k = 0; k < cp->pmt_num_checks; k++)
               W(cp->pmt_checks[k].pmw_address) = cp->pmt_checks[k].pmw_original;
            patch_manager_frame(ram, RAM_WORDS, code_written);
            for (k = 0; k < cp->pmt_num_writes; k++)
               CHECK(W(cp->pmt_writes[k].pmw_address) == 0x03E00008u, "each returns at its first word");
            patch_manager_select(p ? 0 : 1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            for (k = 0; k < cp->pmt_num_writes; k++)
               CHECK(W(cp->pmt_writes[k].pmw_address) == cp->pmt_writes[k].pmw_original, "off: the game's own again");

            /* the read of a long run without a vertical blank's wait */
            cp = kg->pmg_patches[1].pmp_parts[3];
            CHECK(cp->pmt_num_writes == 2 && !cp->pmt_code && cp->pmt_writes[0].pmw_address == 0x80000854u
                  && cp->pmt_writes[0].pmw_value == 0 && cp->pmt_writes[1].pmw_value == 0x240F0001u,
                  "the read: the wait taken out, the message read as a vertical blank's, words alone");
            memset(ram, 0, sizeof(ram));
            for (k = 0; k < cp->pmt_num_writes; k++)
               W(cp->pmt_writes[k].pmw_address) = cp->pmt_writes[k].pmw_original;
            patch_manager_select(p ? 0 : 1, p ? "60" : "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(0x80000854u) == 0x0C000C04u, "the read not all there: nothing written");
            for (k = 0; k < cp->pmt_num_checks; k++)
               W(cp->pmt_checks[k].pmw_address) = cp->pmt_checks[k].pmw_original;
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(0x80000854u) == 0 && W(0x80000868u) == 0x240F0001u, "then both words");
            patch_manager_select(p ? 0 : 1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(0x80000854u) == 0x0C000C04u && W(0x80000868u) == 0x85CF0000u, "off: the game's own again");
         }
      patch_manager_set_game(NULL);
      memset(ram, 0, sizeof(ram));
   }

   /* ---- Killer Instinct Gold: Reduce Audio Latency ---- */
   {
      static const uint32_t kig_crc[4][2] = {
         {0x9E8FE2BAu, 0x8B270770u}, {0x9E8FCDFAu, 0x49F5652Bu},
         {0xF908CA4Cu, 0x36464327u}, {0x979B263Eu, 0xF8470004u}
      };
      unsigned c;
      for (c = 0; c < 4; c++)
      {
         const patch_manager_game_t *kg = patch_manager_find(kig_crc[c][0], kig_crc[c][1]);
         const patch_manager_part_t *ap;
         unsigned k;
         if (!kg)
            continue;
         ap = kg->pmg_patches[2].pmp_parts[0];
         CHECK(ap->pmt_num_writes == 2 && ap->pmt_code == kg->pmg_patches[1].pmp_parts[0]->pmt_code
               && ap->pmt_code_address == KIG_SPRITES_CODE && ap->pmt_state_words == 0,
               "two words, into the sprites' code, nothing kept");
         memset(ram, 0, sizeof(ram));
         for (k = 0; k < ap->pmt_num_writes; k++)
            W(ap->pmt_writes[k].pmw_address) = ap->pmt_writes[k].pmw_original;
         for (k = 0; k < ap->pmt_num_checks; k++)
            W(ap->pmt_checks[k].pmw_address) = ap->pmt_checks[k].pmw_original;
         patch_manager_set_game(kg);
         patch_manager_select(1, NULL);
         patch_manager_select(2, "enabled");
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(ap->pmt_writes[0].pmw_address) == 0x00002825u, "the work at a vertical blank hands over nothing");
         CHECK(W(ap->pmt_writes[1].pmw_address) == T_JAL(KIG_AUDIO_DONE), "the buffer handed over when made");
         CHECK(W(KIG_AUDIO_DONE) == ap->pmt_code[(KIG_AUDIO_DONE - KIG_SPRITES_CODE) / 4],
               "its code there without Code Optimizations");
         CHECK(W(KIG_SPRITES_STATE) == 0 && W(KIG_DECODE) != 0, "the sprites' state left alone");
         patch_manager_select(2, NULL);
         patch_manager_frame(ram, RAM_WORDS, code_written);
         for (k = 0; k < ap->pmt_num_writes; k++)
            CHECK(W(ap->pmt_writes[k].pmw_address) == ap->pmt_writes[k].pmw_original, "off: the game's own again");
      }
      patch_manager_set_game(NULL);
      memset(ram, 0, sizeof(ram));
   }

   /* ---- Killer Instinct Gold: Expansion Pak Enhancements ---- */
   {
      static const uint32_t kig_crc[4][2] = {
         {0x9E8FE2BAu, 0x8B270770u}, {0x9E8FCDFAu, 0x49F5652Bu},
         {0xF908CA4Cu, 0x36464327u}, {0x979B263Eu, 0xF8470004u}
      };
      unsigned c;
      for (c = 0; c < 4; c++)
      {
         const patch_manager_game_t *kg = patch_manager_find(kig_crc[c][0], kig_crc[c][1]);
         const patch_manager_part_t *xp;
         uint32_t at;
         unsigned k;
         if (!kg)
            continue;
         const patch_manager_part_t *ip;
         unsigned q;
         xp = kg->pmg_patches[3].pmp_parts[0];
         ip = kg->pmg_patches[3].pmp_parts[1];
         at = xp->pmt_writes[0].pmw_address;
         memset(ram, 0, sizeof(ram));
         for (q = 0; q < 2; q++)
         {
            const patch_manager_part_t *pp = q ? ip : xp;
            for (k = 0; k < pp->pmt_num_checks; k++)
               W(pp->pmt_checks[k].pmw_address) = pp->pmt_checks[k].pmw_original;
            for (k = 0; k < pp->pmt_num_writes; k++)
               W(pp->pmt_writes[k].pmw_address) = pp->pmt_writes[k].pmw_original;
         }
         patch_manager_set_game(kg);
         patch_manager_select(1, NULL);
         patch_manager_select(3, "auto");
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(at) == 0x27BDFFD0u && W(KIG_XPAK_CODE) == 0
               && W(0x80000900u) == 0x3C028001u && W(0x80000FA0u) == 0x27BDFFA0u
               && W(KIG_INFLATE_CODE) == 0,
               "Auto without the Expansion Pak: nothing written, the faster inflater neither");
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         CHECK(W(at) == T_J(KIG_XPAK_DECODE), "with it: the decompression's way in leads to the sprites kept");
         CHECK(W(0x80000900u) == T_J(KIG_XPAK_INFLATE) && W(0x80000904u) == 0
               && W(0x80000FA0u) == T_J(KIG_INFLATE_CODES) && W(0x80000FA4u) == 0
               && W(KIG_INFLATE_CODE) == ip->pmt_code[0]
               && KIG_INFLATE_CODE >= 0x8000A400u && KIG_INFLATE_END <= 0x8000B000u,
               "the inflater's way in leads to what it made kept, its codes to the faster reader, below the stack");
         CHECK(W(KIG_XPAK_CODE) == xp->pmt_code[0] && KIG_XPAK_CODE >= 0x80401000u
               && KIG_XPAK_END <= KIG_XPAK_STATE && (KIG_XPAK_STATE & 0xFFFu) == 0
               && KIG_XPAK_STATE + 4 * KIG_XPAK_STATE_WORDS <= 0x80410000u,
               "its code and what it keeps in the Expansion Pak's memory, apart, below the store");
         W(KIG_XPAK_STATE) = 5;
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         CHECK(W(KIG_XPAK_STATE) == 5, "in already: what it keeps left as it is");
         patch_manager_select(3, NULL);
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         CHECK(W(at) == 0x27BDFFD0u && W(0x80000900u) == 0x3C028001u && W(0x80000FA0u) == 0x27BDFFA0u,
               "off: the game's own words again");
         patch_manager_select(1, "enabled");
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(0x80000FA0u) == T_J(KIG_INFLATE_CODES) && W(0x80000900u) == 0x3C028001u,
               "Code Optimizations alone: the faster inflater, no Expansion Pak needed");
         patch_manager_select(1, NULL);
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         patch_manager_select(3, "auto");
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         CHECK(W(KIG_XPAK_STATE) == 0, "in again: what it keeps cleared");
      }
      patch_manager_set_game(NULL);
      memset(ram, 0, sizeof(ram));
   }

   /* ---- Super Mario 64: Expansion Pak Enhancements ---- */
   {
      static const uint32_t sm64_crc[5][2] = {
         {0x635A2BFFu, 0x8B022326u}, {0x4EAA3D0Eu, 0x74757C24u}, {0xA03CF036u, 0xBCC1C5D2u},
         {0xD6FBA4A8u, 0x6326AA2Cu}, {0x81300A19u, 0xFFA52CB7u}
      };
      unsigned c;
      for (c = 0; c < 5; c++)
      {
         const patch_manager_game_t *sg = patch_manager_find(sm64_crc[c][0], sm64_crc[c][1]);
         const patch_manager_part_t *xp;
         unsigned k;
         if (!sg)
            continue;
         xp = sg->pmg_patches[3].pmp_parts[0];
         memset(ram, 0, sizeof(ram));
         for (k = 0; k < xp->pmt_num_checks; k++)
            W(xp->pmt_checks[k].pmw_address) = xp->pmt_checks[k].pmw_original;
         for (k = 0; k < xp->pmt_num_writes; k++)
            W(xp->pmt_writes[k].pmw_address) = xp->pmt_writes[k].pmw_original;
         patch_manager_set_game(sg);
         patch_manager_select(1, NULL);
         patch_manager_select(3, "auto");
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(xp->pmt_writes[0].pmw_address) == xp->pmt_writes[0].pmw_original && W(SM64_XPAK_CODE) == 0,
               "Super Mario 64, Auto without the Expansion Pak: nothing written");
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         CHECK(xp->pmt_num_writes == 4 && W(xp->pmt_writes[0].pmw_address) == T_JAL(SM64_XPAK_DMA)
               && W(xp->pmt_writes[2].pmw_address) == T_JAL(SM64_XPAK_DECOMPRESS),
               "with it: the two reads and the two decompressions lead to the segments kept");
         CHECK(W(SM64_XPAK_CODE) == xp->pmt_code[0] && SM64_XPAK_END <= SM64_XPAK_STATE
               && SM64_XPAK_STATE + 4 * SM64_XPAK_STATE_WORDS <= 0x80410000u,
               "its code and its list in the Expansion Pak's memory, below the store");
         {
            /* with Code Optimizations, whose jump at decompress's first
             * word the misses go through */
            const patch_manager_part_t *mp = sg->pmg_patches[1].pmp_parts[1];
            for (k = 0; k < mp->pmt_num_checks; k++)
               W(mp->pmt_checks[k].pmw_address) = mp->pmt_checks[k].pmw_original;
            W(mp->pmt_writes[0].pmw_address) = mp->pmt_writes[0].pmw_original;
            patch_manager_select(1, "enabled");
            patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
            CHECK(W(mp->pmt_writes[0].pmw_address) == T_J(SM64_MIO0)
                  && W(xp->pmt_writes[2].pmw_address) == T_JAL(SM64_XPAK_DECOMPRESS),
                  "and Code Optimizations' unpacker beside it");
            patch_manager_select(1, NULL);
            patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         }
         patch_manager_select(3, NULL);
         patch_manager_frame(ram, RAM_WORDS_XPAK, code_written);
         for (k = 0; k < xp->pmt_num_writes; k++)
            CHECK(W(xp->pmt_writes[k].pmw_address) == xp->pmt_writes[k].pmw_original, "off: the game's own again");
      }
      patch_manager_set_game(NULL);
      memset(ram, 0, sizeof(ram));
   }

   /* ---- Super Mario 64: Graphics Enhancements ---- */
   {
      static const struct { uint32_t c1, c2, at, check, value, original; } sm64_carts[] = {
         {0x635A2BFFu, 0x8B022326u, 0x8027BE20u, 0x8728001Cu, 0x00004825u, 0x00084823u}, /* USA */
         {0x4EAA3D0Eu, 0x74757C24u, 0x8027B870u, 0x8728001Cu, 0x00004825u, 0x00084823u}, /* Japan */
         {0xA03CF036u, 0xBCC1C5D2u, 0x8026C180u, 0x8443001Cu, 0x00001825u, 0x00031823u}, /* Europe */
         {0xD6FBA4A8u, 0x6326AA2Cu, 0x802746BCu, 0x8443001Cu, 0x00001825u, 0x00031823u}, /* Shindou */
         {0x81300A19u, 0xFFA52CB7u, 0x8026FF34u, 0x8443001Cu, 0x00001825u, 0x00031823u}  /* LodgeNet */
      };
      unsigned c;
      for (c = 0; c < sizeof(sm64_carts) / sizeof(sm64_carts[0]); c++)
      {
         const patch_manager_game_t *sm = patch_manager_find(sm64_carts[c].c1, sm64_carts[c].c2);
         const patch_manager_write_t *checks;
         CHECK(sm && sm->pmg_num_patches == 4 && !sm->pmg_patches[0].pmp_default
               && sm->pmg_patches[3].pmp_default && !strcmp(sm->pmg_patches[3].pmp_default, "auto")
               && sm->pmg_patches[3].pmp_parts[0]->pmt_min_words == 0x200000u
               && !sm->pmg_patches[2].pmp_default && !strcmp(sm->pmg_patches[2].pmp_label, "Reduce Audio Latency")
               && !strcmp(sm->pmg_patches[0].pmp_label, "Graphics Enhancements")
               && sm->pmg_patches[1].pmp_default && !strcmp(sm->pmg_patches[1].pmp_default, "enabled")
               && !strcmp(sm->pmg_patches[1].pmp_label, "Code Optimizations"),
               "each Super Mario 64 cartridge is known, Graphics Enhancements and Reduce Audio Latency off to start, Code Optimizations on");
         if (!sm)
            continue;
         checks = sm->pmg_patches[0].pmp_parts[0]->pmt_checks;
         memset(ram, 0, sizeof(ram));
         patch_manager_set_game(sm);
         patch_manager_select(0, "enabled");
         W(sm64_carts[c].at) = sm64_carts[c].original;
         W(sm64_carts[c].at - 4) = sm64_carts[c].check;
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(sm64_carts[c].at) == sm64_carts[c].original, "the word after the negation not the game's: nothing written");
         W(sm64_carts[c].at + 4) = checks[1].pmw_original;
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(sm64_carts[c].at) == sm64_carts[c].value, "on: the distance read is 0");
         CHECK(patch_manager_rate() == 60 && patch_manager_cpu_percent() == 100, "and the console's pace");
         patch_manager_select(0, NULL);
         patch_manager_frame(ram, RAM_WORDS, code_written);
         CHECK(W(sm64_carts[c].at) == sm64_carts[c].original, "off: the game's own word again");
         {
            /* Code Optimizations: the three cache routines return at once */
            const patch_manager_part_t *cp = sm->pmg_patches[1].pmp_parts[0];
            unsigned k;
            for (k = 0; k < cp->pmt_num_checks; k++)
               W(cp->pmt_checks[k].pmw_address) = cp->pmt_checks[k].pmw_original;
            for (k = 0; k < cp->pmt_num_writes; k++)
               W(cp->pmt_writes[k].pmw_address) = cp->pmt_writes[k].pmw_original;
            patch_manager_select(1, "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(cp->pmt_num_writes == 3, "three routines");
            for (k = 0; k < cp->pmt_num_writes; k++)
               CHECK(W(cp->pmt_writes[k].pmw_address) == 0x03E00008u, "each returns at its first word");
            CHECK(W(sm64_carts[c].at) == sm64_carts[c].original, "and the distance is the game's");
            patch_manager_select(1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            for (k = 0; k < cp->pmt_num_writes; k++)
               CHECK(W(cp->pmt_writes[k].pmw_address) == cp->pmt_writes[k].pmw_original, "off: the game's own again");
         }
         {
            /* Code Optimizations: MIO0 unpacked by sm64_mio0.S */
            const int sm64_o0 = !strcmp(sm->pmg_name, "Super Mario 64 (USA)")
                  || !strcmp(sm->pmg_name, "Super Mario 64 (Japan)");
            const patch_manager_part_t *mp = sm->pmg_patches[1].pmp_parts[1];
            const uint32_t d = mp->pmt_writes[0].pmw_address;
            unsigned k;
            CHECK(sm->pmg_patches[1].pmp_num_parts == (sm64_o0 ? 5u : 2u) && mp->pmt_num_writes == 1
                  && mp->pmt_code_words == sizeof(sm64_mio0_code) / sizeof(sm64_mio0_code[0])
                  && mp->pmt_code[0] == sm64_mio0_code[0] && mp->pmt_code_address == SM64_MIO0
                  && SM64_MIO0 + 4 * mp->pmt_code_words <= 0x80000300u,
                  "the unpacker below libultra's variables, one word into it");
            W(d) = mp->pmt_writes[0].pmw_original;
            patch_manager_select(1, "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(d) == mp->pmt_writes[0].pmw_original && W(SM64_MIO0) == 0, "decompress not all there: nothing written");
            for (k = 0; k < mp->pmt_num_checks; k++)
               W(mp->pmt_checks[k].pmw_address) = mp->pmt_checks[k].pmw_original;
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(d) == T_J(SM64_MIO0) && W(SM64_MIO0) == sm64_mio0_code[0]
                  && W(SM64_MIO0 + 4 * (mp->pmt_code_words - 2)) == 0x03E00008u,
                  "on: decompress jumps to the unpacker, there in full");
            patch_manager_select(1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(d) == mp->pmt_writes[0].pmw_original, "off: decompress the game's own again");
         }
         if (!strcmp(sm->pmg_name, "Super Mario 64 (USA)") || !strcmp(sm->pmg_name, "Super Mario 64 (Japan)"))
         {
            /* Code Optimizations, the cartridges built without optimisation:
             * four matrix routines jump to sm64_math.S from their second word */
            const patch_manager_part_t *tp = sm->pmg_patches[1].pmp_parts[2];
            unsigned k;
            CHECK(tp->pmt_num_writes == 6 && tp->pmt_code_address == SM64_MATH
                  && tp->pmt_code_words == sizeof(sm64_math_code) / sizeof(sm64_math_code[0])
                  && SM64_MATH + 4 * tp->pmt_code_words <= 0x80378800u,
                  "the matrix routines below math_util.c, six ways in");
            for (k = 0; k < tp->pmt_num_writes; k++)
               W(tp->pmt_writes[k].pmw_address) = tp->pmt_writes[k].pmw_original;
            patch_manager_select(1, "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(tp->pmt_writes[0].pmw_address) == tp->pmt_writes[0].pmw_original && W(SM64_MATH) == 0,
                  "math_util.c not there: nothing written");
            for (k = 0; k < tp->pmt_num_checks; k++)
               W(tp->pmt_checks[k].pmw_address) = tp->pmt_checks[k].pmw_original;
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(0x80378E6Cu) == T_J(SM64_MATH_COPY) && W(0x80379F64u) == T_J(SM64_MATH_MUL)
                  && W(0x8037A2A0u) == T_J(SM64_MATH_SCALE) && W(0x8037A438u) == T_J(SM64_MATH_TO_MTX)
                  && W(0x803795F4u) == T_J(SM64_MATH_ROTATE_XYZ) && W(0x8037979Cu) == T_J(SM64_MATH_BILLBOARD)
                  && W(SM64_MATH) == sm64_math_code[0]
                  && W(SM64_MATH + 4 * (tp->pmt_code_words - 2)) == 0x03E00008u,
                  "on: each routine's second word jumps to its version, there in full");
            patch_manager_select(1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            for (k = 0; k < tp->pmt_num_writes; k++)
               CHECK(W(tp->pmt_writes[k].pmw_address) == tp->pmt_writes[k].pmw_original, "off: the game's own words again");
         }
         if (!strcmp(sm->pmg_name, "Super Mario 64 (USA)") || !strcmp(sm->pmg_name, "Super Mario 64 (Japan)"))
         {
            /* and three drawing routines jump to sm64_draw.S from their
             * second word, the code built for the cartridge */
            const patch_manager_part_t *dp = sm->pmg_patches[1].pmp_parts[3];
            const int us = !strcmp(sm->pmg_name, "Super Mario 64 (USA)");
            const uint32_t *code = us ? sm64_draw_code_us : sm64_draw_code_jp;
            unsigned k;
            CHECK(dp->pmt_num_writes == 7 && dp->pmt_code_address == SM64_DRAW
                  && dp->pmt_code_words == (us ? sizeof(sm64_draw_code_us) : sizeof(sm64_draw_code_jp)) / 4
                  && !memcmp(dp->pmt_code, code, 4 * dp->pmt_code_words)
                  && SM64_DRAW + 4 * dp->pmt_code_words <= SM64_MATH,
                  "the drawing routines below the matrix routines, seven ways in");
            for (k = 0; k < dp->pmt_num_writes; k++)
               W(dp->pmt_writes[k].pmw_address) = dp->pmt_writes[k].pmw_original;
            patch_manager_select(1, "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(dp->pmt_writes[0].pmw_address) == dp->pmt_writes[0].pmw_original && W(SM64_DRAW) == 0,
                  "rendering_graph_node.c not there: nothing written");
            for (k = 0; k < dp->pmt_num_checks; k++)
               W(dp->pmt_checks[k].pmw_address) = dp->pmt_checks[k].pmw_original;
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(dp->pmt_writes[0].pmw_address) == T_J(SM64_DRAW_SIBLINGS)
                  && W(dp->pmt_writes[1].pmw_address) == T_J(SM64_DRAW_OBJECT)
                  && W(dp->pmt_writes[2].pmw_address) == T_J(SM64_DRAW_IN_VIEW)
                  && W(dp->pmt_writes[3].pmw_address) == T_J(SM64_DRAW_ANIMATED)
                  && W(dp->pmt_writes[4].pmw_address) == T_J(SM64_DRAW_APPEND)
                  && W(dp->pmt_writes[5].pmw_address) == T_J(SM64_DRAW_MASTER_SUB)
                  && W(dp->pmt_writes[6].pmw_address) == T_J(SM64_DRAW_ALLOC)
                  && W(SM64_DRAW) == code[0] && W(SM64_DRAW + 4 * (dp->pmt_code_words - 1)) == code[dp->pmt_code_words - 1],
                  "on: each routine's second word jumps to its version, there in full");
            CHECK(dp->pmt_writes[0].pmw_address == (us ? 0x8027DEACu : 0x8027D8FCu), "geo_process_node_and_siblings of this cartridge");
            {
               /* and cur_obj_update, from its second word too */
               const patch_manager_part_t *up = sm->pmg_patches[1].pmp_parts[4];
               const uint32_t *ucode = us ? sm64_update_code_us : sm64_update_code_jp;
               CHECK(up->pmt_num_writes == 1 && up->pmt_code_address == SM64_UPDATE
                     && SM64_UPDATE + 4 * up->pmt_code_words <= SM64_DRAW
                     && up->pmt_writes[0].pmw_address == 0x80385C04u
                     && !memcmp(up->pmt_code, ucode, 4 * up->pmt_code_words),
                     "cur_obj_update below the drawing routines");
               for (k = 0; k < up->pmt_num_checks; k++)
                  W(up->pmt_checks[k].pmw_address) = up->pmt_checks[k].pmw_original;
               W(0x80385C04u) = 0xAFBF0014u;
               patch_manager_frame(ram, RAM_WORDS, code_written);
               CHECK(W(0x80385C04u) == T_J(SM64_UPDATE_OBJ) && W(SM64_UPDATE) == ucode[0],
                     "on: cur_obj_update's second word jumps to its version");
            }
            patch_manager_select(1, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            for (k = 0; k < dp->pmt_num_writes; k++)
               CHECK(W(dp->pmt_writes[k].pmw_address) == dp->pmt_writes[k].pmw_original, "off: the game's own words again");
         }
         {
            /* Reduce Audio Latency: the buffer index's +1 becomes +2 */
            const patch_manager_part_t *ap = sm->pmg_patches[2].pmp_parts[0];
            uint32_t a = ap->pmt_writes[0].pmw_address;
            unsigned k;
            for (k = 0; k < ap->pmt_num_checks; k++)
               W(ap->pmt_checks[k].pmw_address) = ap->pmt_checks[k].pmw_original;
            W(a) = ap->pmt_writes[0].pmw_original;
            CHECK((W(a) & 0xFFFFu) == 1 && (W(a) >> 26) == 9, "an addiu of 1");
            patch_manager_select(2, "enabled");
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(a) == ap->pmt_writes[0].pmw_original + 1, "on: of 2");
            patch_manager_select(2, NULL);
            patch_manager_frame(ram, RAM_WORDS, code_written);
            CHECK(W(a) == ap->pmt_writes[0].pmw_original, "off: of 1 again");
         }
      }
      patch_manager_set_game(NULL);
   }

   if (failures)
   {
      printf("test_patch_manager: %d failed\n", failures);
      return 1;
   }
   printf("test_patch_manager: ok\n");
   return 0;
}
