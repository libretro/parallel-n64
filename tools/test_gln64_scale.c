/* test_gln64_scale -- glN64's viewport and scissor, to the window's pixels.
 *
 * A picture of the N64's full width has to be drawn over the window's full
 * width, whatever the two are: the scale is a quotient of floats and the
 * viewport the product cut to whole pixels, and with -Ofast, as the core is
 * built, 320 pixels at 320 over 320 were 319 (gln64Scale.h). At every
 * scale, and what is less than a pixel short of the full width stays so.
 *
 * Built with -Ofast. C89. */
#include <stdio.h>

#include "../mupen64plus-video-gln64/src/gln64Scale.h"

/* both at once, as OGL_UpdateScale has them */
static struct { float scale_x, scale_y; } ogl;
static volatile uint32_t in[4];

int main(void)
{
   static const uint32_t windows[] = { 240, 320, 480, 640, 720, 960, 1080, 1280, 1440, 1920, 2160, 2880, 3840 };
   unsigned failures = 0, i, checked = 0;
   uint32_t v;
   for (v = 200; v <= 640; v++)
      for (i = 0; i < sizeof(windows) / sizeof(windows[0]); i++)
      {
         const int32_t w = (int32_t)windows[i];
         int32_t whole, less, minus;
         in[0] = in[2] = windows[i];
         in[1] = in[3] = v;
         ogl.scale_x = gln64_scale(in[0], in[1]);
         ogl.scale_y = gln64_scale(in[2], in[3]);
         whole = gln64_pixels((float)in[1], ogl.scale_x);
         minus = gln64_pixels(-(float)in[3], ogl.scale_y);
         /* a quarter of the N64's pixel less, in whole numbers */
         less  = (int32_t)(((int64_t)v * 4 - 1) * w / ((int64_t)v * 4));
         checked++;
         if (whole != w || minus != -w || gln64_pixels((float)in[1] - 0.25f, ogl.scale_x) != less)
         {
            if (failures++ < 8)
               fprintf(stderr, "%u over %u: %d wide, %d the other way, %d for %d a quarter less\n", (unsigned)w, (unsigned)v,
                     (int)whole, (int)minus, (int)gln64_pixels((float)in[1] - 0.25f, ogl.scale_x), (int)less);
         }
      }
   printf("gln64 scale: %u of %u sizes wrong\n", failures, checked);
   return failures != 0;
}
