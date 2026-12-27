/* Where a point sampled texture rectangle starts on a GPU
 * (Graphics/RDP/rdp_texrect.h): the texel the RDP takes for each of its pixels
 * is that of the first of the GPU's there, at any step, start and scale. C89. */
#include <math.h>
#include <stdio.h>

#include "../Graphics/RDP/rdp_texrect.h"

int main(void)
{
   /* 1/1024 of a texel, as the RDP has them */
   static const int steps[] = { 1024, 512, 256, 768, 896, 1023, 1025, 700, 341, 1536, 1280, 2048, 2560, 3072, 4096, 5000, 1, 0 };
   unsigned long wrong = 0, all = 0;
   int n, start, scale, x, down;

   for (n = 0; steps[n]; n++)
      for (down = 0; down < 2; down++)
         for (start = 0; start < 64; start++)
            for (scale = 1; scale <= 8; scale++)
            {
               const int   step = down ? -steps[n] : steps[n];
               const long  c    = 400L * 1024 + start * 32;
               const float from = rdp_texrect_start(c / 1024.0f, step / 1024.0f, (float)scale);
               for (x = 0; x < 64; x++)
               {
                  const double gpu = from + (x + 0.5 / scale) * (step / 1024.0);
                  all++;
                  if ((long)floor(gpu) != (c + (long)x * step) >> 10)
                  {
                     if (!wrong++)
                        printf("step %d/1024, start %d/32, scale %d, pixel %d: %f\n", step, start, scale, x, gpu);
                  }
               }
            }
   printf("rdp texrect: %lu wrong of %lu\n", wrong, all);
   return wrong != 0;
}
