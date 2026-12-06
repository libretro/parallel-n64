#ifndef PATCH_MANAGER_H__
#define PATCH_MANAGER_H__

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Built-in enhancement patches for single games, each a core option in the
 * Patch Manager category, which is there while such a game is loaded.
 *
 * A patch is words written into the game's memory. Nothing of it is kept
 * outside the emulated machine: every frame the memory is read and brought
 * to what the option says, so a reset, a savestate from another setting
 * and the option changed while the game runs are all the same case. */

/* One word of the game's memory. As a write it is replaced by value, each
 * write standing alone: the processor may be anywhere when it is made. As
 * a check (value 0) it only has to be the game's own. */
typedef struct patch_manager_write
{
   uint32_t pmw_address;
   uint32_t pmw_value;
   uint32_t pmw_original;
} patch_manager_write_t;

/* A setting of a patch's option */
typedef struct patch_manager_value
{
   const char *pmv_value;
   const char *pmv_label;
   /* The word the patch's code reads its setting from */
   uint32_t pmv_param;
   /* Vertical blanks the console runs at for each 60 of its own, 0 for
    * its own */
   unsigned pmv_rate;
   /* The CPU's time in a vertical blank of the console's own, percent,
    * 0 for the console's */
   unsigned pmv_cpu_percent;
} patch_manager_value_t;

typedef struct patch_manager_patch
{
   /* The option: key, name, description */
   const char *pmp_key;
   const char *pmp_label;
   const char *pmp_info;
   const patch_manager_value_t *pmp_values;
   /* Words that are the game's own while the code the patch is for is in
    * memory: a game that loads its code as it goes has other things there
    * at other times, and the patch is in only while these are */
   const patch_manager_write_t *pmp_checks;
   const patch_manager_write_t *pmp_writes;
   /* Code of the patch's own, kept in memory the game leaves alone, with
    * the memory before it for what the code keeps: cleared as the patch
    * goes in. The setting's word is in it. */
   const uint32_t *pmp_code;
   uint32_t pmp_code_address;
   uint32_t pmp_state_address;
   uint32_t pmp_param_address;
   /* Where the code says it has undone what it does between two of the
    * game's frames, 0 for a patch that has nothing to undo. Such a patch
    * goes off in two steps: the setting's word is cleared, and the words
    * that lead into the code are taken back once the code has put a 1
    * here. */
   uint32_t pmp_idle_address;
   unsigned pmp_code_words;
   unsigned pmp_state_words;
   unsigned pmp_num_values;
   unsigned pmp_num_checks;
   unsigned pmp_num_writes;
} patch_manager_patch_t;

typedef struct patch_manager_game
{
   /* The cartridge header's two check words */
   uint32_t pmg_crc1;
   uint32_t pmg_crc2;
   const char *pmg_name;
   const patch_manager_patch_t *pmg_patches;
   unsigned pmg_num_patches;
} patch_manager_game_t;

/* The patches of the cartridge with these check words, NULL for none */
const patch_manager_game_t *patch_manager_find(uint32_t crc1, uint32_t crc2);

/* The loaded game, NULL for none, with every patch off */
void patch_manager_set_game(const patch_manager_game_t *game);
const patch_manager_game_t *patch_manager_game(void);

/* Patch number patch of the loaded game set to the option value given:
 * off for NULL or a value it has none for */
void patch_manager_select(unsigned patch, const char *value);

/* Vertical blanks for each 60 of the console's own that the patches
 * turned on and in the game's memory run it at: 60 for its own */
unsigned patch_manager_rate(void);

/* The CPU's time in a vertical blank of the console's own that they
 * need, percent: 100 for the console's */
unsigned patch_manager_cpu_percent(void);

/* Brings the game's memory to the patches turned on. ram is the console's
 * memory as words in the host's order, words of them; code_written is told
 * of each run of words changed that the processor may have read as code.
 * Nonzero where a patch went in or out, which changes what the rate and
 * the CPU's time above give */
int patch_manager_frame(uint32_t *ram, size_t words,
      void (*code_written)(uint32_t address, uint32_t words));

#ifdef __cplusplus
}
#endif

#endif
