/* rsp_viewport.h: the edges of a picture over the whole screen, through a
 * matrix as a game makes it. */
#include <stdio.h>
#include <string.h>

#include "RSP/rsp_viewport.h"

static int failures;

static void check(int ok, const char *what)
{
   if (!ok)
   {
      printf("FAIL: %s\n", what);
      failures++;
   }
}

/* In the N64's fixed point, as guOrtho's are kept */
static float fixed(double v)
{
   return (float)(floor(v * 65536.0) / 65536.0);
}

static void place(float m[4][4], float width, float height, float px, float py, float *x, float *y)
{
   const float w = px * m[0][3] + py * m[1][3] + m[3][3];
   *x = px * m[0][0] + m[3][0];
   *y = py * m[1][1] + m[3][1];
   if (rsp_matrix_is_flat(m))
      rsp_meet_viewport(x, y, w, width * 0.5f, height * 0.5f);
}

int main(void)
{
   float m[4][4];
   float x, y;
   memset(m, 0, sizeof(m));
   m[0][0] = fixed(2.0 / 320.0);
   m[1][1] = -fixed(2.0 / 240.0);
   m[3][0] = -1.0f;
   m[3][1] = 1.0f;
   m[3][3] = 1.0f;
   check(320.0f * m[0][0] - 1.0f < 0.998f, "the matrix is short of the edge by itself");
   place(m, 320.0f, 240.0f, 320.0f, 240.0f, &x, &y);
   check(x == 1.0f && y == -1.0f, "the last corner is on the edges");
   place(m, 320.0f, 240.0f, 0.0f, 0.0f, &x, &y);
   check(x == -1.0f && y == 1.0f, "the first one was");
   place(m, 320.0f, 240.0f, 319.0f, 239.0f, &x, &y);
   check(x == 319.0f * m[0][0] - 1.0f && y == 1.0f - 239.0f * -m[1][1], "a pixel inside stays there");
   place(m, 320.0f, 240.0f, 330.0f, -8.0f, &x, &y);
   check(x == 330.0f * m[0][0] - 1.0f && y == 1.0f + 8.0f * -m[1][1], "and what is outside");
   place(m, -320.0f, -240.0f, 320.0f, 240.0f, &x, &y);
   check(x == 1.0f && y == -1.0f, "a viewport the other way round");
   m[2][3] = -1.0f;
   place(m, 320.0f, 240.0f, 320.0f, 240.0f, &x, &y);
   check(x == 320.0f * m[0][0] - 1.0f, "in perspective nothing moves");
   printf("rsp viewport: %s\n", failures ? "FAILED" : "ok");
   return failures != 0;
}
