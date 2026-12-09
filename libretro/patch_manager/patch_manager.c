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
 * Every setting gives the CPU twice the time between two vertical
 * blanks, so the tick and its picture fit and every tick is drawn. The
 * other two run the console's vertical blank at one and a half times and
 * twice its own rate, and the loop is pointed at kigold/kig_fps.c, which
 * has the game's scheduler hand its loops the vertical blank's message at
 * the console's own rate - the main loop and the menus' own run as often
 * as they did - each tick with its own picture as the game draws it and
 * when the game draws it; from a fight the main loop asks for the
 * vertical blanks between as well and goes through as it does paused,
 * the fight's fighters, things, sparks, weather and camera put ahead of
 * where the tick left them by as much of its step as the time since. The
 * game's ticks, the pad they read and all they count are the game's own,
 * as often as they ever were, and nothing is shown later than the game
 * shows it.
 * docs/kigold-fps-unlock.md has the game's side of it and what was
 * measured.
 *
 * The four cartridges have the same code at other addresses
 * (kigold/kig_versions.h), and the patch's code is built for each. The
 * checks are the loop's count, its branch to the tick without a picture
 * and the tick's first word. */
#include "kigold/kig_versions.h"
#include "kigold/kig_fps_code.h"
#include "sm64/sm64_versions.h"
#include "sm64/sm64_xpak_code.h"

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
   "rate and draw fights at each one: a step's own picture as before, " \
   "and between two steps a picture with fighters, thrown things, " \
   "sparks, weather and the camera moved on by as much as the time " \
   "since. The game's steps run, and read the controls, as often as " \
   "before, and nothing is shown later than before."

/* Code Optimizations. The game decompresses a fighter's sprite for one
 * fighter at each picture, the two taking turns, whether or not the
 * fighter shows another sprite than at its last turn: most of what the
 * console's CPU does in a fight, and most of the time for a sprite it has
 * already. kigold/kig_sprites.c leaves that out and has the game keep the
 * sprite it made. FPS Unlock has the same part, so with both on it is in
 * the game once.
 *
 * A second part: the game writes back and invalidates the CPU's data
 * cache before the RSP and the DMA use memory, the whole cache
 * (osWritebackDCacheAll, 512 turns of a loop, twice a frame) and ranges of
 * it (osInvalDCache, osWritebackDCache). The emulated CPU has no data
 * cache and runs a cache instruction as nothing, so the three routines
 * return at their first word: memory and pictures are as they were. The
 * two for ranges lie in the boot code, at one address on every cartridge;
 * the whole cache's in the code the game inflates, at its own on each.
 *
 * A third: what the game loads from the cartridge is deflated, and the
 * inflater's codes (0x80000FA0) load where they read and write from
 * memory again for each byte. kigold/kig_inflate.c reads them with those
 * kept in registers: the same bytes made, the same variables left, in
 * less of the CPU's time, so a load is shorter. It is of Expansion Pak
 * Enhancements too, whose misses it pays for. */
#define KIGOLD_CODE_INFO \
   "The game decompresses each fighter's sprite again and again while " \
   "the fighter goes on showing the same one, cleans a CPU cache the " \
   "emulated console does not have, and unpacks what it loads with code " \
   "that does more work than it needs, and reads long runs of the " \
   "cartridge waiting for the screen between parts. With this on a " \
   "sprite is decompressed once and kept for as long as it is shown, the " \
   "cache is left alone, loading is unpacked faster and read without " \
   "those waits: much less work for the console's CPU, so it leaves " \
   "fewer pictures out and loads are shorter. FPS Unlock does this too, " \
   "at every setting."

/* Reduce Audio Latency. The game's audio thread is the library's audio
 * manager: at a vertical blank it hands the DAC the buffer of sound it
 * made at the one before, then makes the RSP's task for the next and
 * waits for the RSP to be done with it. The buffer is ready from then on
 * and waits for the next vertical blank to be handed over. With the
 * patch it is handed over when the RSP is done with it
 * (kigold/kig_audio.c), and the work at the vertical blank has none to
 * hand over. */
#define KIGOLD_AUDIO_INFO \
   "The game hands its sound to the console's audio output at the frame " \
   "after the one it was made in. With this on it is handed over as soon " \
   "as it is made: sound comes almost a frame (about 15 ms) sooner."

static const patch_manager_value_t kigold_audio_values[] = {
   {"enabled", "ON", 0, 0, 0}
};

/* Expansion Pak Enhancements. A fighter going through a move shows
 * sprites it showed a moment ago, and each of them is decompressed again;
 * so does a screen that shows the fighters when it comes back. And each
 * fight's load inflates much of what the one before inflated: the fight's
 * code, the stage, the fighters. kigold/kig_xpak.c keeps every sprite
 * decompressed and everything inflated in the 4 MiB the Expansion Pak
 * adds, which the game never uses, and copies one asked for again from
 * there. The faster inflater (Code Optimizations' third part) is of this
 * patch too: keeping what is inflated costs a load the first time, and it
 * gives back more. With no Expansion Pak both are out (Auto). */
#define KIGOLD_XPAK_INFO \
   "Uses the Expansion Pak's memory, which the game leaves unused, where " \
   "it saves work without changing what the game does. Each fighter " \
   "sprite the game decompresses, and everything it unpacks while " \
   "loading, is kept there and copied back when it is asked for again, " \
   "instead of being made again: much less work for the console's CPU " \
   "in a fight and on the screens that show the fighters, and a load " \
   "the game has done before is much shorter. Auto: on when the " \
   "Expansion Pak is enabled, off without it."

static const patch_manager_value_t kigold_xpak_values[] = {
   {"auto", "Auto", 0, 0, 0}
};

static const patch_manager_value_t kigold_code_values[] = {
   {"enabled", "ON", 0, 0, 0}
};

/* libultra's data cache routines: the range ones in the boot code */
#define KIG_INVAL_DCACHE     0x80002CA0u
#define KIG_WRITEBACK_DCACHE 0x80004610u
#define KIG_JR_RA            0x03E00008u

/* The boot code's read of a long run of the cartridge: 80 KB at a time,
 * each waiting for a vertical blank first (the message it gets must be
 * a vertical blank's), so that the bus is not held for longer than a
 * picture. The emulated bus is not that slow: without the wait the
 * parts follow each other at once, each still a DMA waited for. */
#define KIG_READ             0x800007B4u

#define KIGOLD(v, V, values, wball) \
static const patch_manager_write_t kigold_##v##_cache_checks[] = { \
   {(wball) + 4, 0, 0x240A2000u},                    /* addiu $t2, $zero, 0x2000 */ \
   {(wball) + 16, 0, 0xBD010000u},                   /* cache 1, ($t0)           */ \
   {KIG_INVAL_DCACHE + 8, 0, 0x240B2000u},           /* addiu $t3, $zero, 0x2000 */ \
   {KIG_INVAL_DCACHE + 16, 0, 0x1020001Du},          /* beqz $at, (the whole)    */ \
   {KIG_WRITEBACK_DCACHE + 8, 0, 0x240B2000u}, \
   {KIG_WRITEBACK_DCACHE + 16, 0, 0x1020000Fu} \
}; \
static const patch_manager_write_t kigold_##v##_cache_writes[] = { \
   {(wball), KIG_JR_RA, 0x3C088000u},                /* lui $t0, 0x8000  */ \
   {KIG_INVAL_DCACHE, KIG_JR_RA, 0x18A0001Fu},       /* blez $a1, return */ \
   {KIG_WRITEBACK_DCACHE, KIG_JR_RA, 0x18A00011u}    /* blez $a1, return */ \
}; \
static const patch_manager_part_t kigold_##v##_cache_part = { \
   kigold_##v##_cache_checks, \
   kigold_##v##_cache_writes, \
   NULL, 0, 0, 0, 0, 0, 0, \
   COUNT(kigold_##v##_cache_checks), \
   COUNT(kigold_##v##_cache_writes) \
}; \
static const patch_manager_write_t kigold_##v##_read_checks[] = { \
   {KIG_READ, 0, 0x27BDFF88u},                       /* addiu $sp, -0x78 */ \
   {KIG_READ + 0x4C, 0, 0x3C178001u},                /* lui $s7, 0x8001  */ \
   {KIG_READ + 0x8C, 0, 0x3C140001u},                /* lui $s4, 1       */ \
   {KIG_READ + 0xC0, 0, 0x15E10012u},                /* bne $t7, $at, .. */ \
   {KIG_READ + 0xE8, 0, 0x0C000BC0u}                 /* jal osPiStartDma */ \
}; \
static const patch_manager_write_t kigold_##v##_read_writes[] = { \
   /* jal osRecvMesg, the wait for a vertical blank */ \
   {KIG_READ + 0xA0, 0x00000000u, 0x0C000C04u}, \
   /* lh $t7, ($t6), the message's type: a vertical blank's, 1 */ \
   {KIG_READ + 0xB4, 0x240F0001u, 0x85CF0000u} \
}; \
static const patch_manager_part_t kigold_##v##_read_part = { \
   kigold_##v##_read_checks, \
   kigold_##v##_read_writes, \
   NULL, 0, 0, 0, 0, 0, 0, \
   COUNT(kigold_##v##_read_checks), \
   COUNT(kigold_##v##_read_writes) \
}; \
static const patch_manager_write_t kigold_##v##_fps_checks[] = { \
   {KIG_##V##_CHECK1_AT, 0, 0x28410002u},            /* slti $at, $v0, 2 */ \
   {KIG_##V##_CHECK2_AT, 0, KIG_##V##_CHECK2_WORD},  /* beqz $at, ...    */ \
   {KIG_##V##_TICK,      0, 0x27BDFF90u}             /* addiu $sp, -0x70 */ \
}; \
static const patch_manager_write_t kigold_##v##_fps_writes[] = { \
   /* jal 0x80003910: the scheduler handing the vertical blank's message \
    * to a queue */ \
   {KIG_##V##_RETRACE_AT, JAL(KIG_RETRACE), 0x0C000E44u}, \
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
static const patch_manager_part_t kigold_##v##_fps_part = { \
   kigold_##v##_fps_checks, \
   kigold_##v##_fps_writes, \
   kig_fps_code_##v, \
   KIG_FPS_CODE, \
   KIG_FPS_STATE, \
   KIG_FPS_RATE, \
   KIG_FPS_IDLE, \
   COUNT(kig_fps_code_##v), \
   KIG_FPS_STATE_WORDS, \
   COUNT(kigold_##v##_fps_checks), \
   COUNT(kigold_##v##_fps_writes) \
}; \
static const patch_manager_write_t kigold_##v##_sprites_checks[] = { \
   /* (the decompression's third word: Expansion Pak Enhancements has \
    * its first two) */ \
   {KIG_##V##_DECODE + 8, 0, 0x00808025u},           /* move $s0, $a0    */ \
   {KIG_##V##_ROTATE, 0, 0x3C0E8005u},               /* lui $t6, 0x8005  */ \
   /* the page mapped at address 0 for the colours is 0x003A4000 */ \
   {KIG_##V##_COLOURS_AT, 0, 0x3C07003Au},           /* lui $a3, 0x003A  */ \
   {KIG_##V##_COLOURS_AT + 0x14, 0, 0x34E74000u}     /* ori $a3, 0x4000  */ \
}; \
static const patch_manager_write_t kigold_##v##_sprites_writes[] = { \
   /* the fighter whose turn it is given the spare sprite buffer */ \
   {KIG_##V##_ROTATE_AT, JAL(KIG_ROTATE), JAL(KIG_##V##_ROTATE)}, \
   /* and its sprite decompressed into it */ \
   {KIG_##V##_DECODE_AT, JAL(KIG_DECODE), JAL(KIG_##V##_DECODE)} \
}; \
static const patch_manager_part_t kigold_##v##_sprites_part = { \
   kigold_##v##_sprites_checks, \
   kigold_##v##_sprites_writes, \
   kig_sprites_code_##v, \
   KIG_SPRITES_CODE, \
   KIG_SPRITES_STATE, \
   0, \
   0, \
   COUNT(kig_sprites_code_##v), \
   KIG_SPRITES_STATE_WORDS, \
   COUNT(kigold_##v##_sprites_checks), \
   COUNT(kigold_##v##_sprites_writes) \
}; \
static const patch_manager_write_t kigold_##v##_audio_checks[] = { \
   {KIG_##V##_AUDIO, 0, 0x27BDFFC0u},                /* addiu $sp, -0x40 */ \
   /* the work's hand-over of the buffer before: jal osAiSetNextBuffer */ \
   {KIG_##V##_AUDIO + 0x3C, 0, JAL(KIG_##V##_AISET)}, \
   /* lw $a0, 4(...): the buffer the RSP is done with, for the call */ \
   {KIG_##V##_AUDIO_DONE_AT + 4, 0, KIG_##V##_AUDIO_DONE_SLOT} \
}; \
static const patch_manager_write_t kigold_##v##_audio_writes[] = { \
   /* the work at a vertical blank given no buffer before */ \
   {KIG_##V##_AUDIO_LAST_AT, 0x00002825u, KIG_##V##_AUDIO_LAST_WORD}, \
   /* the buffer handed over when the RSP is done with it */ \
   {KIG_##V##_AUDIO_DONE_AT, JAL(KIG_AUDIO_DONE), JAL(KIG_##V##_AUDIO_DONE)} \
}; \
static const patch_manager_part_t kigold_##v##_audio_part = { \
   kigold_##v##_audio_checks, \
   kigold_##v##_audio_writes, \
   kig_sprites_code_##v, \
   KIG_SPRITES_CODE, \
   0, \
   0, \
   0, \
   COUNT(kig_sprites_code_##v), \
   0, \
   COUNT(kigold_##v##_audio_checks), \
   COUNT(kigold_##v##_audio_writes) \
}; \
static const patch_manager_part_t *const kigold_##v##_audio_parts[] = { \
   &kigold_##v##_audio_part \
}; \
static const patch_manager_write_t kigold_##v##_inflate_checks[] = { \
   {KIG_##V##_INFLATE_CODES + 8, 0, 0x3C1E8000u},     /* lui $fp, 0x8000   */ \
   /* addiu $fp, $fp, the masks */ \
   {KIG_##V##_INFLATE_CODES + 12, 0, 0x27DE0000u | (KIG_##V##_INFLATE_MASKS & 0xFFFFu)}, \
   {KIG_##V##_INFLATE_CODES + 0x348, 0, 0x0C000C54u}  /* jal 0x80003150   */ \
}; \
static const patch_manager_write_t kigold_##v##_inflate_writes[] = { \
   /* the codes' first two words, addiu $sp, -0x60 and sw $fp, 0x38($sp): \
    * a jump to the faster one and its delay slot */ \
   {KIG_##V##_INFLATE_CODES, J(KIG_INFLATE_CODES), 0x27BDFFA0u}, \
   {KIG_##V##_INFLATE_CODES + 4, 0x00000000u, 0xAFBE0038u} \
}; \
static const patch_manager_part_t kigold_##v##_inflate_part = { \
   kigold_##v##_inflate_checks, \
   kigold_##v##_inflate_writes, \
   kig_inflate_code_##v, \
   KIG_INFLATE_CODE, \
   0, 0, 0, \
   COUNT(kig_inflate_code_##v), \
   0, \
   COUNT(kigold_##v##_inflate_checks), \
   COUNT(kigold_##v##_inflate_writes), \
   0 \
}; \
static const patch_manager_write_t kigold_##v##_xpak_checks[] = { \
   {KIG_##V##_DECODE + 8, 0, 0x00808025u},           /* move $s0, $a0     */ \
   {KIG_##V##_DECODE + 12, 0, 0x3C048005u},          /* lui $a0, 0x8005   */ \
   {KIG_##V##_INFLATE + 8, 0, 0xAC440000u},          /* sw $a0, ($v0)     */ \
   {KIG_##V##_INFLATE + 0x3C, 0, 0x0C000744u}        /* jal 0x80001D10    */ \
}; \
static const patch_manager_write_t kigold_##v##_xpak_writes[] = { \
   /* the decompression's first two words, addiu $sp, -0x30 and \
    * sw $s0, 0x28($sp): a jump to the sprites kept and its delay slot */ \
   {KIG_##V##_DECODE, J(KIG_XPAK_DECODE), 0x27BDFFD0u}, \
   {KIG_##V##_DECODE + 4, 0x00000000u, 0xAFB00028u}, \
   /* the inflater's: lui $v0, 0x8001 and addiu $v0, $v0, its variables */ \
   {KIG_##V##_INFLATE, J(KIG_XPAK_INFLATE), 0x3C028001u}, \
   {KIG_##V##_INFLATE + 4, 0x00000000u, \
      0x24420000u | ((KIG_##V##_INFLATE_VARS - 0x80010000u) & 0xFFFFu)} \
}; \
static const patch_manager_part_t kigold_##v##_xpak_part = { \
   kigold_##v##_xpak_checks, \
   kigold_##v##_xpak_writes, \
   kig_xpak_code_##v, \
   KIG_XPAK_CODE, \
   KIG_XPAK_STATE, \
   0, \
   0, \
   COUNT(kig_xpak_code_##v), \
   KIG_XPAK_STATE_WORDS, \
   COUNT(kigold_##v##_xpak_checks), \
   COUNT(kigold_##v##_xpak_writes), \
   0x200000u \
}; \
static const patch_manager_part_t *const kigold_##v##_xpak_parts[] = { \
   &kigold_##v##_xpak_part, &kigold_##v##_inflate_part \
}; \
static const patch_manager_part_t *const kigold_##v##_fps_parts[] = { \
   &kigold_##v##_fps_part, &kigold_##v##_sprites_part, &kigold_##v##_cache_part, \
   &kigold_##v##_inflate_part, &kigold_##v##_read_part \
}; \
static const patch_manager_part_t *const kigold_##v##_code_parts[] = { \
   &kigold_##v##_sprites_part, &kigold_##v##_cache_part, \
   &kigold_##v##_inflate_part, &kigold_##v##_read_part \
}; \
static const patch_manager_patch_t kigold_##v##_patches[] = { \
   { \
      "parallel-n64-patch-kigold-fps", \
      "FPS Unlock", \
      KIGOLD_FPS_INFO, \
      values, \
      NULL, \
      kigold_##v##_fps_parts, \
      3, \
      COUNT(kigold_##v##_fps_parts) \
   }, \
   { \
      "parallel-n64-patch-kigold-code", \
      "Code Optimizations", \
      KIGOLD_CODE_INFO, \
      kigold_code_values, \
      "enabled", \
      kigold_##v##_code_parts, \
      COUNT(kigold_code_values), \
      COUNT(kigold_##v##_code_parts) \
   }, \
   { \
      "parallel-n64-patch-kigold-audio", \
      "Reduce Audio Latency", \
      KIGOLD_AUDIO_INFO, \
      kigold_audio_values, \
      NULL, \
      kigold_##v##_audio_parts, \
      COUNT(kigold_audio_values), \
      COUNT(kigold_##v##_audio_parts) \
   }, \
   { \
      "parallel-n64-patch-kigold-xpak", \
      "Expansion Pak Enhancements", \
      KIGOLD_XPAK_INFO, \
      kigold_xpak_values, \
      "auto", \
      kigold_##v##_xpak_parts, \
      COUNT(kigold_xpak_values), \
      COUNT(kigold_##v##_xpak_parts) \
   } \
}

KIGOLD(r0, R0, kigold_fps_values, 0x80036DC0u);
KIGOLD(r1, R1, kigold_fps_values, 0x80036E20u);
KIGOLD(r2, R2, kigold_fps_values, 0x80036CA0u);
KIGOLD(eu, EU, kigold_fps_values_pal, 0x80036E10u);

/* ---- Super Mario 64: USA, Japan, Europe, Japan (Shindou), USA (LodgeNet)
 *
 * Graphics Enhancements. A model or a piece of a level can have versions
 * of less detail for farther away, or none at all past a distance: a
 * node of the scene's graph (geo_process_level_of_detail) draws what is
 * below it only while the distance to the camera, read from the matrix
 * it is drawn with, lies in the node's range. With the patch the distance
 * it reads is 0: every such node draws as it does for the camera right
 * beside it. A model is always its most detailed version (Mario's own
 * three among them) and the pieces of a level that the game leaves out
 * past a distance are drawn at any distance. Every range of the game has
 * 0 in it or is the far version of one that has: nothing goes from the
 * picture.
 *
 * One word: the negation of the distance becomes a 0. The checks are the
 * load of the distance before it and the word after, both the game's own
 * while its code is in memory, which it is from the start.
 *
 * The USA and Japan cartridges were built without optimisation, the
 * others with: hence two shapes of the same few words. */

/* the word made 0: negu $t1, $t0 (and move $t1, $zero) */
#define SM64_O0(v, V, at) \
static const patch_manager_write_t sm64_##v##_lod_checks[] = { \
   {(at) - 4, 0, 0x8728001Cu},          /* lh $t0, 0x1c($t9) */ \
   {(at) + 4, 0, 0xA7A9001Au}           /* sh $t1, 0x1a($sp) */ \
}; \
static const patch_manager_write_t sm64_##v##_lod_writes[] = { \
   {(at), 0x00004825u, 0x00084823u} \
}; \
static const patch_manager_write_t sm64_##v##_draw_checks[] = { \
   {SM64_##V##_SIBLINGS, 0, 0x27BDFFD0u},      /* addiu $sp, $sp, -48 */ \
   {SM64_##V##_SIBLINGS + 8, 0, 0xAFA40030u},  /* sw $a0, 48($sp) */ \
   {SM64_##V##_SIBLINGS + 0x280, 0, SM64_JR_RA}, \
   {SM64_##V##_OBJECT, 0, 0x27BDFF90u},        /* addiu $sp, $sp, -112 */ \
   {SM64_##V##_OBJECT + 8, 0, 0xAFA40070u},    /* sw $a0, 112($sp) */ \
   {SM64_##V##_OBJECT + 0x30C, 0, SM64_JR_RA}, \
   {SM64_##V##_IN_VIEW, 0, 0x27BDFFF0u},       /* addiu $sp, $sp, -16 */ \
   {SM64_##V##_IN_VIEW + 8, 0, 0x31CF0010u},   /* andi $t7, $t6, 0x10 */ \
   {SM64_##V##_IN_VIEW + 0x1DC, 0, SM64_JR_RA}, \
   {SM64_##V##_GEO_25, 0, 0x27BDFF80u},        /* geo_process_animated_part: addiu $sp, $sp, -128 */ \
   {SM64_##V##_GEO_25 + 8, 0, 0xAFA40080u},    /* sw $a0, 128($sp) */ \
   {SM64_##V##_GEO_25 + 0x4C0, 0, SM64_JR_RA}, \
   {SM64_##V##_APPEND, 0, 0x27BDFFE0u},        /* geo_append_display_list: addiu $sp, $sp, -32 */ \
   {SM64_##V##_APPEND + 8, 0, 0xAFA40020u},    /* sw $a0, 32($sp) */ \
   {SM64_##V##_APPEND + 0xF4, 0, SM64_JR_RA}, \
   {SM64_##V##_MASTER_SUB, 0, 0x27BDFFD0u},    /* geo_process_master_list_sub: addiu $sp, $sp, -48 */ \
   {SM64_##V##_MASTER_SUB + 8, 0, 0x31CF0008u},   /* andi $t7, $t6, 8 */ \
   {SM64_##V##_MASTER_SUB + 0x23C, 0, SM64_JR_RA}, \
   {SM64_##V##_ALLOC_DL, 0, 0x27BDFFF8u},      /* alloc_display_list: addiu $sp, $sp, -8 */ \
   {SM64_##V##_ALLOC_DL + 8, 0, 0x24840007u},  /* addiu $a0, $a0, 7 */ \
   {SM64_##V##_ALLOC_DL + 0x6C, 0, SM64_JR_RA} \
}; \
static const patch_manager_write_t sm64_##v##_draw_writes[] = { \
   {SM64_##V##_SIBLINGS + 4, J(SM64_DRAW_SIBLINGS), 0xAFBF001Cu},  /* sw $ra, 28($sp) */ \
   {SM64_##V##_OBJECT + 4, J(SM64_DRAW_OBJECT), 0xAFBF001Cu}, \
   {SM64_##V##_IN_VIEW + 4, J(SM64_DRAW_IN_VIEW), 0x848E0002u},    /* lh $t6, 2($a0) */ \
   {SM64_##V##_GEO_25 + 4, J(SM64_DRAW_ANIMATED), 0xAFBF001Cu},    /* sw $ra, 28($sp) */ \
   {SM64_##V##_APPEND + 4, J(SM64_DRAW_APPEND), 0xAFBF0014u},      /* sw $ra, 20($sp) */ \
   {SM64_##V##_MASTER_SUB + 4, J(SM64_DRAW_MASTER_SUB), 0x848E0002u}, \
   {SM64_##V##_ALLOC_DL + 4, J(SM64_DRAW_ALLOC), 0xAFA00004u}      /* sw $zero, 4($sp) */ \
}; \
static const patch_manager_part_t sm64_##v##_draw_part = { \
   sm64_##v##_draw_checks, \
   sm64_##v##_draw_writes, \
   sm64_draw_code_##v, \
   SM64_DRAW, \
   0, 0, 0, \
   COUNT(sm64_draw_code_##v), \
   0, \
   COUNT(sm64_##v##_draw_checks), \
   COUNT(sm64_##v##_draw_writes) \
}; \
static const patch_manager_write_t sm64_##v##_update_checks[] = { \
   {SM64_CUR_OBJ_UPDATE, 0, 0x27BDFFD0u},        /* addiu $sp, $sp, -48 */ \
   {SM64_CUR_OBJ_UPDATE + 8, 0, 0x3C0E8036u},    /* lui $t6, 0x8036 */ \
   {SM64_CUR_OBJ_UPDATE + 0x380, 0, SM64_JR_RA} \
}; \
static const patch_manager_write_t sm64_##v##_update_writes[] = { \
   {SM64_CUR_OBJ_UPDATE + 4, J(SM64_UPDATE_OBJ), 0xAFBF0014u}  /* sw $ra, 20($sp) */ \
}; \
static const patch_manager_part_t sm64_##v##_update_part = { \
   sm64_##v##_update_checks, \
   sm64_##v##_update_writes, \
   sm64_update_code_##v, \
   SM64_UPDATE, \
   0, 0, 0, \
   COUNT(sm64_update_code_##v), \
   0, \
   COUNT(sm64_##v##_update_checks), \
   COUNT(sm64_##v##_update_writes) \
}; \
static const patch_manager_part_t sm64_##v##_math_part = { \
   sm64_math_checks, \
   sm64_math_writes, \
   sm64_math_code, \
   SM64_MATH, \
   0, 0, 0, \
   COUNT(sm64_math_code), \
   0, \
   COUNT(sm64_math_checks), \
   COUNT(sm64_math_writes) \
};
#define SM64_O0_MATH(v) , &sm64_##v##_math_part, &sm64_##v##_draw_part, &sm64_##v##_update_part

/* the word made 0: negu $v1, $v1 (and move $v1, $zero) */

/* the word made 0: negu $v1, $v1 (and move $v1, $zero) */
#define SM64_O2(v, V, at) \
static const patch_manager_write_t sm64_##v##_lod_checks[] = { \
   {(at) - 4, 0, 0x8443001Cu},          /* lh $v1, 0x1c($v0) */ \
   {(at) + 4, 0, 0x0003C400u}           /* sll $t8, $v1, 16  */ \
}; \
static const patch_manager_write_t sm64_##v##_lod_writes[] = { \
   {(at), 0x00001825u, 0x00031823u} \
};
#define SM64_O2_MATH(v)

#define SM64_GFX_INFO \
   "Always draws models at their most detailed version and every piece " \
   "of a level however far away it is: nothing turns into a simpler " \
   "model or goes from the picture as the camera moves away."

static const patch_manager_value_t sm64_gfx_values[] = {
   {"enabled", "ON", 0, 0, 0}
};

/* Code Optimizations. The game writes back and invalidates the CPU's
 * data cache before the RSP and the DMA read or write memory: the whole
 * cache (osWritebackDCacheAll, 512 turns of a loop) and ranges of it
 * (osInvalDCache, osWritebackDCache), every frame. The emulated CPU has no
 * data cache and runs a cache instruction as nothing, so the loops do
 * nothing but take time: each now returns at its first word. Memory and
 * pictures are what they were. The libraries' code is the same in every
 * cartridge, at other addresses; the checks are its next words.
 *
 * And what a load unpacks (MIO0, decompress) goes through sm64/sm64_mio0.S,
 * which makes the same bytes in the same places with about half the
 * instructions: decompress's first word becomes a jump to it. */
#define SM64_CODE_INFO \
   "The game cleans the CPU's data cache many times a frame, which the " \
   "emulated console does not have, and unpacks what it loads with code " \
   "that does more work than it needs, as are some of its math routines. " \
   "With this on the cache routines return at once and the others run " \
   "with fewer instructions: less work for the emulated CPU, the same " \
   "pictures and data."

static const patch_manager_value_t sm64_code_values[] = {
   {"enabled", "ON", 0, 0, 0}
};

#define SM64_JR_RA 0x03E00008u

/* And in the USA and Japan cartridges, built without optimisation (math_util.c
 * at the same addresses in both), mtxf_copy, mtxf_mul, mtxf_scale_vec3f,
 * mtxf_to_mtx, mtxf_rotate_xyz_and_translate and mtxf_billboard go
 * through sm64/sm64_math.S: the same results with about half the
 * instructions or fewer. Each one's second word becomes a jump there; the
 * checks are its first and third words, the first lowering $sp (or, in
 * the last, which has no frame, shifting $a3 up) and the third run in the
 * jump's delay slot, and its jr $ra. geo_process_node_and_siblings,
 * geo_process_object, obj_is_in_view, geo_process_animated_part,
 * geo_append_display_list, geo_process_master_list_sub and
 * alloc_display_list go through sm64/sm64_draw.S the same way: the same
 * calls, writes and results, built for each cartridge as the two have
 * them at other addresses (sm64/sm64_versions.h). So does cur_obj_update,
 * through sm64/sm64_update.S. */
static const patch_manager_write_t sm64_math_checks[] = {
   {0x80378E68u, 0, 0x27BDFFF0u},       /* mtxf_copy: addiu $sp, $sp, -16 */
   {0x80378E70u, 0, 0x00A04025u},       /* move $t0, $a1 */
   {0x80378EACu, 0, SM64_JR_RA},
   {0x80379F60u, 0, 0x27BDFF78u},       /* mtxf_mul: addiu $sp, $sp, -136 */
   {0x80379F68u, 0, 0xAFA40088u},       /* sw $a0, 136($sp) */
   {0x8037A294u, 0, SM64_JR_RA},
   {0x8037A29Cu, 0, 0x27BDFFF8u},       /* mtxf_scale_vec3f: addiu $sp, $sp, -8 */
   {0x8037A2A4u, 0, 0x28E10004u},       /* slti $at, $a3, 4 */
   {0x8037A340u, 0, SM64_JR_RA},
   {0x8037A434u, 0, 0x27BDFFE8u},       /* mtxf_to_mtx: addiu $sp, $sp, -24 */
   {0x8037A43Cu, 0, 0x24880020u},       /* addiu $t0, $a0, 32 */
   {0x8037A4B0u, 0, SM64_JR_RA},
   {0x803795F0u, 0, 0x27BDFFE8u},       /* mtxf_rotate_xyz_and_translate: addiu $sp, $sp, -24 */
   {0x803795F8u, 0, 0x3C018038u},       /* lui $at, 0x8038 */
   {0x80379790u, 0, SM64_JR_RA},
   {0x80379798u, 0, 0x00073C00u},       /* mtxf_billboard: sll $a3, $a3, 16 */
   {0x803797A0u, 0, 0x30EEFFFFu},       /* andi $t6, $a3, 0xffff */
   {0x80379908u, 0, SM64_JR_RA}
};
static const patch_manager_write_t sm64_math_writes[] = {
   {0x80378E6Cu, J(SM64_MATH_COPY), 0x00803825u},   /* move $a3, $a0 */
   {0x80379F64u, J(SM64_MATH_MUL), 0xAFBF0034u},    /* sw $ra, 52($sp) */
   {0x8037A2A0u, J(SM64_MATH_SCALE), 0x00003825u},  /* move $a3, $zero */
   {0x8037A438u, J(SM64_MATH_TO_MTX), 0x00803825u}, /* move $a3, $a0 */
   {0x803795F4u, J(SM64_MATH_ROTATE_XYZ), 0x94CE0000u}, /* lhu $t6, 0($a2) */
   {0x8037979Cu, J(SM64_MATH_BILLBOARD), 0x00073C03u}   /* sra $a3, $a3, 16 */
};

/* Reduce Audio Latency. Each frame the audio thread makes the RSP's work
 * for one buffer of sound and hands the DAC the buffer of two frames ago
 * (create_next_audio_frame_task, "the sound that was generated two frames
 * ago"): one frame for the task to reach the RSP at a vertical blank, one
 * for the RSP to finish it. The emulated RSP runs a task as it is given,
 * so a buffer is made a frame after its task was, at the vertical blank
 * that starts it, and is there for the next frame's call: the patch hands
 * the DAC the buffer of the frame before. The buffers are three; the
 * index the game works out as (this one + 1) mod 3 becomes (this one + 2)
 * mod 3. The sound is the game's own and comes 16.5 ms sooner (a buffer at
 * 60 frames a second); as the game sizes each buffer by what the DAC still
 * has to play, the buffers' sizes come in another order. */
#define SM64_AUDIO_INFO \
   "The game hands its sound to the console's audio output two frames " \
   "after making it, as the console's RSP needed the time. The emulated " \
   "RSP does not, and with this on the sound is handed over one frame " \
   "after it is made: sound comes a frame (about 17 ms) sooner."

static const patch_manager_value_t sm64_audio_values[] = {
   {"enabled", "ON", 0, 0, 0}
};

/* Expansion Pak Enhancements. A level is loaded in segments, most of them
 * compressed in the cartridge; going into a level again decompresses the
 * same segments again. sm64/sm64_xpak.c keeps each decompressed segment
 * in the 4 MiB the Expansion Pak adds, which the game never uses, and
 * copies it where the game decompresses it again; the cartridge's read is
 * the game's own. With no Expansion Pak the part is out (Auto). */
#define SM64_XPAK_INFO \
   "Uses the Expansion Pak's memory, which the game leaves unused, where " \
   "it saves work without changing what the game does. Each part of a " \
   "level the game decompresses is kept there and copied back when the " \
   "level is loaded again: levels visited before load a little faster. " \
   "Auto: on when the Expansion Pak is enabled, off without it."

static const patch_manager_value_t sm64_xpak_values[] = {
   {"auto", "Auto", 0, 0, 0}
};

#define SM64(v, V, shape, at, wball, invd, wbd, aud, audword, audbefore, audnext, audnextword, dma0, dma1, dec0, dec1) \
shape(v, V, at) \
static const patch_manager_write_t sm64_##v##_xpak_checks[] = { \
   {SM64_##V##_DMA, 0, (dma0)},         /* dma_read's first two words */ \
   {SM64_##V##_DMA + 4, 0, (dma1)}, \
   /* decompress's second word and two later: Code Optimizations makes \
    * its first a jump */ \
   {SM64_##V##_DECOMPRESS + 4, 0, (dec1)}, \
   {SM64_##V##_DECOMPRESS_SUB, 0, 0x00AA4822u}, \
   {SM64_##V##_DECOMPRESS_RET, 0, SM64_JR_RA} \
}; \
static const patch_manager_write_t sm64_##v##_xpak_writes[] = { \
   {SM64_##V##_DMA_AT1, JAL(SM64_XPAK_DMA), JAL(SM64_##V##_DMA)}, \
   {SM64_##V##_DMA_AT2, JAL(SM64_XPAK_DMA), JAL(SM64_##V##_DMA)}, \
   {SM64_##V##_DECOMPRESS_AT1, JAL(SM64_XPAK_DECOMPRESS), JAL(SM64_##V##_DECOMPRESS)}, \
   {SM64_##V##_DECOMPRESS_AT2, JAL(SM64_XPAK_DECOMPRESS), JAL(SM64_##V##_DECOMPRESS)} \
}; \
static const patch_manager_part_t sm64_##v##_xpak_part = { \
   sm64_##v##_xpak_checks, \
   sm64_##v##_xpak_writes, \
   sm64_xpak_code_##v, \
   SM64_XPAK_CODE, \
   SM64_XPAK_STATE, \
   0, \
   0, \
   COUNT(sm64_xpak_code_##v), \
   SM64_XPAK_STATE_WORDS, \
   COUNT(sm64_##v##_xpak_checks), \
   COUNT(sm64_##v##_xpak_writes), \
   0x200000u \
}; \
static const patch_manager_part_t *const sm64_##v##_xpak_parts[] = { \
   &sm64_##v##_xpak_part \
}; \
static const patch_manager_write_t sm64_##v##_audio_checks[] = { \
   {(aud) - 4, 0, (audbefore)}, \
   {(aud) + (audnext), 0, (audnextword)}   /* the div by 3 */ \
}; \
static const patch_manager_write_t sm64_##v##_audio_writes[] = { \
   {(aud), (audword) + 1, (audword)}       /* addiu ..., 1 -> 2 */ \
}; \
static const patch_manager_part_t sm64_##v##_audio_part = { \
   sm64_##v##_audio_checks, \
   sm64_##v##_audio_writes, \
   NULL, 0, 0, 0, 0, 0, 0, \
   COUNT(sm64_##v##_audio_checks), \
   COUNT(sm64_##v##_audio_writes) \
}; \
static const patch_manager_part_t *const sm64_##v##_audio_parts[] = { \
   &sm64_##v##_audio_part \
}; \
static const patch_manager_part_t sm64_##v##_lod_part = { \
   sm64_##v##_lod_checks, \
   sm64_##v##_lod_writes, \
   NULL, 0, 0, 0, 0, 0, 0, \
   COUNT(sm64_##v##_lod_checks), \
   COUNT(sm64_##v##_lod_writes) \
}; \
static const patch_manager_write_t sm64_##v##_cache_checks[] = { \
   {(wball) + 4, 0, 0x240A2000u},     /* addiu $t2, $zero, 0x2000 */ \
   {(wball) + 16, 0, 0xBD010000u},    /* cache 1, ($t0)           */ \
   {(invd) + 8, 0, 0x240B2000u},      /* addiu $t3, $zero, 0x2000 */ \
   {(invd) + 16, 0, 0x1020001Du},     /* beqz $at, (the whole)    */ \
   {(wbd) + 8, 0, 0x240B2000u}, \
   {(wbd) + 16, 0, 0x1020000Fu} \
}; \
static const patch_manager_write_t sm64_##v##_cache_writes[] = { \
   {(wball), SM64_JR_RA, 0x3C088000u}, /* lui $t0, 0x8000  */ \
   {(invd), SM64_JR_RA, 0x18A0001Fu},  /* blez $a1, return */ \
   {(wbd), SM64_JR_RA, 0x18A00011u}    /* blez $a1, return */ \
}; \
static const patch_manager_part_t sm64_##v##_cache_part = { \
   sm64_##v##_cache_checks, \
   sm64_##v##_cache_writes, \
   NULL, 0, 0, 0, 0, 0, 0, \
   COUNT(sm64_##v##_cache_checks), \
   COUNT(sm64_##v##_cache_writes) \
}; \
static const patch_manager_part_t *const sm64_##v##_gfx_parts[] = { \
   &sm64_##v##_lod_part \
}; \
static const patch_manager_write_t sm64_##v##_mio0_checks[] = { \
   {SM64_##V##_DECOMPRESS + 4, 0, (dec1)}, \
   {SM64_##V##_DECOMPRESS_SUB, 0, 0x00AA4822u},  /* sub $t1, $a1, $t2 */ \
   {SM64_##V##_DECOMPRESS_RET, 0, SM64_JR_RA} \
}; \
static const patch_manager_write_t sm64_##v##_mio0_writes[] = { \
   /* the word after, in the jump's delay slot, is a load from the \
    * header, which sm64_mio0.S makes again */ \
   {SM64_##V##_DECOMPRESS, J(SM64_MIO0), (dec0)} \
}; \
static const patch_manager_part_t sm64_##v##_mio0_part = { \
   sm64_##v##_mio0_checks, \
   sm64_##v##_mio0_writes, \
   sm64_mio0_code, \
   SM64_MIO0, \
   0, 0, 0, \
   COUNT(sm64_mio0_code), \
   0, \
   COUNT(sm64_##v##_mio0_checks), \
   COUNT(sm64_##v##_mio0_writes) \
}; \
static const patch_manager_part_t *const sm64_##v##_code_parts[] = { \
   &sm64_##v##_cache_part, &sm64_##v##_mio0_part shape##_MATH(v) \
}; \
static const patch_manager_patch_t sm64_##v##_patches[] = { \
   { \
      "parallel-n64-patch-sm64-gfx", \
      "Graphics Enhancements", \
      SM64_GFX_INFO, \
      sm64_gfx_values, \
      NULL, \
      sm64_##v##_gfx_parts, \
      COUNT(sm64_gfx_values), \
      COUNT(sm64_##v##_gfx_parts) \
   }, \
   { \
      "parallel-n64-patch-sm64-code", \
      "Code Optimizations", \
      SM64_CODE_INFO, \
      sm64_code_values, \
      "enabled", \
      sm64_##v##_code_parts, \
      COUNT(sm64_code_values), \
      COUNT(sm64_##v##_code_parts) \
   }, \
   { \
      "parallel-n64-patch-sm64-audio", \
      "Reduce Audio Latency", \
      SM64_AUDIO_INFO, \
      sm64_audio_values, \
      NULL, \
      sm64_##v##_audio_parts, \
      COUNT(sm64_audio_values), \
      COUNT(sm64_##v##_audio_parts) \
   }, \
   { \
      "parallel-n64-patch-sm64-xpak", \
      "Expansion Pak Enhancements", \
      SM64_XPAK_INFO, \
      sm64_xpak_values, \
      "auto", \
      sm64_##v##_xpak_parts, \
      COUNT(sm64_xpak_values), \
      COUNT(sm64_##v##_xpak_parts) \
   } \
};

/* the audio word: addiu $t4, $t8, 1 after sw $t4, ($v1) (USA, Japan,
 * LodgeNet); addiu $t9, $t7, 1 after mfhi $t7 (Europe); addiu $t3, $t9, 1
 * after mfhi $t9 (Shindou) */
SM64(us, US, SM64_O0, 0x8027BE20u, 0x80322F40u, 0x803243B0u, 0x80325D20u,
      0x8031E828u, 0x270C0001u, 0xAC6C0000u, 4, 0x0182001Au,
      0x27BDFFD0u, 0xAFBF0024u, 0x8C980004u, 0x8C870008u)
SM64(jp, JP, SM64_O0, 0x8027B870u, 0x80322010u, 0x80323480u, 0x80324DF0u,
      0x8031D994u, 0x270C0001u, 0xAC6C0000u, 4, 0x0182001Au,
      0x27BDFFD0u, 0xAFBF0024u, 0x8C980004u, 0x8C870008u)
SM64(eu, EU, SM64_O2, 0x8026C180u, 0x802EF610u, 0x802F1120u, 0x802F41F0u,
      0x802ED88Cu, 0x25F90001u, 0x00007810u, 8, 0x0324001Au,
      0x27BDFFB8u, 0xAFB00028u, 0x8C870008u, 0x8C99000Cu)
SM64(sh, SH, SM64_O2, 0x802746BCu, 0x80301390u, 0x80303690u, 0x80306740u,
      0x802F5B64u, 0x272B0001u, 0x0000C810u, 8, 0x0163001Au,
      0x27BDFFB8u, 0xAFB00028u, 0x8C870008u, 0x8C99000Cu)
SM64(ln, LN, SM64_O2, 0x8026FF34u, 0x802F71E0u, 0x802F8750u, 0x802FA0C0u,
      0x802F2B08u, 0x270C0001u, 0xAC6C0000u, 4, 0x0182001Au,
      0x27BDFFB8u, 0xAFB00028u, 0x8C870008u, 0x8C99000Cu)

/* ---------------------------------------------------------------------- */

/* (the main thread's stack from its foot to where the game is seen to
 * use it: no build's code has lain outside that) */
#define KIGOLD_MEMORY_END 0x8000B000u

static const patch_manager_game_t patch_manager_games[] = {
   {KIG_R0_CRC1, KIG_R0_CRC2, "Killer Instinct Gold (USA) (v1.0)",
      kigold_r0_patches, COUNT(kigold_r0_patches),
      KIG_FPS_STATE, KIGOLD_MEMORY_END, PATCH_MANAGER_GAME_RDP_FENCE},
   {KIG_R1_CRC1, KIG_R1_CRC2, "Killer Instinct Gold (USA) (v1.1)",
      kigold_r1_patches, COUNT(kigold_r1_patches),
      KIG_FPS_STATE, KIGOLD_MEMORY_END, PATCH_MANAGER_GAME_RDP_FENCE},
   {KIG_R2_CRC1, KIG_R2_CRC2, "Killer Instinct Gold (USA) (v1.2)",
      kigold_r2_patches, COUNT(kigold_r2_patches),
      KIG_FPS_STATE, KIGOLD_MEMORY_END, PATCH_MANAGER_GAME_RDP_FENCE},
   {KIG_EU_CRC1, KIG_EU_CRC2, "Killer Instinct Gold (Europe)",
      kigold_eu_patches, COUNT(kigold_eu_patches),
      KIG_FPS_STATE, KIGOLD_MEMORY_END, PATCH_MANAGER_GAME_RDP_FENCE},
   {0x635A2BFFu, 0x8B022326u, "Super Mario 64 (USA)",
      sm64_us_patches, COUNT(sm64_us_patches), 0, 0, 0},
   {0x4EAA3D0Eu, 0x74757C24u, "Super Mario 64 (Japan)",
      sm64_jp_patches, COUNT(sm64_jp_patches), 0, 0, 0},
   {0xA03CF036u, 0xBCC1C5D2u, "Super Mario 64 (Europe)",
      sm64_eu_patches, COUNT(sm64_eu_patches), 0, 0, 0},
   {0xD6FBA4A8u, 0x6326AA2Cu, "Super Mario 64 (Japan) (Shindou Edition)",
      sm64_sh_patches, COUNT(sm64_sh_patches), 0, 0, 0},
   {0x81300A19u, 0xFFA52CB7u, "Super Mario 64 (USA) (LodgeNet)",
      sm64_ln_patches, COUNT(sm64_ln_patches), 0, 0, 0}
};

#define PATCH_MANAGER_MAX_PATCHES 8
#define PATCH_MANAGER_MAX_PARTS   16

static const patch_manager_game_t *pm_game;
/* For each patch of the game 1 + the value it is set to, 0 for off */
static unsigned pm_selected[PATCH_MANAGER_MAX_PATCHES];
/* The game's parts, each once however many patches it is of, and whether
 * each is in the game's memory, as the last frame found it: what a patch
 * asks of the console counts only while its first part is */
static const patch_manager_part_t *pm_parts[PATCH_MANAGER_MAX_PARTS];
static unsigned char pm_part_in[PATCH_MANAGER_MAX_PARTS];
static unsigned pm_num_parts;

const patch_manager_game_t *patch_manager_find(uint32_t crc1, uint32_t crc2)
{
   unsigned i;

   for (i = 0; i < COUNT(patch_manager_games); i++)
      if (patch_manager_games[i].pmg_crc1 == crc1
            && patch_manager_games[i].pmg_crc2 == crc2)
         return &patch_manager_games[i];
   return NULL;
}

static unsigned pm_num_patches(void)
{
   if (!pm_game)
      return 0;
   return pm_game->pmg_num_patches < PATCH_MANAGER_MAX_PATCHES
      ? pm_game->pmg_num_patches : PATCH_MANAGER_MAX_PATCHES;
}

/* Which of pm_parts a part is: pm_num_parts for none */
static unsigned pm_part_index(const patch_manager_part_t *part)
{
   unsigned i;

   for (i = 0; i < pm_num_parts; i++)
      if (pm_parts[i] == part)
         break;
   return i;
}

void patch_manager_set_game(const patch_manager_game_t *game)
{
   unsigned i, j;

   pm_game      = game;
   pm_num_parts = 0;
   memset(pm_selected, 0, sizeof(pm_selected));
   memset(pm_part_in, 0, sizeof(pm_part_in));
   for (i = 0; i < pm_num_patches(); i++)
      for (j = 0; j < game->pmg_patches[i].pmp_num_parts; j++)
      {
         const patch_manager_part_t *part = game->pmg_patches[i].pmp_parts[j];
         if (pm_part_index(part) == pm_num_parts
               && pm_num_parts < PATCH_MANAGER_MAX_PARTS)
            pm_parts[pm_num_parts++] = part;
      }
}

const patch_manager_game_t *patch_manager_game(void)
{
   return pm_game;
}

void patch_manager_select(unsigned patch, const char *value)
{
   const patch_manager_patch_t *p;
   unsigned i;

   if (patch >= pm_num_patches())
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

/* The setting of a patch whose first part is in */
static const patch_manager_value_t *pm_value_in(unsigned patch)
{
   const patch_manager_patch_t *p = &pm_game->pmg_patches[patch];
   unsigned part;

   if (!p->pmp_num_parts)
      return NULL;
   part = pm_part_index(p->pmp_parts[0]);
   return part < pm_num_parts && pm_part_in[part] ? pm_value(patch) : NULL;
}

unsigned patch_manager_rate(void)
{
   unsigned i;
   unsigned rate = 60;

   for (i = 0; i < pm_num_patches(); i++)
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

   for (i = 0; i < pm_num_patches(); i++)
   {
      const patch_manager_value_t *v = pm_value_in(i);
      if (v && v->pmv_cpu_percent > percent)
         percent = v->pmv_cpu_percent;
   }
   return percent;
}

/* Is any patch the part is of on, and what does the patch it is the
 * first part of set its code to (0 with that patch off) */
static int pm_part_wanted(const patch_manager_part_t *part, size_t words,
      uint32_t *param)
{
   unsigned i, j;
   int wanted = 0;

   *param = 0;
   for (i = 0; i < pm_num_patches(); i++)
   {
      const patch_manager_patch_t *p = &pm_game->pmg_patches[i];
      const patch_manager_value_t *v = pm_value(i);

      /* A patch whose first part needs more memory than there is wants
       * none of its parts: its others go with it */
      if (!v || (p->pmp_num_parts && words < p->pmp_parts[0]->pmt_min_words))
         continue;
      for (j = 0; j < p->pmp_num_parts; j++)
         if (p->pmp_parts[j] == part)
         {
            wanted = 1;
            if (j == 0)
               *param = v->pmv_param;
         }
   }
   return wanted;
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

/* Is the code the part is for the one in memory */
static int pm_checks_hold(const uint32_t *ram, size_t words,
      const patch_manager_part_t *p)
{
   unsigned i;

   if (words < p->pmt_min_words)
      return 0;

   for (i = 0; i < p->pmt_num_checks; i++)
      if (pm_read(ram, words, p->pmt_checks[i].pmw_address) != p->pmt_checks[i].pmw_original)
         return 0;
   return 1;
}

/* Does every write of the part find the word it replaces (on 0) or the
 * word it puts there (on 1)? */
static int pm_writes_are(const uint32_t *ram, size_t words,
      const patch_manager_part_t *p, int on)
{
   unsigned i;

   for (i = 0; i < p->pmt_num_writes; i++)
      if (pm_read(ram, words, p->pmt_writes[i].pmw_address)
            != (on ? p->pmt_writes[i].pmw_value : p->pmt_writes[i].pmw_original))
         return 0;
   return 1;
}

/* Is every word the part replaces the game's or the part's, some of
 * each? What is left when another build's jumps were given back and one
 * of them was this build's too. */
static int pm_writes_are_mixed(const uint32_t *ram, size_t words,
      const patch_manager_part_t *p)
{
   unsigned i;
   unsigned on = 0;

   for (i = 0; i < p->pmt_num_writes; i++)
   {
      uint32_t word = pm_read(ram, words, p->pmt_writes[i].pmw_address);

      if (word == p->pmt_writes[i].pmw_value)
         on++;
      else if (word != p->pmt_writes[i].pmw_original)
         return 0;
   }
   return on != 0 && on != p->pmt_num_writes;
}

static void pm_write_all(uint32_t *ram, size_t words,
      const patch_manager_part_t *p, int on,
      void (*code_written)(uint32_t address, uint32_t words))
{
   unsigned i;

   for (i = 0; i < p->pmt_num_writes; i++)
   {
      pm_write(ram, words, p->pmt_writes[i].pmw_address,
            on ? p->pmt_writes[i].pmw_value : p->pmt_writes[i].pmw_original);
      code_written(p->pmt_writes[i].pmw_address, 1);
   }
}

/* The part's code where it is not there yet - another part's going in may
 * have put it there - and its setting. Nonzero where code was written */
static int pm_code(uint32_t *ram, size_t words, const patch_manager_part_t *p,
      uint32_t param)
{
   unsigned j;
   int written = 0;

   for (j = 0; j < p->pmt_code_words; j++)
      if (pm_read(ram, words, p->pmt_code_address + 4 * j) != p->pmt_code[j])
      {
         pm_write(ram, words, p->pmt_code_address + 4 * j, p->pmt_code[j]);
         written = 1;
      }
   if (p->pmt_param_address && pm_read(ram, words, p->pmt_param_address) != param)
      pm_write(ram, words, p->pmt_param_address, param);
   return written;
}

/* Is this word a jump into the memory the game's patches lie in */
static int pm_jumps_into_patch(uint32_t word)
{
   uint32_t target = 0x80000000u | ((word & 0x03FFFFFFu) << 2);

   return (word >> 26 == 2 || word >> 26 == 3)
      && target >= pm_game->pmg_memory_start && target < pm_game->pmg_memory_end;
}

int patch_manager_frame(uint32_t *ram, size_t words,
      void (*code_written)(uint32_t address, uint32_t words))
{
   unsigned i, j;
   int changed = 0;

   if (!pm_game || !ram)
      return 0;
   /* What another build of this left, as a savestate of its making has
    * it: its jumps into code that is not there, back to the game's words */
   for (i = 0; i < pm_num_parts; i++)
   {
      const patch_manager_part_t *p = pm_parts[i];

      if (!pm_checks_hold(ram, words, p))
         continue;
      for (j = 0; j < p->pmt_num_writes; j++)
      {
         uint32_t word = pm_read(ram, words, p->pmt_writes[j].pmw_address);

         if (word != p->pmt_writes[j].pmw_value
               && word != p->pmt_writes[j].pmw_original
               && pm_jumps_into_patch(word))
         {
            pm_write(ram, words, p->pmt_writes[j].pmw_address,
                  p->pmt_writes[j].pmw_original);
            code_written(p->pmt_writes[j].pmw_address, 1);
         }
      }
   }
   for (i = 0; i < pm_num_parts; i++)
   {
      const patch_manager_part_t *p = pm_parts[i];
      uint32_t param;
      int wanted       = pm_part_wanted(p, words, &param);
      unsigned char in = 0;

      if (pm_checks_hold(ram, words, p))
      {
         /* some of its words in, some not: all out first */
         if (pm_writes_are_mixed(ram, words, p))
            pm_write_all(ram, words, p, 0, code_written);
         if (!wanted)
         {
            /* Off: the game's own words back, once the code has undone
             * what it does between two frames. The code stays, for the
             * processor may be in it; nothing of this part calls it again */
            if (p->pmt_num_writes && pm_writes_are(ram, words, p, 1))
            {
               if (!p->pmt_idle_address)
                  pm_write_all(ram, words, p, 0, code_written);
               else if (pm_read(ram, words, p->pmt_param_address) != 0)
               {
                  pm_write(ram, words, p->pmt_idle_address, 0);
                  pm_write(ram, words, p->pmt_param_address, 0);
               }
               else if (pm_read(ram, words, p->pmt_idle_address) == 1)
                  pm_write_all(ram, words, p, 0, code_written);
            }
         }
         else if (pm_writes_are(ram, words, p, 0))
         {
            /* The game as it loads: what the part keeps cleared, the code,
             * then the way into it */
            for (j = 0; j < p->pmt_state_words; j++)
               pm_write(ram, words, p->pmt_state_address + 4 * j, 0);
            if (pm_code(ram, words, p, param))
               code_written(p->pmt_code_address, p->pmt_code_words);
            pm_write_all(ram, words, p, 1, code_written);
            in = 1;
         }
         else if (pm_writes_are(ram, words, p, 1))
         {
            /* On already, as in a savestate: this setting, and the code
             * again where the game wrote over it */
            if (pm_code(ram, words, p, param))
               code_written(p->pmt_code_address, p->pmt_code_words);
            in = 1;
         }
      }
      if (in != pm_part_in[i])
      {
         pm_part_in[i] = in;
         changed       = 1;
      }
   }
   return changed;
}
