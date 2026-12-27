#include <string.h>

#include "rdp_triangle.h"

void rdp_tri_point_at(const rdp_tri_plane *_pl, double _x, double _y,
      rdp_tri_point *_p)
{
   const double dy = _y - _pl->y0;
   const double dx = _x - (_pl->x0 + _pl->dxhdy * dy);
   double *o = &_p->r;
   unsigned i;
   _p->x = _x;
   _p->y = _y;
   for (i = 0; i < 8; ++i)
      o[i] = _pl->v[i] + _pl->dvdx[i] * dx + _pl->dvde[i] * dy;
}

static void lerp(const rdp_tri_point *_a, const rdp_tri_point *_b, double _t,
      rdp_tri_point *_o)
{
   const double *a = &_a->x, *b = &_b->x;
   double *o = &_o->x;
   unsigned i;
   for (i = 0; i < sizeof(rdp_tri_point) / sizeof(double); ++i)
      o[i] = a[i] + (b[i] - a[i]) * _t;
}

unsigned rdp_tri_cut(rdp_tri_point *_p, unsigned _n, int _persp, int *_list)
{
   rdp_tri_point corners[RDP_TRI_MAX_CORNERS];
   unsigned i, k, written = 0;
   int cut = 0;

   if (_persp)
      for (i = 0; i < _n; ++i)
         cut |= _p[i].w < RDP_TRI_MIN_W;

   *_list = cut;
   if (!cut)
      return _n;
   memcpy(corners, _p, _n * sizeof(*corners));

   /* each triangle of the strip, cut where W falls below the least */
   for (k = 0; k + 2 < _n; ++k)
   {
      rdp_tri_point out[4];
      unsigned m = 0;
      for (i = 0; i < 3; ++i)
      {
         const rdp_tri_point *a = &corners[k + i], *b = &corners[k + (i + 1) % 3];
         const double da = a->w - RDP_TRI_MIN_W, db = b->w - RDP_TRI_MIN_W;
         if (da >= 0.0)
            out[m++] = *a;
         if ((da >= 0.0) != (db >= 0.0))
            lerp(a, b, da / (da - db), &out[m++]);
      }
      for (i = 1; i + 1 < m; ++i)
      {
         _p[written++] = out[0];
         _p[written++] = out[i];
         _p[written++] = out[i + 1];
      }
   }
   return written;
}

/* Two coefficients, whose integer halves are in one word and the fractions
 * in that four words on. Worked out before either is stored: they are read
 * as a pair next. */
static void pair(const uint32_t *_c, double *_o)
{
   const uint32_t whole = _c[0], part = _c[4];
   const double a = (double)(int32_t)((whole & 0xffff0000) | (part >> 16));
   const double b = (double)(int32_t)((whole << 16) | (part & 0xffff));
   _o[0] = a;
   _o[1] = b;
}

/* an edge's x @_n quarter lines on, wrapping as the RDP's does */
static int32_t edge_step(int32_t _x, int32_t _step, int32_t _n)
{
   return (int32_t)((uint32_t)_x + (uint32_t)_step * (uint32_t)_n);
}

/* 14 bits, signed */
static int32_t edge_y(uint32_t _w)
{
   return (int32_t)(_w & 0x3fff) - (int32_t)((_w & 0x2000) << 1);
}

/* The corners of one line, the minor edge's first. A corner past the other
 * edge is left out, as is a line that is the last again: the nothing it
 * would enclose is not nothing to every GPU. */
static unsigned add_row(const rdp_tri_plane *_pl, int _flip, int32_t _minor, int32_t _major,
      int32_t _y, int _touch, rdp_tri_point *_c, unsigned _n, unsigned *_row)
{
   const double y  = _y / 4.0;
   const int minor = _flip || _minor < _major || (_touch && _minor == _major);
   const int major = !_flip || _minor > _major || (_touch && _minor == _major);
   const unsigned count = (unsigned)minor + (unsigned)major;
   const unsigned last  = _n - *_row;
   unsigned at = _n;

   if (minor)
      rdp_tri_point_at(_pl, _minor / 262144.0, y, &_c[at++]);
   if (major)
      rdp_tri_point_at(_pl, _major / 262144.0, y, &_c[at++]);
   if (last == count)
   {
      unsigned i, same = 1;
      for (i = 0; i < count; ++i)
         same &= _c[_n + i].x == _c[*_row + i].x && _c[_n + i].y == _c[*_row + i].y;
      if (same)
         return _n;
   }
   *_row = _n;
   return at;
}

unsigned rdp_tri_points(const uint32_t *_cmd, int _persp,
      rdp_tri_point *_out, int *_list)
{
   const unsigned opcode = (_cmd[0] >> 24) & 7;
   const int flip = (_cmd[0] & 0x800000) != 0;
   const uint32_t *next = _cmd + 8;
   rdp_tri_plane plane;
   unsigned n = 0, row = 0, i;
   int32_t yl = edge_y(_cmd[0]), ym = edge_y(_cmd[1] >> 16), yh = edge_y(_cmd[1]) & ~3;
   const int32_t xl = (int32_t)(_cmd[2] << 2);
   const int32_t dxldy = (int32_t)_cmd[3], dxhdy = (int32_t)_cmd[5], dxmdy = (int32_t)_cmd[7];
   int32_t minor = (int32_t)(_cmd[6] << 2), major = (int32_t)(_cmd[4] << 2);
   int32_t lines;

   /* every value as the RDP has it, a plane over the screen; those the
    * command does not have as they always were drawn: the farthest Z, a W
    * of 3.0 */
   plane.x0    = (int32_t)_cmd[4] / 65536.0;
   plane.y0    = yh / 4.0;
   plane.dxhdy = dxhdy / 65536.0;
   if (opcode & 4)
   {
      for (i = 0; i < 2; ++i)
      {
         pair(next + i,     &plane.v[i * 2]);
         pair(next + 2 + i, &plane.dvdx[i * 2]);
         pair(next + 8 + i, &plane.dvde[i * 2]);
      }
      next += 16;
   }
   else
      for (i = 0; i < 4; ++i)
         plane.v[i] = plane.dvdx[i] = plane.dvde[i] = 0.0;
   if (opcode & 2)
   {
      double st[2], w[2];
      const uint32_t *z = (opcode & 1) ? next + 16 : NULL;
#define TEXTURE_PLANE(_at, _to, _z) \
      pair(next + (_at), st); \
      pair(next + (_at) + 1, w); \
      (_to)[4] = (_z); \
      (_to)[5] = st[0]; \
      (_to)[6] = st[1]; \
      (_to)[7] = w[0]
      TEXTURE_PLANE(0, plane.v,    z ? (double)z[0]          : 4294901760.0);
      TEXTURE_PLANE(2, plane.dvdx, z ? (double)(int32_t)z[1] : 0.0);
      TEXTURE_PLANE(8, plane.dvde, z ? (double)(int32_t)z[2] : 0.0);
#undef TEXTURE_PLANE
   }
   else
   {
      for (i = 4; i < 8; ++i)
         plane.v[i] = plane.dvdx[i] = plane.dvde[i] = 0.0;
      plane.v[4] = 4294901760.0;
      plane.v[7] = 196608.0;
      if (opcode & 1)
      {
         plane.v[4]    = (double)next[0];
         plane.dvdx[4] = (double)(int32_t)next[1];
         plane.dvde[4] = (double)(int32_t)next[2];
      }
   }

   /* from where the edges are a pixel apart */
   while (yh < ym && (flip ? minor <= edge_step(major, -0x10000, 1) : minor >= edge_step(major, 0x10000, 1)))
   {
      minor = edge_step(minor, dxmdy, 1);
      major = edge_step(major, dxhdy, 1);
      ++yh;
   }

   lines = ym - yh;
   if (lines > 0)
   {
      n = add_row(&plane, flip, minor, major, yh, 0, _out, n, &row);
      minor = edge_step(minor, dxmdy, lines);
      major = edge_step(major, dxhdy, lines);

      /* the M edge ends here and the L edge starts at XL: a trapezoid's
       * step where they part (by more than a quarter pixel), the M
       * edge's end a corner of its own, as the RDP draws it */
      if (((double)minor - xl > 65536.0 || (double)xl - minor > 65536.0)
            && (flip ? minor > major : minor < major))
         n = add_row(&plane, flip, minor, major, ym, 0, _out, n, &row);
   }

   /* below YM the minor edge is L, from XL, whatever the M edge did */
   minor = xl;
   n = add_row(&plane, flip, minor, major, ym, 1, _out, n, &row);
   lines = yl - ym;
   minor = edge_step(minor, dxldy, lines);
   major = edge_step(major, dxhdy, lines);
   while (yl > ym && (flip ? minor <= edge_step(major, -0x10000, 1) : minor >= edge_step(major, 0x10000, 1)))
   {
      minor = edge_step(minor, dxldy, -1);
      major = edge_step(major, dxhdy, -1);
      --yl;
   }
   if (yl >= ym)
      n = add_row(&plane, flip, minor, major, yl, 1, _out, n, &row);

   return rdp_tri_cut(_out, n, _persp && (opcode & 2), _list);
}
