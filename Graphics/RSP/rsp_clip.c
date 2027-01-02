/* Triangles cut as the RSP cuts them (rsp_clip.h). C89. */
#include <string.h>

#include "rsp_branch.h"
#include "rsp_clip.h"

static float plane_distance(const float *v, unsigned plane, float ratio, int no_near)
{
   switch (plane)
   {
      case 0:  return no_near ? 1.0f : v[2] + v[3];
      case 1:  return v[3] - v[2];
      case 2:  return ratio * v[3] - v[0];
      case 3:  return ratio * v[3] + v[0];
      case 4:  return ratio * v[3] - v[1];
      default: return ratio * v[3] + v[1];
   }
}

int rsp_clip_outside(const float *xyzw, float ratio)
{
   const float x = xyzw[0], y = xyzw[1], z = xyzw[2], w = xyzw[3], r = ratio * w;
   return (z > w) | (x > r) | (x < -r) | (y > r) | (y < -r) | (z < -w);
}

unsigned rsp_clip_triangle(const float *const tri[3], unsigned floats, float ratio, int no_near, float *out)
{
   float room[2][RSP_CLIP_CORNERS][RSP_CLIP_FLOATS];
   const float *poly[2][RSP_CLIP_CORNERS];
   unsigned n = 3, cur = 0, plane, i, k;

   for (i = 0; i < 3; i++)
      poly[0][i] = tri[i];

   for (plane = 0; plane < RSP_CLIP_PLANES && n; plane++)
   {
      const float **in = poly[cur], **to = poly[cur ^ 1];
      float d[RSP_CLIP_CORNERS];
      unsigned m = 0, inside = 0, made = 0;

      for (i = 0; i < n; i++)
      {
         d[i]    = plane_distance(in[i], plane, ratio, no_near);
         inside += d[i] >= 0.0f;
      }
      if (inside == n)
         continue;
      for (i = 0; i < n; i++)
      {
         const unsigned j = i + 1 < n ? i + 1 : 0;
         if (d[i] >= 0.0f)
         {
            /* (kept for as long as the polygon is read from its room) */
            if (in[i] >= &room[0][0][0] && in[i] < &room[0][0][0] + sizeof(room) / sizeof(float))
            {
               memcpy(room[cur ^ 1][made], in[i], floats * sizeof(float));
               to[m++] = room[cur ^ 1][made++];
            }
            else
               to[m++] = in[i];
         }
         if ((d[i] >= 0.0f) != (d[j] >= 0.0f))
         {
            const float t = d[i] / (d[i] - d[j]);
            const float *a = in[i], *b = in[j];
            float *o = room[cur ^ 1][made++];
            for (k = 0; k < floats; k++)
               o[k] = a[k] + (b[k] - a[k]) * t;
            to[m++] = o;
         }
      }
      n    = m;
      cur ^= 1;
   }

   for (i = 0; i < n; i++, out += floats)
   {
      memcpy(out, poly[cur][i], floats * sizeof(float));
      if (out[2] < -out[3])
         out[2] = -out[3];
   }
   return n;
}

/* Where the name of the microcode whose data is at @data is in it, after "RSP
 * Gfx ucode "; 0 with none, or with no room for the data */
static uint32_t ucode_name(const uint8_t *bytes, uint32_t size, uint32_t data)
{
   static const char before[] = "RSP Gfx ucode ";
   uint32_t at, k;

   if (size < 0x800 || data > size - 0x800)
      return 0;
   for (at = data; at < data + 0x800 - 32; at++)
   {
      for (k = 0; k < sizeof(before) - 1 && bytes[(at + k) ^ 3] == (uint8_t)before[k]; k++) ;
      if (k == sizeof(before) - 1)
         return at + k;
   }
   return 0;
}

int rsp_clip_no_near(const void *rdram, uint32_t size, uint32_t data)
{
   /* x, y, z and w of that near plane */
   static const uint8_t row[8] = { 0, 0, 0, 0, 0, 0, 0, 1 };
   const uint8_t *bytes = (const uint8_t*)rdram;
   uint32_t at, k;

   data &= 0x1fffffff;
   if (size < 0x800 || data > size - 0x800)
      return 0;
   at = ucode_name(bytes, size, data);
   if (at)
   {
      for (k = 0; k < 12 && bytes[(at + k) ^ 3] > ' '; k++)
         if (bytes[(at + k) ^ 3] == '.')
         {
            const uint8_t a = bytes[(at + k + 1) ^ 3], b = bytes[(at + k + 2) ^ 3], c = bytes[(at + k + 3) ^ 3];
            return (a == 'N' && b == 'o' && c == 'N') || (a == 'R' && b == 'e' && c == 'j');
         }
      return 0;
   }
   for (k = 0; k < sizeof(row) && bytes[(data + 0x98 + k) ^ 3] == row[k]; k++) ;
   return k == sizeof(row);
}

int rsp_ucode_culls_as_f3d(const void *rdram, uint32_t size, uint32_t data)
{
   static const char version[] = "0.95";
   const uint8_t *bytes = (const uint8_t*)rdram;
   const uint32_t at = ucode_name(bytes, size, data & 0x1fffffff);
   uint32_t k;
   if (!at || bytes[at ^ 3] != 'F')
      return 0;
   for (k = 0; k < sizeof(version) - 1; k++)
      if (bytes[(at + 14 + k) ^ 3] != (uint8_t)version[k])
         return 0;
   return 1;
}

int rsp_ucode_draws_lines(const void *rdram, uint32_t size, uint32_t data)
{
   const uint8_t *bytes = (const uint8_t*)rdram;
   const uint32_t at = ucode_name(bytes, size, data & 0x1fffffff);
   return at ? bytes[at ^ 3] == 'L' : -1;
}

int rsp_ucode_is_t3dux(const void *rdram, uint32_t size, uint32_t data)
{
   static const char name[] = "T3DUX";
   const uint8_t *bytes = (const uint8_t*)rdram;
   uint32_t at, k;

   data &= 0x1fffffff;
   if (size < 0x800 || data > size - 0x800)
      return 0;
   for (at = data; at < data + 0x800 - sizeof(name); at++)
   {
      for (k = 0; k < sizeof(name) - 1 && bytes[(at + k) ^ 3] == (uint8_t)name[k]; k++) ;
      if (k == sizeof(name) - 1)
         return 1;
   }
   return 0;
}

int rsp_branch_by_w(const void *rdram, uint32_t size, uint32_t data)
{
   static const char name[] = "F3DZEX";
   const uint8_t *bytes = (const uint8_t*)rdram;
   const uint32_t at = ucode_name(bytes, size, data & 0x1fffffff);
   uint32_t k;
   for (k = 0; at && k < sizeof(name) - 1; k++)
      if (bytes[(at + k) ^ 3] != (uint8_t)name[k])
         return 0;
   return at != 0;
}
