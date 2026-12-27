/* Where vk_upscaler.c cuts a triangle that goes on behind the eye: not so
 * near to it that a corner is a million pixels away, which leaves no
 * rasterizer the precision for the depth of what is seen; and not so far from
 * it that something seen is gone. C89. */

#include <stdio.h>
#include <string.h>

/* (what it is handed on to: kept here) */
#define rdp_upscaler_triangle_vertices  cut_test_triangle
#define rdp_upscaler_triangle_culled    cut_test_culled
#include "../mupen64plus-video-gliden64/src/Graphics/VulkanContext/vk_upscaler.c"

u32 screen_width;
u32 screen_height;
VIInfo VI;
gli_window g_window;
Config gliden64Config;

void gli_window_set_size_now(u32 width_, u32 height_)
{
   (void)width_; (void)height_;
}

static float cut_test_at[2][9];
static unsigned cut_test_flags;
static unsigned cut_test_count;
static int cut_test_failures;

#define CHECK(cond, what) \
   do { if (!(cond)) { printf("FAIL: %s (line %d)\n", what, __LINE__); cut_test_failures++; } } while (0)

void cut_test_triangle(rdp_upscaler_t *u, const float *xyz, const double *planes,
      uint64_t signature, uint32_t texels, unsigned flags)
{
   (void)u; (void)planes; (void)signature; (void)texels;
   if (cut_test_count < 2)
      memcpy(cut_test_at[cut_test_count], xyz, sizeof(cut_test_at[0]));
   cut_test_flags = flags;
   cut_test_count++;
}

void cut_test_culled(rdp_upscaler_t *u, const float *xyz, uint64_t signature, uint32_t texels)
{
   (void)u; (void)xyz; (void)signature; (void)texels;
}

/* Corners at @at, x, y and how far ahead, behind the eye below 0: a field of
 * view of 90 degrees and a near plane at 10 */
static void cut_test_draw(const float (*at)[3])
{
   gliden64_upscaler_view view;
   SPVertex v[3];
   unsigned i;
   memset(&view, 0, sizeof(view));
   memset(v, 0, sizeof(v));
   view.viewport[2] = 320.0f;
   view.viewport[3] = 240.0f;
   view.scale       = 1.0f;
   for (i = 0; i < 3; i++)
   {
      v[i].x = at[i][0];
      v[i].y = at[i][1];
      v[i].w = at[i][2];
      v[i].z = at[i][2] * 1.02f - 20.2f;
   }
   cut_test_count = 0;
   upscaler_triangle(&v[0], &v[1], &v[2], &view, 1, 0);
}

/* How far out the farthest corner is */
static float cut_test_reach(void)
{
   float most = 0.0f;
   unsigned i, k;
   for (i = 0; i < cut_test_count; i++)
      for (k = 0; k < 9; k++)
         if (k % 3 != 2 && (float)fabs(cut_test_at[i][k]) > most)
            most = (float)fabs(cut_test_at[i][k]);
   return most;
}

/* Whether (@x, @y) is in what is left, and its depth */
static bool cut_test_depth(float x, float y, float *z)
{
   unsigned i;
   for (i = 0; i < cut_test_count; i++)
   {
      const float *p = cut_test_at[i];
      const double all = ((double)p[3] - p[0]) * (p[7] - p[1]) - ((double)p[6] - p[0]) * (p[4] - p[1]);
      const double b   = (((double)x - p[0]) * (p[7] - p[1]) - ((double)p[6] - p[0]) * (y - p[1])) / all;
      const double c   = (((double)p[3] - p[0]) * (y - p[1]) - ((double)x - p[0]) * (p[4] - p[1])) / all;
      if (b >= -1e-6 && c >= -1e-6 && b + c <= 1.0 + 1e-6)
      {
         *z = (float)(p[2] + b * (p[5] - p[2]) + c * (p[8] - p[2]));
         return true;
      }
   }
   return false;
}

int main(void)
{
   /* a floor 50 under the eye, with one corner or two of it behind */
   static const float one[3][3]  = { { 0.0f, -50.0f, -900.0f }, { 2000.0f, -50.0f, 1500.0f }, { -2000.0f, -50.0f, 1500.0f } };
   static const float two[3][3]  = { { -900.0f, -50.0f, -70.0f }, { 900.0f, -50.0f, -70.0f }, { 0.0f, -50.0f, 1500.0f } };
   /* a wall to the left, and a roof */
   static const float wall[3][3] = { { -60.0f, -900.0f, -80.0f }, { -60.0f, 900.0f, -80.0f }, { -60.0f, 0.0f, 1500.0f } };
   static const float roof[3][3] = { { -900.0f, 70.0f, -70.0f }, { 900.0f, 70.0f, -70.0f }, { 0.0f, 70.0f, 1500.0f } };
   /* what goes through the eye is seen however near */
   static const float eye[3][3]  = { { -900.0f, 0.5f, -70.0f }, { 900.0f, 0.5f, -70.0f }, { 0.0f, -0.5f, 70.0f } };
   /* and what is all ahead is not cut */
   static const float far_[3][3] = { { -90.0f, -50.0f, 80.0f }, { 90.0f, -50.0f, 80.0f }, { 0.0f, -50.0f, 1500.0f } };
   float z;
   cut_test_draw(one);
   CHECK(cut_test_count == 2 && (cut_test_flags & RDP_UPSCALER_NEAR_CUT), "one corner behind: two are left");
   CHECK(cut_test_reach() < 64.0f * 320.0f, "near the screen");
   CHECK(cut_test_depth(160.0f, 239.0f, &z) && fabs(z - (1.01 - 10.1 / (6000.0 / 119.0))) < 1e-4, "its depth at the bottom");
   CHECK(cut_test_depth(4.0f, 239.0f, &z) && cut_test_depth(316.0f, 239.0f, &z), "and all of it is there");
   cut_test_draw(two);
   CHECK(cut_test_count == 1 && (cut_test_flags & RDP_UPSCALER_NEAR_CUT), "two corners behind: one is left");
   CHECK(cut_test_reach() < 64.0f * 320.0f, "near the screen");
   CHECK(cut_test_depth(160.0f, 239.0f, &z) && fabs(z - (1.01 - 10.1 / (6000.0 / 119.0))) < 1e-4, "its depth at the bottom");
   cut_test_draw(wall);
   CHECK(cut_test_reach() < 64.0f * 320.0f && cut_test_depth(1.0f, 120.0f, &z), "a wall");
   CHECK(fabs(z - (1.01 - 10.1 / (60.0 * 160.0 / 159.0))) < 1e-4, "its depth at the side");
   cut_test_draw(roof);
   CHECK(cut_test_reach() < 64.0f * 320.0f && cut_test_depth(160.0f, 1.0f, &z), "a roof");
   cut_test_draw(eye);
   CHECK(cut_test_reach() > 64.0f * 320.0f, "through the eye: cut at it");
   cut_test_draw(far_);
   CHECK(cut_test_count == 1 && !(cut_test_flags & RDP_UPSCALER_NEAR_CUT), "all ahead: not cut");
   printf("gliden64 upscaler cut: %s\n", cut_test_failures ? "FAILED" : "ok");
   return cut_test_failures != 0;
}
