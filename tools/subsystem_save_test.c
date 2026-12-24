/* subsystem_save_test -- a cartridge loaded through a subsystem keeps its
 * save.
 *
 *   subsystem_save_test <core>
 *
 * With a 64DD disk or a Transfer Pak game beside it, a frontend writes and
 * loads only the saves the subsystem's slots declare, so every "Cartridge"
 * slot has to declare the save RAM a cartridge loaded alone gets.
 *
 * Exit status 0 on pass. */
#include <stdio.h>
#include <string.h>

#include <libretro.h>

#ifdef _WIN32
#include <windows.h>
static void *lib_open(const char *p) { return (void*)LoadLibraryA(p); }
static void *lib_sym(void *h, const char *n) { return (void*)GetProcAddress((HMODULE)h, n); }
#else
#include <dlfcn.h>
static void *lib_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(void *h, const char *n) { return dlsym(h, n); }
#endif

static const struct retro_subsystem_info *subsystems;

static bool environ_cb(unsigned cmd, void *data)
{
   if (cmd != RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO)
      return false;
   subsystems = (const struct retro_subsystem_info*)data;
   return true;
}

static int saves(const struct retro_subsystem_rom_info *rom)
{
   unsigned i;
   for (i = 0; i < rom->num_memory; i++)
      if (     rom->memory[i].type == RETRO_MEMORY_SAVE_RAM
            && !strcmp(rom->memory[i].extension, "srm"))
         return 1;
   return 0;
}

int main(int argc, char **argv)
{
   void (*set_environment)(retro_environment_t);
   unsigned i, carts = 0, failures = 0;
   void *core = argc == 2 ? lib_open(argv[1]) : NULL;

   if (!core)
   {
      fprintf(stderr, "usage: %s <core>\n", argv[0]);
      return 2;
   }
   *(void**)&set_environment = lib_sym(core, "retro_set_environment");
   if (!set_environment)
      return 2;
   set_environment(environ_cb);

   for (; subsystems && subsystems->ident; subsystems++)
      for (i = 0; i < subsystems->num_roms; i++)
      {
         if (strcmp(subsystems->roms[i].desc, "Cartridge"))
            continue;
         carts++;
         if (saves(&subsystems->roms[i]))
            continue;
         printf("FAIL: %s: the cartridge's save is not kept\n", subsystems->ident);
         failures++;
      }

   if (!carts)
   {
      printf("FAIL: no subsystem takes a cartridge\n");
      return 1;
   }
   if (failures)
      return 1;
   printf("subsystem_save_test: all %u checks passed\n", carts);
   return 0;
}
