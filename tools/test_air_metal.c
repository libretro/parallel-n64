/* Whether Apple's Metal takes the shaders spv_air.c and air_writer.c make:
 * every library tools/test_air_shaders.c left in a folder (on any machine) is
 * given to this Mac's device, its function asked for and, of a fragment
 * function, no more than that: pipeline states are made of them in
 * tools/ci/metal_renderers.py. Says of each one refused what Metal says.
 *
 *   test_air_metal <folder>
 *
 * 77 where there is no Metal device. For a Mac. C89. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <objc/message.h>
#include <objc/runtime.h>

extern id MTLCreateSystemDefaultDevice(void);
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

#define SEND(ret, params) ((ret (*) params)objc_msgSend)
#define SEL_OF(name) sel_registerName(name)

static id send(id o, const char *name) { return SEND(id, (id, SEL))(o, SEL_OF(name)); }

static int take(id dev, const char *path)
{
   id data, lib, fn, error = NULL;
   void *bytes;
   long size;
   FILE *f = fopen(path, "rb");
   if (!f)
      return 0;
   fseek(f, 0, SEEK_END);
   size = ftell(f);
   fseek(f, 0, SEEK_SET);
   bytes = malloc((size_t)size + 1);
   if (!bytes || fread(bytes, 1, (size_t)size, f) != (size_t)size)
      size = 0;
   fclose(f);
   data = dispatch_data_create(bytes, (size_t)size, NULL, NULL);
   lib  = SEND(id, (id, SEL, id, id*))(dev, SEL_OF("newLibraryWithData:error:"), data, &error);
   free(bytes);
   if (!lib)
   {
      printf("FAIL %s: %s\n", path, error ? (const char*)send(send(error, "localizedDescription"), "UTF8String") : "no reason given");
      return 0;
   }
   fn = SEND(id, (id, SEL, id))(lib, SEL_OF("newFunctionWithName:"),
         SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), SEL_OF("stringWithUTF8String:"), "main0"));
   if (!fn)
      printf("FAIL %s: it has no function\n", path);
   return fn != NULL;
}

int main(int argc, char **argv)
{
   id dev = MTLCreateSystemDefaultDevice();
   DIR *d;
   struct dirent *e;
   char path[1200];
   unsigned good = 0, all = 0;
   if (!dev)
   {
      printf("there is no Metal device\n");
      return 77;
   }
   if (argc < 2 || !(d = opendir(argv[1])))
   {
      printf("usage: %s <folder of libraries>\n", argv[0]);
      return 2;
   }
   while ((e = readdir(d)) != NULL)
   {
      const size_t n = strlen(e->d_name);
      id pool;
      if (n < 9 || strcmp(e->d_name + n - 9, ".metallib"))   /* (not an iPhone's) */
         continue;
      sprintf(path, "%.900s/%.250s", argv[1], e->d_name);
      pool = send((id)objc_getClass("NSAutoreleasePool"), "new");
      good += take(dev, path) ? 1u : 0u;
      all++;
      send(pool, "drain");
   }
   closedir(d);
   printf("%u of %u libraries taken\n", good, all);
   return good == all && all ? 0 : 1;
}
