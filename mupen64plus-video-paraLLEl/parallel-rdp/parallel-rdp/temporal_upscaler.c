/* Copyright (c) 2026 The RetroArch team
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "temporal_upscaler.h"

#define UPSCALER_RECORDS   4
#define UPSCALER_ORIGINS   4
/* How far into its framebuffer the VI may start showing it */
#define UPSCALER_ORIGIN_LINES 16
#define UPSCALER_MAX_PRIMS 65536
/* Further than this, in native pixels, nothing on screen is the same
 * thing a frame later */
#define UPSCALER_FARTHEST  96.0f
/* How far from its own ordinal a triangle's match is looked for: a
 * triangle culled or added earlier in the frame shifts the rest */
#define UPSCALER_ORDINAL_WINDOW 8
/* How far the order of a mesh's triangles is followed */
#define UPSCALER_ORDER_FARTHEST 64
/* Where a triangle is not found there, it is looked for this far off: a game
 * draws a part of the scene or does not, and all that come after it are
 * elsewhere. The next ones are found from there. As many a frame may find
 * nothing, so that a cut to another scene is no work. */
#define UPSCALER_WIDE_WINDOW   64
#define UPSCALER_WIDE_MISSES   16

/* A picture found again is at most this much larger or smaller than it was,
 * and shows at least this part of what it did */
#define UPSCALER_IMAGE_SCALE   1.5
#define UPSCALER_IMAGE_SHARED  0.5

/* As many of a kind are looked at for a rectangle with another picture */
#define UPSCALER_KIN           256

/* A frame of at least this many primitives, of which not one in
 * UPSCALER_SCENE_KNOWN was in the frame before: another scene, or another
 * view of it, where a few are always taken for others that look the same */
#define UPSCALER_SCENE_LEAST   16
#define UPSCALER_SCENE_KNOWN   4

/* rdp_upscaler_vertex_t's writer_high for one with no history */
#define UPSCALER_FRESH         256u
/* and for one in front of the scene, a score or a map */
#define UPSCALER_FRONT         512u

/* What a backdrop shows goes no further in a frame, in native pixels: it is
 * another part of it then */
#define UPSCALER_BACKDROP      32.0
/* A rectangle no wider and no higher, in native pixels, shows one thing: a
 * digit, which is nothing like the next */
#define UPSCALER_GLYPH_WIDE    16.0f
#define UPSCALER_GLYPH_HIGH    32.0f
/* No more of a HUD that went are looked under, nor more parts of what is left
 * of it found there */
#define UPSCALER_LIFTED        64
#define UPSCALER_BARE          256
/* What a triangle shows slid on it where its coordinates changed at the
 * corners by this many times what they changed apart from each other; and
 * counts from this far on, in native pixels, of the RDP's rounded triangles
 * and of those given by their vertices */
#define UPSCALER_SLIDE_EVEN    8.0
/* No larger, in native pixels, is one of a crowd, looked for among as many
 * drawn before its turn and after */
#define UPSCALER_SPARK         32.0f
#define UPSCALER_TURNS         12
/* Thinner than this, in native pixels, a triangle's corners and texels tell
 * what is along it and nothing of what is across */
#define UPSCALER_THIN          1.0
/* Where a view has no edge */
#define UPSCALER_VIEW_OPEN     1.0e9f
/* and what the one next to it shows slid on the screen as it did, but for
 * this part of that */
#define UPSCALER_SLIDE_APART   0.25
#define UPSCALER_SLIDE_RDP     0.125
#define UPSCALER_SLIDE_EXACT   0.015625

/* What a triangle's move, other than that of the one before it, counts
 * against its change of shape, and what a match in the order the one before
 * it was found in counts for less */
#define UPSCALER_MOVE_COST  0.02f
#define UPSCALER_ORDER_COST 0.25f
/* It is another one where its shape changed by more than this part of its
 * size, and by more than this many native pixels, both squared */
#define UPSCALER_SHAPE_PART 0.15f
#define UPSCALER_SHAPE_LEAST 2.0f

/* What a match with other texels at its vertices counts for more: its
 * texture may run, as water does */
#define UPSCALER_TEXELS_COST 16.0f

/* As many with the same texels are looked at */
#define UPSCALER_ALIKE 64

/* How much a surface may stretch in a frame, near its place in the order
 * and far from it */
#define UPSCALER_STRAIN      0.5
#define UPSCALER_WIDE_STRAIN 0.15

/* This near the edge of the screen, in native pixels, is at it */
#define UPSCALER_EDGE 1.0f

/* How the view moved (upscaler_view_fit): of how many triangles it is made out,
 * how many it takes, how many of those a guess is made of and how many
 * guesses; within how many native pixels of it one went that way, and by how
 * much of its move more, and how
 * much of all there is did: those that took another for theirs do not agree
 * on where. A triangle that says another way, by more pixels than
 * UPSCALER_VIEW_APART, went the view's where its surface is there, as near as
 * it is to be but for UPSCALER_VIEW_NEAR of it, and shows there what it does;
 * one that says nothing, too where that is as near but for
 * UPSCALER_VIEW_THERE of it. What it shows is to stretch as the view has it,
 * but for UPSCALER_VIEW_STRAIN of a pixel a pixel. And where
 * UPSCALER_VIEW_ALL went the view's way, one that says another went it */
#define UPSCALER_VIEW_SAMPLES 192
#define UPSCALER_VIEW_LEAST   8
#define UPSCALER_VIEW_GUESS   3
#define UPSCALER_VIEW_GUESSES 256
#define UPSCALER_VIEW_WITHIN  1.0
#define UPSCALER_VIEW_LOOSE   0.02
#define UPSCALER_VIEW_PART    0.25
#define UPSCALER_VIEW_ROUNDS  3
#define UPSCALER_VIEW_BEST    4
#define UPSCALER_VIEW_JUDGES  128
/* of how many triangles lit as but one is, and of how much of those, the
 * movement is taken for the view's before that of all there are */
#define UPSCALER_VIEW_LIT     16
#define UPSCALER_VIEW_LIT_ALL 0.35
#define UPSCALER_VIEW_TELL    256
/* the parts of the screen the triangles of the frame before are looked up by:
 * one over more than so many is looked at for each */
#define UPSCALER_CELLS_WIDE   20
#define UPSCALER_CELLS_HIGH   15
#define UPSCALER_CELLS_MOST   24
/* as many players' parts of the screen have a view each, which is theirs where
 * its edges are within so many pixels */
#define UPSCALER_PARTS        4
#define UPSCALER_PART_ALIKE   8.0f
#define UPSCALER_VIEW_APART   4.0
#define UPSCALER_VIEW_NEAR    0.1
#define UPSCALER_VIEW_THERE   0.01
#define UPSCALER_VIEW_LEVEL   0.005
#define UPSCALER_VIEW_STRAIN  0.1
#define UPSCALER_VIEW_ALL     0.9

/* The vertices of a triangle of the RDP's in the pass: four, a fan */
#define UPSCALER_FAN 12

/* upscaler_prim_t.flags, beside RDP_UPSCALER_*: given by its vertices,
 * the first three points of its outline */
#define UPSCALER_VERTICES  (1u << 30)
/* and a rectangle blended over what is behind it, of one colour */
#define UPSCALER_FLAT      (1u << 29)

#define U64(hi, lo) (((uint64_t)(hi) << 32) | (uint64_t)(lo))

/* A triangle, in native pixels: its corners, which a match pairs up, and
 * the outline drawn, which the scissor or a clipped command may cut short
 * of the corners: the major edge on one side, the mid and low edges on
 * the other. A rectangle is outline 0 to 1. */
#define UPSCALER_OUTLINE 6
typedef struct upscaler_prim
{
   /* what a search reads of each it looks at, in one line of the cache */
   uint64_t signature;
   /* rdp_upscaler_set_kind */
   uint64_t kind;
   uint32_t ordinal;
   uint32_t flags;
   float cx[3], cy[3];
   /* rdp_upscaler_triangle_vertices */
   uint32_t texels;
   /* of the frame before: the next with its signature and texels, from 1 */
   uint32_t alike;
   /* of the frame before: the next rectangle of its kind, from 1 */
   uint32_t kin;
   /* which of the record's parts of the screen it is in */
   uint32_t part;
   /* of the frame before: a rectangle that is where it was; one whose
    * picture this frame has not */
   bool stayed;
   bool gone;
   float x[UPSCALER_OUTLINE], y[UPSCALER_OUTLINE], z[UPSCALER_OUTLINE];
   /* in render pixels: how far the outline is grown to cover what the RDP
    * does, every pixel an edge touches */
   float grow_x[UPSCALER_OUTLINE], grow_y[UPSCALER_OUTLINE];
   /* r g b a s t w over native pixels: c + cx x + cy y */
   double plane[7][3];
   /* the constant colours it takes (rdp_upscaler_set_colors) */
   uint32_t colors[2];
   /* and what of the shade: 0 where it is not known; and that, at the
    * vertices of one given by those */
   uint32_t shade_taken;
   uint32_t shade[3];
   /* the renderer's name for it, or 0 */
   uint32_t writer;
   /* rdp_upscaler_texture_t: s and t are the planes from @picture on, 0
    * when they are not known */
   unsigned picture;
   bool mixed;
   double start[2];
   double period[2];
   float other_start[2];
   float other_period[2];
   /* native pixels it has moved by, too little at a time to be told from
    * the RSP's rounding, since it was last given a motion */
   double owed[2];
} upscaler_prim_t;

/* A triangle not drawn as it faced away: its corners, by which it is found
 * when it turns to face */
typedef struct upscaler_away
{
   uint64_t signature;
   uint32_t ordinal;
   uint32_t texels;
   float cx[3], cy[3];
} upscaler_away_t;

/* What of a triangle of the frame before a search goes by first. They are in
 * a row by signature and then by ordinal, so that those near a place are
 * next to each other in memory */
typedef struct upscaler_place
{
   /* the middle of its corners */
   float x, y;
   uint32_t texels;
   /* in the frame before, from 1; 0: none is drawn there. Then @texels is
    * where the corners of the one that faced away are, from 1, or 0 */
   uint32_t index;
} upscaler_place_t;

/* Open addressing. A slot is taken when it has the table's mark, so that a
 * table is emptied, as each is every frame, by another mark */
typedef struct upscaler_slot
{
   uint64_t key;
   uint32_t value;
   uint32_t mark;
} upscaler_slot_t;

typedef struct upscaler_table
{
   upscaler_slot_t *slots;
   uint32_t mask;
   uint32_t count;
   uint32_t mark;
} upscaler_table_t;

typedef struct upscaler_record
{
   upscaler_prim_t *prims;
   unsigned num_prims;
   unsigned cap_prims;
   upscaler_away_t *away;
   unsigned num_away;
   unsigned cap_away;
   /* as many of them have their writer, or none */
   unsigned num_named;
   /* signature -> triangles drawn under it so far */
   upscaler_table_t ordinals;
   uint64_t serial;
   uint32_t addr;
   uint32_t stride;
   unsigned size_log2;
   float jitter_x, jitter_y;
   /* what the scissor left of the image for its scene, in native pixels */
   float view[4];
   /* and each of those it was drawn in, a player's; what comes after the last
    * there is room for is in none */
   float parts[UPSCALER_PARTS][4];
   unsigned num_parts;
   bool used;
   bool shown;
} upscaler_record_t;

/* What a record was when a state was saved, to be again when it is loaded:
 * its triangles since are after those it had */
typedef struct upscaler_record_mark
{
   uint64_t serial;
   unsigned num_prims;
   unsigned num_away;
   unsigned num_named;
   float view[4];
   unsigned num_parts;
   bool used;
   bool shown;
} upscaler_record_mark_t;

/* A state saved: which, the records, and what is counted */
typedef struct upscaler_mark
{
   const void *state;
   uint32_t loaded; /* what the renderer had last loaded, as it names it */
   upscaler_record_mark_t records[UPSCALER_RECORDS];
   uint64_t serial;
   uint32_t drawn_aside;
   unsigned jitter_index;
} upscaler_mark_t;
/* (as many as a frontend goes back frames by) */
#define UPSCALER_MARKS 16

typedef struct upscaler_origin
{
   uint32_t addr;
   uint32_t stride;
   unsigned size_log2;
} upscaler_origin_t;

/* Three places of a triangle, on the screen and as one over how far away they
 * are, now and in the frame before, and how much of the screen it is */
typedef struct upscaler_view_sample
{
   double now[3][3];
   double was[3][3];
   /* the w of its texels at those, now and then, which has a scale of its own */
   double over_w[2][3];
   double weight;
} upscaler_view_sample_t;

/* One of a cell's triangles, @prev's, and the next of them, from 1 */
typedef struct upscaler_cell
{
   uint32_t index;
   uint32_t next;
} upscaler_cell_t;

/* A triangle that may have gone with the view, and where it is said to have */
typedef struct upscaler_stray
{
   uint32_t prim;
   uint32_t first; /* its outline, or the first of its vertices */
   uint32_t count;
   uint32_t novelty;
   bool known;     /* by how far, in native pixels: */
   bool astray;    /* not where the view has it */
   double move[2];
   const upscaler_prim_t *was; /* what it was, */
   unsigned of[3];             /* by these of its corners, or planes */
   bool corners;
} upscaler_stray_t;

struct rdp_upscaler
{
   upscaler_record_t records[UPSCALER_RECORDS];
   upscaler_origin_t origins[UPSCALER_ORIGINS];
   upscaler_record_t *drawing;

   /* The frame shown before: the record's own triangles, until it is drawn
    * into again and takes the spare room in their stead */
   upscaler_prim_t *prev;
   upscaler_record_t *prev_record;
   unsigned prev_count;
   upscaler_prim_t *spare;
   unsigned cap_spare;
   /* those of it that faced away, as @prev, and the one of them last found */
   upscaler_away_t *prev_away;
   upscaler_away_t *spare_away;
   unsigned cap_spare_away;
   upscaler_prim_t turned;
   /* and where each is by signature and ordinal: signature -> the first of
    * its places, from 1 */
   upscaler_place_t *places;
   unsigned cap_places;
   unsigned num_places;
   upscaler_table_t prev_table;
   /* Whether the view moved in the frame shown before: most of what the
    * depth buffer has a say in, and the screen did not cut, did */
   bool view_moved;
   /* (signature, corners) -> its triangle */
   upscaler_table_t prev_exact;
   /* (signature, texels) -> the first of its triangles */
   upscaler_table_t prev_texels;
   /* The triangles of the frame before whose picture is not in this one, by
    * kind and the order they were drawn in, as @places are; made in a frame
    * that has a picture the one before had not. And as many of each kind of
    * this frame's so far */
   upscaler_place_t *kin_places;
   unsigned cap_kin_places;
   unsigned num_kin_places;
   upscaler_table_t kin_table;
   upscaler_table_t kin_ranks;
   bool kin_made;
   /* what is known of how the view moved, and what may have gone with it */
   upscaler_view_sample_t view_samples[UPSCALER_VIEW_SAMPLES];
   unsigned view_seen;
   /* how it moved in the frame shown before, where that is known */
   double view[UPSCALER_PARTS][15];
   double view_depth[UPSCALER_PARTS];
   bool view_known[UPSCALER_PARTS];
   /* signature -> how many of it went with the view, and from 1 << 16 on how
    * many did not */
   upscaler_table_t view_votes;
   /* material and light -> the one of the frame before that has them, from 1,
    * and whether one of this frame does (UPSCALER_LIT_NOW) or more do */
   upscaler_table_t lit;
   /* the frame before's triangles by where they are, the last for the large;
    * made in a frame that asks for them */
   uint32_t cell_first[UPSCALER_CELLS_WIDE * UPSCALER_CELLS_HIGH + 1];
   upscaler_cell_t *cells;
   unsigned cap_cells;
   unsigned num_cells;
   bool cells_made;
   upscaler_stray_t *strays;
   unsigned cap_strays;
   unsigned num_strays;
   uint64_t kind;
   uint32_t colors[2];
   uint32_t shade_taken;
   uint32_t shade[3];
   bool shade_given;

   rdp_upscaler_vertex_t *vertices;
   unsigned cap_vertices;
   rdp_upscaler_draw_t *draws;
   unsigned cap_draws;

   uint64_t serial;
   uint64_t shown_serial;
   /* The states saved last, the first of them at @first_mark. @went_back: one
    * was loaded, and a frame drawn again since has the serial it had, but may
    * be another; @shown_sum is then what tells */
   upscaler_mark_t marks[UPSCALER_MARKS];
   unsigned first_mark;
   unsigned num_marks;
   bool went_back;
   uint64_t shown_sum;
   uint32_t color_addr;
   uint32_t color_stride;
   int color_size_log2;
   /* the bytes the VI shows, and how often they were drawn on as an image
    * that no record is kept of */
   uint32_t shown_start, shown_end;
   uint32_t drawn_aside;
   /* left, top, right and bottom, in native pixels of the image */
   float scissor[4];
   /* the frame shown before's scene, from its own first pixel */
   float view_before[4];
   unsigned num_origins;
   unsigned jitter_phase;
   unsigned jitter_index;
   bool active;
   bool reset_pending;
   /* rdp_upscaler_ignore */
   bool ignoring;
};

static bool upscaler_grow(void **ptr, unsigned *cap, unsigned need, size_t size)
{
   unsigned new_cap;
   void *p;
   if (need <= *cap)
      return true;
   new_cap = *cap ? *cap : 64;
   while (new_cap < need)
      new_cap *= 2;
   p = realloc(*ptr, (size_t)new_cap * size);
   if (!p)
      return false;
   *ptr = p;
   *cap = new_cap;
   return true;
}

static uint32_t upscaler_slot_of(uint64_t key, uint32_t mask)
{
   return (uint32_t)((key * U64(0x9e3779b9, 0x7f4a7c15)) >> 40) & mask;
}

static void upscaler_table_clear(upscaler_table_t *t)
{
   t->count = 0;
   if (++t->mark == 0)
   {
      if (t->slots)
         memset(t->slots, 0, ((size_t)t->mask + 1) * sizeof(*t->slots));
      t->mark = 1;
   }
}

static void upscaler_table_free(upscaler_table_t *t)
{
   free(t->slots);
   memset(t, 0, sizeof(*t));
}

/* @size slots, a power of two, with what the table has */
static bool upscaler_table_resize(upscaler_table_t *t, uint32_t size)
{
   uint32_t i;
   upscaler_slot_t *slots = (upscaler_slot_t*)calloc(size, sizeof(*slots));
   if (!slots)
      return false;
   if (!t->mark)
      t->mark = 1;
   for (i = 0; t->slots && i <= t->mask; i++)
   {
      uint32_t j;
      if (t->slots[i].mark != t->mark)
         continue;
      j = upscaler_slot_of(t->slots[i].key, size - 1);
      while (slots[j].mark == t->mark)
         j = (j + 1) & (size - 1);
      slots[j] = t->slots[i];
   }
   free(t->slots);
   t->slots = slots;
   t->mask  = size - 1;
   return true;
}

/* The value stored under @key, inserting 0 for it if it is new;
 * NULL when out of memory */
static uint32_t *upscaler_table_get(upscaler_table_t *t, uint64_t key)
{
   uint32_t i;
   if (     (!t->slots || (t->count + 1) * 2 > t->mask + 1)
         && !upscaler_table_resize(t, t->slots ? (t->mask + 1) * 2 : 256))
      return NULL;
   i = upscaler_slot_of(key, t->mask);
   while (t->slots[i].mark == t->mark)
   {
      if (t->slots[i].key == key)
         return &t->slots[i].value;
      i = (i + 1) & t->mask;
   }
   t->slots[i].key   = key;
   t->slots[i].value = 0;
   t->slots[i].mark  = t->mark;
   t->count++;
   return &t->slots[i].value;
}

/* Room for @keys of them before the table grows */
static bool upscaler_table_reserve(upscaler_table_t *t, uint32_t keys)
{
   uint32_t size = 256;
   while (size < keys * 2 + 2)
      size *= 2;
   if (t->slots && t->mask + 1 >= size)
      return true;
   return upscaler_table_resize(t, size);
}

/* The value stored under @key, or 0 */
static uint32_t upscaler_table_find(const upscaler_table_t *t, uint64_t key)
{
   uint32_t i;
   if (!t->slots)
      return 0;
   i = upscaler_slot_of(key, t->mask);
   while (t->slots[i].mark == t->mark)
   {
      if (t->slots[i].key == key)
         return t->slots[i].value;
      i = (i + 1) & t->mask;
   }
   return 0;
}

static uint64_t upscaler_texels_key(uint64_t signature, uint32_t texels)
{
   return signature ^ ((uint64_t)texels * U64(0xc4ceb9fe, 0x1a85ec53));
}

static uint64_t upscaler_corner_word(float v)
{
   uint32_t w;
   memcpy(&w, &v, sizeof(w));
   return w;
}

static uint64_t upscaler_exact_key(const upscaler_prim_t *p)
{
   unsigned i;
   uint64_t h = p->signature;
   for (i = 0; i < 3; i++)
   {
      h = (h ^ upscaler_corner_word(p->cx[i])) * U64(0x00000100, 0x000001b3);
      h = (h ^ upscaler_corner_word(p->cy[i])) * U64(0x00000100, 0x000001b3);
   }
   return h;
}

static bool upscaler_fits(const rdp_upscaler_range_t *range,
      unsigned w, unsigned h, unsigned factor)
{
   w *= factor;
   h *= factor;
   return w >= range->min_width && w <= range->max_width
      && h >= range->min_height && h <= range->max_height;
}

unsigned rdp_upscaler_factor(const rdp_upscaler_range_t *range,
      unsigned w, unsigned h, unsigned current,
      unsigned current_w, unsigned current_h)
{
   unsigned best = 0;
   unsigned best_distance = 0;
   unsigned factor;

   if (current && !upscaler_fits(range, w, h, current))
      current = 0;
   if (current && w == current_w && h == current_h)
      return current;
   for (factor = 1; factor <= 8; factor *= 2)
   {
      unsigned width = w * factor;
      unsigned distance;
      if (!upscaler_fits(range, w, h, factor))
         continue;
      distance = width > range->want_width ? width - range->want_width
                                           : range->want_width - width;
      if (!best || distance <= best_distance)
      {
         best          = factor;
         best_distance = distance;
      }
   }
   return best > current ? best : current;
}

uint64_t rdp_upscaler_hash_init(void)
{
   return U64(0xcbf29ce4, 0x84222325);
}

uint64_t rdp_upscaler_hash(uint64_t h, uint32_t word)
{
   unsigned i;
   for (i = 0; i < 4; i++)
   {
      h ^= (word >> (i * 8)) & 0xff;
      h *= U64(0x00000100, 0x000001b3);
   }
   return h;
}

/* Halton (2, 3), the sequence DLSS's own samples use */
static float upscaler_halton(unsigned index, unsigned base)
{
   float r = 0.0f;
   float f = 1.0f;
   for (index++; index > 0; index /= base)
   {
      f /= (float)base;
      r += f * (float)(index % base);
   }
   return r;
}

static int32_t upscaler_offset(int32_t value, double delta)
{
   int32_t d = (int32_t)floor(delta + 0.5);
   return (int32_t)((uint32_t)value + (uint32_t)d);
}

void rdp_upscaler_ground(rdp_upscaler_vertex_t *v, unsigned width, unsigned height)
{
   memset(v, 0, 3 * sizeof(*v));
   /* (behind all of them: that depth is not kept, but says what hid it) */
   v[0].z = v[1].z = v[2].z = 1.0f;
   v[1].x = 2.0f * (float)width;
   v[2].y = 2.0f * (float)height;
}

unsigned rdp_upscaler_bars(const float *scene, unsigned width, unsigned height,
      rdp_upscaler_bar_t bars[4])
{
   unsigned i, count = 0;
   for (i = 0; i < 4; i++)
   {
      /* (a pixel some of the scene is in is the scene's) */
      const double size = (i & 1) ? (double)height : (double)width;
      const double edge = i < 2 ? floor(scene[i] + 1.0 / 64.0) : ceil(scene[i] - 1.0 / 64.0);
      rdp_upscaler_bar_t *b = &bars[count];
      b->x0 = b->y0 = 0;
      b->x1 = (int32_t)width;
      b->y1 = (int32_t)height;
      if (i < 2 ? edge <= 0.0 : edge >= size)
         continue;
      switch (i)
      {
         case 0: b->x1 = (int32_t)(edge < size ? edge : size); break;
         case 1: b->y1 = (int32_t)(edge < size ? edge : size); break;
         case 2: b->x0 = (int32_t)(edge > 0.0 ? edge : 0.0); break;
         default: b->y0 = (int32_t)(edge > 0.0 ? edge : 0.0); break;
      }
      count++;
   }
   return count;
}

rdp_upscaler_t *rdp_upscaler_new(void)
{
   rdp_upscaler_t *u = (rdp_upscaler_t*)calloc(1, sizeof(*u));
   if (!u)
      return NULL;
   u->color_size_log2 = -1;
   u->jitter_phase    = 8;
   u->reset_pending   = true;
   return u;
}

void rdp_upscaler_free(rdp_upscaler_t *u)
{
   unsigned i;
   if (!u)
      return;
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      free(u->records[i].prims);
      free(u->records[i].away);
      upscaler_table_free(&u->records[i].ordinals);
   }
   free(u->spare);
   free(u->spare_away);
   free(u->places);
   free(u->kin_places);
   upscaler_table_free(&u->kin_table);
   upscaler_table_free(&u->kin_ranks);
   upscaler_table_free(&u->prev_table);
   upscaler_table_free(&u->prev_exact);
   upscaler_table_free(&u->prev_texels);
   upscaler_table_free(&u->view_votes);
   upscaler_table_free(&u->lit);
   free(u->vertices);
   free(u->draws);
   free(u->strays);
   free(u->cells);
   free(u);
}

bool rdp_upscaler_reserve(rdp_upscaler_t *u, unsigned triangles)
{
   unsigned i;
   bool ok = true;
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      upscaler_record_t *rec = &u->records[i];
      ok = upscaler_grow((void**)&rec->prims, &rec->cap_prims, triangles, sizeof(*rec->prims)) && ok;
      ok = upscaler_grow((void**)&rec->away, &rec->cap_away, triangles, sizeof(*rec->away)) && ok;
      ok = upscaler_table_reserve(&rec->ordinals, triangles) && ok;
   }
   ok = upscaler_grow((void**)&u->spare, &u->cap_spare, triangles, sizeof(*u->spare)) && ok;
   ok = upscaler_grow((void**)&u->spare_away, &u->cap_spare_away, triangles, sizeof(*u->spare_away)) && ok;
   ok = upscaler_grow((void**)&u->places, &u->cap_places, triangles, sizeof(*u->places)) && ok;
   ok = upscaler_grow((void**)&u->kin_places, &u->cap_kin_places, triangles, sizeof(*u->kin_places)) && ok;
   ok = upscaler_table_reserve(&u->prev_table, triangles) && ok;
   ok = upscaler_table_reserve(&u->prev_exact, triangles) && ok;
   ok = upscaler_table_reserve(&u->prev_texels, triangles) && ok;
   ok = upscaler_table_reserve(&u->view_votes, triangles) && ok;
   ok = upscaler_table_reserve(&u->lit, triangles * 2) && ok;
   ok = upscaler_grow((void**)&u->cells, &u->cap_cells, triangles * 2, sizeof(*u->cells)) && ok;
   ok = upscaler_grow((void**)&u->strays, &u->cap_strays, triangles, sizeof(*u->strays)) && ok;
   ok = upscaler_grow((void**)&u->vertices, &u->cap_vertices, triangles * UPSCALER_FAN, sizeof(*u->vertices)) && ok;
   ok = upscaler_grow((void**)&u->draws, &u->cap_draws, triangles, sizeof(*u->draws)) && ok;
   return ok;
}

static void upscaler_forget(rdp_upscaler_t *u)
{
   unsigned i;
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      u->records[i].used      = false;
      u->records[i].num_prims = 0;
   }
   u->num_places    = 0;
   u->prev          = NULL;
   u->prev_count    = 0;
   memset(u->view_known, 0, sizeof(u->view_known));
   u->prev_record   = NULL;
   upscaler_table_clear(&u->prev_table);
   upscaler_table_clear(&u->prev_exact);
   upscaler_table_clear(&u->prev_texels);
   u->shown_serial  = 0;
   u->shown_sum     = 0;
   u->num_marks     = 0;
   u->went_back     = false;
   u->jitter_index  = 0;
   u->drawing       = NULL;
   u->reset_pending = true;
}

void rdp_upscaler_configure(rdp_upscaler_t *u, bool enable,
      unsigned jitter_phase, bool reset)
{
   if (enable != u->active || reset)
      upscaler_forget(u);
   u->active       = enable;
   u->jitter_phase = jitter_phase ? jitter_phase : 1;
}

bool rdp_upscaler_is_active(const rdp_upscaler_t *u)
{
   return u->active;
}

void rdp_upscaler_set_scissor(rdp_upscaler_t *u, float left, float top, float right, float bottom)
{
   if (!u)
      return;
   u->scissor[0] = left;
   u->scissor[1] = top;
   u->scissor[2] = right;
   u->scissor[3] = bottom;
}

void rdp_upscaler_set_color_image(rdp_upscaler_t *u, uint32_t addr,
      uint32_t stride, int size_log2)
{
   if (!u)
      return;
   u->color_addr      = addr;
   u->color_stride    = stride;
   u->color_size_log2 = size_log2;
   u->drawing         = NULL;
}

static bool upscaler_origin_in(const upscaler_origin_t *o, uint32_t addr,
      uint32_t stride, unsigned size_log2)
{
   return o->stride == stride && o->size_log2 == size_log2
      && o->addr >= addr
      && o->addr - addr < ((stride << size_log2) * UPSCALER_ORIGIN_LINES);
}

/* Drawn where no record is kept, down to where the scissor ends */
static void upscaler_draw_aside(rdp_upscaler_t *u)
{
   const unsigned size  = u->color_size_log2 > 0 ? (unsigned)u->color_size_log2 : 0;
   const uint32_t lines = u->scissor[3] > 0.0f && u->scissor[3] < 1024.0f ? (uint32_t)u->scissor[3] + 1 : 1024;
   if (     u->color_addr < u->shown_end
         && u->color_addr + ((u->color_stride * lines) << size) > u->shown_start)
      u->drawn_aside++;
}

/* @rec, the frame shown before, is drawn into again: its triangles stay
 * that, and it takes the spare room */
static void upscaler_leave_before(rdp_upscaler_t *u, upscaler_record_t *rec)
{
   upscaler_prim_t *prims = rec->prims;
   unsigned cap           = rec->cap_prims;
   upscaler_away_t *away  = rec->away;
   unsigned cap_away      = rec->cap_away;
   rec->prims        = u->spare;
   rec->cap_prims    = u->cap_spare;
   u->spare          = prims;
   u->cap_spare      = cap;
   rec->away         = u->spare_away;
   rec->cap_away     = u->cap_spare_away;
   u->spare_away     = away;
   u->cap_spare_away = cap_away;
   u->prev_record    = NULL;
}

/* The record of the frame being drawn into the color image, when the
 * VI shows that framebuffer; a frame starts with its first triangle
 * after the framebuffer was last shown */
static upscaler_record_t *upscaler_record_for_draw(rdp_upscaler_t *u)
{
   unsigned i;
   bool shown = false;
   upscaler_record_t *rec = NULL;
   unsigned size_log2;

   if (!u || !u->active || u->ignoring)
      return NULL;
   if (u->color_size_log2 < 1)
   {
      upscaler_draw_aside(u);
      return NULL;
   }
   if (u->drawing)
      return u->drawing;

   size_log2 = (unsigned)u->color_size_log2;
   for (i = 0; i < u->num_origins && !shown; i++)
      shown = upscaler_origin_in(&u->origins[i], u->color_addr,
            u->color_stride, size_log2);
   if (!shown)
   {
      upscaler_draw_aside(u);
      return NULL;
   }

   for (i = 0; i < UPSCALER_RECORDS && !rec; i++)
   {
      upscaler_record_t *r = &u->records[i];
      if (r->used && r->addr == u->color_addr
            && r->stride == u->color_stride && r->size_log2 == size_log2)
         rec = r;
   }
   if (!rec)
   {
      /* an unused record, else the one shown longest ago */
      for (i = 0; i < UPSCALER_RECORDS; i++)
      {
         upscaler_record_t *r = &u->records[i];
         if (!r->used)
         {
            rec = r;
            break;
         }
         if (!rec || r->serial < rec->serial)
            rec = r;
      }
      rec->used = false;
   }

   if (!rec->used || rec->shown)
   {
      unsigned j      = u->jitter_index++ % u->jitter_phase;
      if (u->prev_record == rec)
         upscaler_leave_before(u, rec);
      rec->num_prims  = 0;
      rec->num_away   = 0;
      upscaler_table_clear(&rec->ordinals);
      rec->serial     = ++u->serial;
      rec->addr       = u->color_addr;
      rec->stride     = u->color_stride;
      rec->size_log2  = size_log2;
      rec->jitter_x   = upscaler_halton(j, 2) - 0.5f;
      rec->jitter_y   = upscaler_halton(j, 3) - 0.5f;
      rec->used       = true;
      rec->shown      = false;
      rec->num_parts  = 0;
      rec->view[0]    = rec->view[1] = UPSCALER_VIEW_OPEN;
      rec->view[2]    = rec->view[3] = -UPSCALER_VIEW_OPEN;
   }

   u->drawing = rec;
   return rec;
}

/* @view with @more in it: left, top, right, bottom; empty where it ends
 * before it starts */
static void upscaler_view_add(float *view, const float *more)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      if (more[i] < view[i])
         view[i] = more[i];
      if (more[2 + i] > view[2 + i])
         view[2 + i] = more[2 + i];
   }
}

/* The part of the screen the scissor @of is, one of @rec's: UPSCALER_PARTS for
 * none */
static uint32_t upscaler_part_of(upscaler_record_t *rec, const float *of)
{
   unsigned i, k;
   for (i = 0; i < rec->num_parts; i++)
   {
      for (k = 0; k < 4; k++)
         if (fabsf(rec->parts[i][k] - of[k]) > UPSCALER_PART_ALIKE)
            break;
      if (k == 4)
         return i;
   }
   if (i < UPSCALER_PARTS)
      memcpy(rec->parts[rec->num_parts++], of, sizeof(rec->parts[0]));
   return i;
}

static upscaler_prim_t *upscaler_add_prim(const rdp_upscaler_t *u, upscaler_record_t *rec,
      uint64_t signature, uint64_t kind, unsigned flags)
{
   upscaler_prim_t *p;
   uint32_t *count;
   if (rec->num_prims >= UPSCALER_MAX_PRIMS
         || !upscaler_grow((void**)&rec->prims, &rec->cap_prims,
            rec->num_prims + 1, sizeof(*rec->prims)))
      return NULL;
   p            = &rec->prims[rec->num_prims];
   p->signature = signature;
   p->kind      = kind;
   p->colors[0] = u->colors[0];
   p->colors[1] = u->colors[1];
   p->shade_taken = u->shade_taken;
   p->flags     = flags;
   p->ordinal   = 0;
   p->writer    = 0;
   p->texels    = 0;
   p->picture   = 0;
   p->mixed     = false;
   p->kin       = 0;
   p->part      = UPSCALER_PARTS;
   p->stayed    = false;
   p->gone      = false;
   p->owed[0]   = 0.0;
   p->owed[1]   = 0.0;
   /* (what depth has a say in is the scene) */
   if (!(flags & RDP_UPSCALER_RECT) && (flags & (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE)))
   {
      upscaler_view_add(rec->view, u->scissor);
      p->part = upscaler_part_of(rec, u->scissor);
   }
   if (!(flags & RDP_UPSCALER_RECT) || signature)
   {
      if (!(count = upscaler_table_get(&rec->ordinals, signature)))
         return NULL;
      /* (the halves of one have its place) */
      if ((flags & RDP_UPSCALER_SECOND_HALF) && *count)
         p->ordinal = *count - 1;
      else
         p->ordinal = (*count)++;
   }
   rec->num_prims++;
   return p;
}

/* The RDP's depth, 0 to 1: a viewport's farthest, G_MAXZ less one, is at
 * 1022 of 1024. (1 less this is as one over how far away it is, and that is
 * little for most of a scene.) */
static float upscaler_depth(double z)
{
   z *= 1024.0 / 1022.0 / 2147483648.0;
   if (z < 0.0)
      return 0.0f;
   if (z > 1.0)
      return 1.0f;
   return (float)z;
}

/* Where the edges x = x0 + (y - y0) * dx0 and x = x1 + (y - y1) * dx1
 * cross (x 16.15, y in quarter lines, slopes per quarter line), in native
 * lines; @fallback when they hardly do */
static double upscaler_cross(double x0, double y0, double dx0,
      double x1, double y1, double dx1, double fallback)
{
   double y;
   if (dx0 == dx1)
      return fallback;
   y = (x1 - x0 + y0 * dx0 - y1 * dx1) / (dx0 - dx1) / 4.0;
   if (y < fallback - 4096.0 || y > fallback + 4096.0)
      return fallback;
   return y;
}

/* Whether two edges, @apart at a triangle's end and coming together by @closes
 * a quarter line on past it, are at one point there: they are within a quarter
 * line. Those of an end that is flat are not. */
static bool upscaler_pointed(double apart, double closes)
{
   return fabs(apart) < 1.0 || (apart * closes > 0.0 && fabs(apart) <= fabs(closes));
}

/* Where a side of a triangle that was at @from goes, moved @by: no further in
 * than the scissor's, at @low and @high, when it was there or past it. The
 * scenery was cut there, and what is behind it would be seen beside it. */
static double upscaler_side(double from, double by, double low, double high)
{
   const double to = from + by;
   if (high > low)
   {
      if (from <= low && to > low)
         return low;
      if (from >= high && to < high)
         return high;
   }
   return to;
}

/* Moves @tri by the jitter, in render pixels: moving it down by dy
 * moves each edge along its slope; the attributes, anchored at the
 * major edge, follow it. The line it bends at goes with them, by the
 * quarter lines it can be in: the flat edge to a spike's tip went on past
 * the tip, and drew a line there. So do those it starts and ends at: it was
 * cut at where it had started, and what is above it had gone up from there,
 * so that a line of what is behind was between the two. At a point its edges
 * end it where they meet, and it may go on as far as they do; a flat end is
 * where the raster can have it, which is one place for what is on either
 * side of it. One at the edge of @scissor stays there, and so does an upright
 * side. */
static void upscaler_jitter_triangle(rdp_upscaler_triangle_t *tri,
      float jitter_x, float jitter_y, unsigned scale, const float scissor[4])
{
   /* (xh and xm are those of the line it starts in, which the raster has in
    * 28 bits) */
   const double most = 134217728.0;
   const int32_t base = tri->yh & ~3;
   const double dxh = (double)tri->dxhdy, dxm = (double)tri->dxmdy, dxl = (double)tri->dxldy;
   const bool bends = tri->ym > tri->yh && tri->ym < tri->yl;
   const double left = (double)scissor[0] * 32768.0, right = (double)scissor[2] * 32768.0;
   const double above = (double)scissor[1] * 4.0, below = (double)scissor[3] * 4.0;
   double dx, dy, top, bottom, first, major;
   int32_t down, yh, ym, yl, lines;
   unsigned i;
   if (jitter_x == 0.0f && jitter_y == 0.0f)
      return;
   dx      = (double)jitter_x / (double)scale;
   dy      = (double)jitter_y / (double)scale;
   /* (the raster has @scale lines to one of those, from its start on: the
    * one or the other side of the bend goes past it the less) */
   down    = (int32_t)floor(dy * 4.0);
   if (dy * 4.0 - (double)down > (double)(scale - 1) / (double)(2 * scale))
      down++;
   yh      = tri->yh;
   ym      = tri->ym + (bends ? down : 0);
   yl      = tri->yl;
   if (tri->yl > tri->yh)
   {
      /* how far the other edge is from the major one where it starts, and
       * where it ends */
      top    = tri->ym > tri->yh
         ? (double)tri->xm - (double)tri->xh + (double)(tri->yh - base) * (dxm - dxh)
         : (double)tri->xl + (double)(tri->yh - tri->ym) * dxl - (double)tri->xh - (double)(tri->yh - base) * dxh;
      bottom = tri->ym < tri->yl
         ? (double)tri->xl + (double)(tri->yl - tri->ym) * dxl - (double)tri->xh - (double)(tri->yl - base) * dxh
         : (double)tri->xm - (double)tri->xh + (double)(tri->yl - base) * (dxm - dxh);
      if (!upscaler_pointed(top, (tri->ym > tri->yh ? dxm : dxl) - dxh))
         yh = (int32_t)upscaler_side((double)yh, (double)down, above, below);
      else if (dy < 0.0)
         yh += (int32_t)floor(dy * 4.0);
      if (!upscaler_pointed(bottom, dxh - (tri->ym < tri->yl ? dxl : dxm)))
         yl = (int32_t)upscaler_side((double)yl, (double)down, above, below);
      else if (dy > 0.0)
         yl += (int32_t)ceil(dy * 4.0);
      /* the line it starts in, where the edges and the attributes are */
      lines  = (yh >> 2) - (tri->yh >> 2);
      first  = (double)lines * 4.0;
      if (     yh >= yl || yh < -8192 || yl > 8191
            || (lines && (fabs((double)tri->xh + first * dxh) >= most || fabs((double)tri->xm + first * dxm) >= most)))
      {
         yh    = tri->yh;
         yl    = tri->yl;
         lines = 0;
      }
      if (lines)
      {
         tri->xh = upscaler_offset(tri->xh, first * dxh);
         tri->xm = upscaler_offset(tri->xm, first * dxm);
         for (i = 0; i < 8; i++)
            tri->attr[i] = upscaler_offset(tri->attr[i], (double)lines * (double)tri->attr_de[i]);
      }
      /* (one of but one edge on that side has it from its start, or to its
       * end) */
      if (tri->ym <= tri->yh || ym < yh)
         ym = yh;
      else if (tri->ym >= tri->yl || ym > yl)
         ym = yl;
   }
   major = dx * 32768.0;
   if (tri->dxhdy)
      tri->xh = upscaler_offset(tri->xh, major - 4.0 * dy * dxh);
   else
   {
      const double from = (double)tri->xh;
      major   = upscaler_side(from, major, left, right) - from;
      tri->xh = upscaler_offset(tri->xh, major);
   }
   if (tri->dxmdy)
      tri->xm = upscaler_offset(tri->xm, dx * 32768.0 - 4.0 * dy * dxm);
   else
      tri->xm = upscaler_offset(0, upscaler_side((double)tri->xm, dx * 32768.0, left, right));
   if (tri->dxldy)
      tri->xl = upscaler_offset(tri->xl, dx * 32768.0 + ((double)(ym - tri->ym) - 4.0 * dy) * dxl);
   else
      tri->xl = upscaler_offset(0, upscaler_side((double)tri->xl, dx * 32768.0, left, right));
   tri->yh = yh;
   tri->ym = ym;
   tri->yl = yl;
   for (i = 0; i < 8; i++)
      /* (they are those at the major edge, which may have stayed) */
      tri->attr[i] = upscaler_offset(tri->attr[i],
            (major / 32768.0 - dx) * (double)tri->attr_dx[i] - dy * (double)tri->attr_de[i]);
}

/* The jitter of the frame being drawn: of the record in progress, else
 * the one the next record takes */
static void upscaler_frame_jitter(const rdp_upscaler_t *u,
      float *jitter_x, float *jitter_y)
{
   unsigned i, j;
   const upscaler_record_t *rec = NULL;
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      const upscaler_record_t *r = &u->records[i];
      if (r->used && !r->shown && (!rec || r->serial > rec->serial))
         rec = r;
   }
   if (rec)
   {
      *jitter_x = rec->jitter_x;
      *jitter_y = rec->jitter_y;
      return;
   }
   j         = u->jitter_index % u->jitter_phase;
   *jitter_x = upscaler_halton(j, 2) - 0.5f;
   *jitter_y = upscaler_halton(j, 3) - 0.5f;
}

/* Whether the color image is laid out like the framebuffer the VI shows:
 * an image drawn in its screen space (a z-buffer written as a color
 * image to mask a shadow, a scene drawn aside and copied) */
static bool upscaler_screen_image(const rdp_upscaler_t *u)
{
   return u->num_origins != 0
      && u->origins[0].stride == u->color_stride
      && u->origins[0].size_log2 == (unsigned)u->color_size_log2;
}

void rdp_upscaler_triangle(rdp_upscaler_t *u, rdp_upscaler_triangle_t *tri,
      uint64_t signature, unsigned flags, int32_t prim_z, unsigned scale)
{
   unsigned i;
   upscaler_prim_t *p;
   upscaler_record_t *rec = upscaler_record_for_draw(u);

   if (!rec)
   {
      /* Drawn with the frame's jitter, as the frame's draws meet it
       * through the depth test or a copy; not kept, as it is not shown */
      if (u && u->active && u->color_size_log2 >= 1 && upscaler_screen_image(u))
      {
         float jitter_x, jitter_y;
         upscaler_frame_jitter(u, &jitter_x, &jitter_y);
         upscaler_jitter_triangle(tri, jitter_x, jitter_y, scale, u->scissor);
      }
      return;
   }

   if ((p = upscaler_add_prim(u, rec, signature, u->kind, flags & ~RDP_UPSCALER_RECT)))
   {
      /* the major (h) edge runs from yh to yl, the mid (m) one from yh
       * to ym, the low (l) one from ym to yl */
      double base = (double)(tri->yh & ~3);
      double yh   = (double)tri->yh / 4.0;
      double ym   = (double)tri->ym / 4.0;
      double yl   = (double)tri->yl / 4.0;
      double line = floor(yh);
      double xh   = (double)tri->xh,    xm   = (double)tri->xm,    xl   = (double)tri->xl;
      double dxh  = (double)tri->dxhdy, dxm  = (double)tri->dxmdy, dxl  = (double)tri->dxldy;
      double y[UPSCALER_OUTLINE], x[UPSCALER_OUTLINE], edge, cy;

#define UPSCALER_H(yy) ((xh + ((yy) * 4.0 - base) * dxh) / 32768.0)
#define UPSCALER_M(yy) ((xm + ((yy) * 4.0 - base) * dxm) / 32768.0)
#define UPSCALER_L(yy) ((xl + ((yy) * 4.0 - (double)tri->ym) * dxl) / 32768.0)
      y[0] = yh; x[0] = UPSCALER_H(yh);
      y[1] = yh; x[1] = UPSCALER_M(yh);
      y[2] = ym; x[2] = UPSCALER_M(ym);
      y[3] = ym; x[3] = UPSCALER_L(ym);
      y[4] = yl; x[4] = UPSCALER_L(yl);
      y[5] = yl; x[5] = UPSCALER_H(yl);

      /* the corners: where the edges meet, beyond the outline when the
       * triangle was cut short */
      cy       = ym > yh ? upscaler_cross(xh, base, dxh, xm, base, dxm, yh) : yh;
      p->cx[0] = (float)UPSCALER_H(cy);
      p->cy[0] = (float)cy;
      p->cx[1] = (float)x[3];
      p->cy[1] = (float)ym;
      cy       = yl > ym ? upscaler_cross(xh, base, dxh, xl, (double)tri->ym, dxl, yl) : yl;
      p->cx[2] = (float)UPSCALER_H(cy);
      p->cy[2] = (float)cy;

      /* With coverage antialiasing (and in fill and copy cycles) the
       * RDP fills a row's pixels from the leftmost to the rightmost an
       * edge reaches over its sub-scanlines, the pixels it only grazes
       * included, and a row any sub-scanline of which is inside: each
       * edge moves out by half a pixel plus half its slope, the top and
       * bottom out by half a row. Without, it fills the pixels whose top
       * left corner is inside, where the pass samples their centres:
       * the outline moves by half a pixel right and down. */
      if (!(flags & RDP_UPSCALER_ANY_COVERAGE))
      {
         for (i = 0; i < UPSCALER_OUTLINE; i++)
         {
            p->grow_x[i] = 0.5f;
            p->grow_y[i] = 0.5f;
         }
      }
      else
      {
         double mid   = (yh + yl) / 2.0;
         double other = mid < ym ? UPSCALER_M(mid) : UPSCALER_L(mid);
         double side  = UPSCALER_H(mid) <= other ? -1.0 : 1.0;
         double kh    = dxh * 4.0 / 32768.0;
         double km    = dxm * 4.0 / 32768.0;
         double kl    = dxl * 4.0 / 32768.0;
         double k[UPSCALER_OUTLINE], out[UPSCALER_OUTLINE], up[UPSCALER_OUTLINE];
         k[0] = kh; out[0] =  side; up[0] = -0.5;
         k[1] = km; out[1] = -side; up[1] = -0.5;
         k[2] = km; out[2] = -side; up[2] =  0.0;
         k[3] = kl; out[3] = -side; up[3] =  0.0;
         k[4] = kl; out[4] = -side; up[4] =  0.5;
         k[5] = kh; out[5] =  side; up[5] =  0.5;
         for (i = 0; i < UPSCALER_OUTLINE; i++)
         {
            p->grow_x[i] = (float)(out[i] * (0.5 + 0.5 * fabs(k[i])) + k[i] * up[i]);
            p->grow_y[i] = (float)up[i];
         }
      }

      for (i = 0; i < UPSCALER_OUTLINE; i++)
      {
         double z = (double)prim_z;
         edge     = UPSCALER_H(y[i]);
         p->x[i]  = (float)x[i];
         p->y[i]  = (float)y[i];
         if (!(flags & RDP_UPSCALER_DEPTH_CONSTANT))
            z = (double)tri->attr[7]
               + (double)tri->attr_de[7] * (y[i] - line)
               + (double)tri->attr_dx[7] * (x[i] - edge);
         p->z[i]  = upscaler_depth(z);
      }

      /* The attributes step down the major edge, then across the line */
      for (i = 0; i < 7; i++)
      {
         double a  = (double)tri->attr[i];
         double dx = (double)tri->attr_dx[i];
         double dy = (double)tri->attr_de[i] - dx * dxh * 4.0 / 32768.0;
         p->plane[i][1] = dx;
         p->plane[i][2] = dy;
         p->plane[i][0] = a - dx * xh / 32768.0 - dy * line;
      }
#undef UPSCALER_H
#undef UPSCALER_M
#undef UPSCALER_L
   }

   upscaler_jitter_triangle(tri, rec->jitter_x, rec->jitter_y, scale, u->scissor);
}

void rdp_upscaler_set_writer(rdp_upscaler_t *u, uint32_t writer)
{
   upscaler_record_t *rec = u ? u->drawing : NULL;
   unsigned i;
   if (!rec)
      return;
   /* (a record begun again since) */
   if (rec->num_named > rec->num_prims)
      rec->num_named = 0;
   for (i = rec->num_named; i < rec->num_prims; i++)
      rec->prims[i].writer = writer;
   rec->num_named = rec->num_prims;
}

void rdp_upscaler_set_blended(rdp_upscaler_t *u, bool flat)
{
   upscaler_record_t *rec = u ? u->drawing : NULL;
   upscaler_prim_t *p     = rec && rec->num_prims ? &rec->prims[rec->num_prims - 1] : NULL;
   if (p && (p->flags & RDP_UPSCALER_RECT))
      p->flags |= flat ? RDP_UPSCALER_TRANSLUCENT | UPSCALER_FLAT : RDP_UPSCALER_TRANSLUCENT;
}

/* Whether one of the four things a combiner takes, @a, @b, @c and @d, is
 * @which: 3 the primitive's colour, 4 the shade, 5 the environment's */
#define UPSCALER_TAKES(a, b, c, d, which) \
   (((a) & 15) == (which) || ((b) & 15) == (which) || ((c) & 31) == (which) || ((d) & 7) == (which))

void rdp_upscaler_set_colors(rdp_upscaler_t *u, const uint32_t *combine, bool two_cycles, uint32_t prim, uint32_t env)
{
   const uint32_t hi = combine[0], lo = combine[1];
   unsigned i;
   if (!u)
      return;
   for (i = 0; i < 3; i++)
   {
      const uint32_t which = 3 + i;
      /* (as the multiplier, the alpha alone) */
      const uint32_t alpha = 10 + i;
      uint32_t mask        = 0;
      if (UPSCALER_TAKES(hi >> 5, lo >> 24, hi, lo >> 6, which)
            || (two_cycles && UPSCALER_TAKES(hi >> 20, lo >> 28, hi >> 15, lo >> 15, which)))
         mask |= 0xffffff00u;
      if (UPSCALER_TAKES((lo >> 21) & 7, (lo >> 3) & 7, (lo >> 18) & 7, lo, which) || (hi & 31) == alpha
            || (two_cycles && (UPSCALER_TAKES((hi >> 12) & 7, (lo >> 12) & 7, (hi >> 9) & 7, lo >> 9, which)
                  || ((hi >> 15) & 31) == alpha)))
         mask |= 0xffu;
      if (i == 1)
         u->shade_taken = mask;
      else
         u->colors[i / 2] = (i ? env : prim) & mask;
   }
}

void rdp_upscaler_set_shade(rdp_upscaler_t *u, const uint32_t *shade)
{
   if (!u)
      return;
   memcpy(u->shade, shade, sizeof(u->shade));
   u->shade_given = true;
}

/* The most a byte of @a is from that of @b */
static unsigned upscaler_bytes_apart(uint32_t a, uint32_t b)
{
   unsigned k, most = 0;
   for (k = 0; k < 32 && a != b; k += 8)
   {
      const int now = (int)((a >> k) & 0xff), was = (int)((b >> k) & 0xff);
      const unsigned d = (unsigned)(now > was ? now - was : was - now);
      if (d > most)
         most = d;
   }
   return most;
}

/* How far, of 255, the shade @p takes is from what it was on @q, a middle
 * of it: at @x, @y now, @was_x, @was_y then, in native pixels, of one of the
 * RDP's; of its vertices, @perm's of @q, of one given by those */
static unsigned upscaler_shade_apart(const upscaler_prim_t *p, const upscaler_prim_t *q, const unsigned *perm,
      double x, double y, double was_x, double was_y)
{
   const uint32_t taken = p->shade_taken & q->shade_taken;
   unsigned i, sum = 0;
   double most = 0.0;
   if (!taken)
      return 0;
   if (p->flags & UPSCALER_VERTICES)
   {
      if (!(q->flags & UPSCALER_VERTICES))
         return 0;
      for (i = 0; i < 3; i++)
         sum += upscaler_bytes_apart(p->shade[i] & taken, q->shade[perm[i]] & taken);
      return sum / 3;
   }
   if ((q->flags & UPSCALER_VERTICES) || !(p->flags & q->flags & RDP_UPSCALER_SHADED))
      return 0;
   for (i = 0; i < 4; i++)
      if ((taken >> (24 - 8 * i)) & 0xff)
      {
         /* (16.16) */
         double now = (p->plane[i][0] + p->plane[i][1] * x + p->plane[i][2] * y) / 65536.0;
         double was = (q->plane[i][0] + q->plane[i][1] * was_x + q->plane[i][2] * was_y) / 65536.0;
         now  = now < 0.0 ? 0.0 : now > 255.0 ? 255.0 : now;
         was  = was < 0.0 ? 0.0 : was > 255.0 ? 255.0 : was;
         now -= was;
         if (fabs(now) > most)
            most = fabs(now);
      }
   return (unsigned)most;
}

/* How much of another colour @p is than @q, which it was, in
 * rdp_upscaler_vertex_t's levels: from an eighth of 64 on, all. @shade: as
 * upscaler_shade_apart has it. */
static uint32_t upscaler_fade(const upscaler_prim_t *p, const upscaler_prim_t *q, unsigned shade)
{
   unsigned i, most = shade;
   for (i = 0; i < 2; i++)
   {
      const unsigned d = upscaler_bytes_apart(p->colors[i], q->colors[i]);
      if (d > most)
         most = d;
   }
   if (most >= 8)
      return RDP_UPSCALER_FADE_LEVELS << RDP_UPSCALER_FADE_SHIFT;
   return ((most * RDP_UPSCALER_FADE_LEVELS + 7) / 8) << RDP_UPSCALER_FADE_SHIFT;
}

void rdp_upscaler_set_kind(rdp_upscaler_t *u, uint64_t kind)
{
   if (u)
      u->kind = kind;
}

void rdp_upscaler_set_texture(rdp_upscaler_t *u, const rdp_upscaler_texture_t *texture)
{
   unsigned i, k;
   upscaler_prim_t *p;
   upscaler_record_t *rec = u ? u->drawing : NULL;
   if (!rec || !rec->num_prims)
      return;
   p = &rec->prims[rec->num_prims - 1];
   if ((p->flags & RDP_UPSCALER_RECT) || !(p->flags & RDP_UPSCALER_TEXTURED))
      return;
   if (p->flags & UPSCALER_VERTICES)
   {
      if (!texture->st)
         return;
      /* (by the weights of its vertices over w) */
      for (i = 0; i < 2; i++)
         for (k = 0; k < 3; k++)
            p->plane[2 + i][k] = texture->st[i] * p->plane[6][k]
               + (texture->st[2 + i] - texture->st[i]) * p->plane[4][k]
               + (texture->st[4 + i] - texture->st[i]) * p->plane[5][k];
      p->picture = 2;
   }
   else
      p->picture = 4;
   p->mixed = texture->mixed;
   for (i = 0; i < 2; i++)
   {
      p->start[i]        = texture->start[i];
      p->period[i]       = texture->period[i];
      p->other_start[i]  = (float)texture->other_start[i];
      p->other_period[i] = (float)texture->other_period[i];
   }
}

void rdp_upscaler_rectangle_corners(rdp_upscaler_t *u, float x0, float y0,
      float x1, float y1, uint64_t signature)
{
   rdp_upscaler_rectangle_image(u, x0, y0, x1, y1, signature, 0, NULL);
}

void rdp_upscaler_rectangle_image(rdp_upscaler_t *u, float x0, float y0,
      float x1, float y1, uint64_t signature, uint64_t image,
      const float *window)
{
   upscaler_prim_t *p;
   upscaler_record_t *rec = upscaler_record_for_draw(u);
   if (!rec || !(p = upscaler_add_prim(u, rec, signature, u->kind, RDP_UPSCALER_RECT)))
      return;
   memset(p->x, 0, sizeof(p->x));
   memset(p->y, 0, sizeof(p->y));
   memset(p->z, 0, sizeof(p->z));
   memset(p->grow_x, 0, sizeof(p->grow_x));
   memset(p->grow_y, 0, sizeof(p->grow_y));
   p->x[0]  = x0;
   p->y[0]  = y0;
   p->x[1]  = x1;
   p->y[1]  = y1;
   /* (what a match pairs up) */
   p->cx[0] = x0;
   p->cy[0] = y0;
   p->cx[1] = x1;
   p->cy[1] = y0;
   p->cx[2] = x1;
   p->cy[2] = y1;
   if (window && image)
   {
      p->texels = (uint32_t)(image ^ (image >> 32));
      p->plane[0][0] = window[0];
      p->plane[0][1] = window[2];
      p->plane[1][0] = window[1];
      p->plane[1][1] = window[3];
   }
}

void rdp_upscaler_rectangle(rdp_upscaler_t *u, uint32_t xh, uint32_t yh,
      uint32_t xl, uint32_t yl, uint64_t signature)
{
   rdp_upscaler_rectangle_corners(u, (float)xh / 4.0f, (float)yh / 4.0f,
         (float)xl / 4.0f, (float)yl / 4.0f, signature);
}

void rdp_upscaler_triangle_culled(rdp_upscaler_t *u, const float *xyz,
      uint64_t signature, uint32_t texels)
{
   upscaler_record_t *rec = upscaler_record_for_draw(u);
   uint32_t *count        = rec ? upscaler_table_get(&rec->ordinals, signature) : NULL;
   if (!count)
      return;
   if (     xyz && rec->num_away < UPSCALER_MAX_PRIMS
         && upscaler_grow((void**)&rec->away, &rec->cap_away, rec->num_away + 1, sizeof(*rec->away)))
   {
      upscaler_away_t *a = &rec->away[rec->num_away++];
      unsigned i;
      a->signature = signature;
      a->ordinal   = *count;
      a->texels    = texels;
      for (i = 0; i < 3; i++)
      {
         a->cx[i] = xyz[3 * i];
         a->cy[i] = xyz[3 * i + 1];
      }
   }
   (*count)++;
}

bool rdp_upscaler_draw_jitter(rdp_upscaler_t *u, float *jitter_x, float *jitter_y)
{
   upscaler_record_t *rec = upscaler_record_for_draw(u);
   *jitter_x = 0.0f;
   *jitter_y = 0.0f;
   if (rec)
   {
      *jitter_x = rec->jitter_x;
      *jitter_y = rec->jitter_y;
      return true;
   }
   /* (as rdp_upscaler_triangle: with the frame, where it meets it) */
   if (u && u->active && u->color_size_log2 >= 1 && upscaler_screen_image(u))
   {
      upscaler_frame_jitter(u, jitter_x, jitter_y);
      return true;
   }
   return false;
}

void rdp_upscaler_triangle_vertices(rdp_upscaler_t *u, const float *xyz,
      const double *planes, uint64_t signature, uint32_t texels, unsigned flags)
{
   unsigned i;
   upscaler_prim_t *p;
   upscaler_record_t *rec = upscaler_record_for_draw(u);

   flags &= ~(unsigned)(RDP_UPSCALER_RECT | RDP_UPSCALER_TEXTURED
         | RDP_UPSCALER_PERSPECTIVE | RDP_UPSCALER_SHADED | RDP_UPSCALER_ANY_COVERAGE);
   flags |= UPSCALER_VERTICES;
   /* (its planes are its own, as a textured triangle's texels are) */
   if (planes)
      flags |= RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   if (!rec || !(p = upscaler_add_prim(u, rec, signature, u->kind, flags)))
      return;
   memset(p->x, 0, sizeof(p->x));
   memset(p->y, 0, sizeof(p->y));
   memset(p->z, 0, sizeof(p->z));
   memset(p->grow_x, 0, sizeof(p->grow_x));
   memset(p->grow_y, 0, sizeof(p->grow_y));
   memset(p->plane, 0, sizeof(p->plane));
   p->texels = texels;
   if (u->shade_given)
      memcpy(p->shade, u->shade, sizeof(p->shade));
   else
      p->shade_taken = 0;
   u->shade_given = false;
   if (planes)
      memcpy(p->plane[4], planes, 9 * sizeof(double));
   for (i = 0; i < 3; i++)
   {
      p->cx[i] = p->x[i] = xyz[3 * i];
      p->cy[i] = p->y[i] = xyz[3 * i + 1];
      p->z[i]  = xyz[3 * i + 2];
   }
}

static void upscaler_remember_origin(rdp_upscaler_t *u,
      const rdp_upscaler_framebuffer_t *fb)
{
   unsigned i;
   upscaler_origin_t o;
   o.addr      = fb->origin;
   o.stride    = fb->stride;
   o.size_log2 = fb->size_log2;
   for (i = 0; i < u->num_origins; i++)
      if (     u->origins[i].addr      == o.addr
            && u->origins[i].stride    == o.stride
            && u->origins[i].size_log2 == o.size_log2)
         break;
   if (i == u->num_origins && u->num_origins < UPSCALER_ORIGINS)
      u->num_origins++;
   if (i == UPSCALER_ORIGINS)
      i = UPSCALER_ORIGINS - 1;
   /* most recent first */
   memmove(&u->origins[1], &u->origins[0], i * sizeof(o));
   u->origins[0] = o;
}

/* The vertex orders a triangle can come back in: the RDP sorts its
 * vertices by y, which a turn of the triangle reorders */
static const unsigned char upscaler_perms[6][3] = {
   { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 }
};
/* which of them turn it round */
static const bool upscaler_perm_turns[6] = { false, true, true, false, false, true };

/* Of the triangle matched before, under the same signature: how far from
 * its own ordinal it was found, and how far off, in native pixels */
typedef struct upscaler_trail
{
   int order;
   float move_x, move_y;
   /* the places of the signature, and as many */
   const upscaler_place_t *places;
   long num_places;
} upscaler_trail_t;

static bool upscaler_same_corners(const upscaler_prim_t *p, const upscaler_prim_t *q)
{
   return !memcmp(q->cx, p->cx, sizeof(p->cx)) && !memcmp(q->cy, p->cy, sizeof(p->cy));
}

/* The triangle of the frame before at that place, if one was drawn there */
static const upscaler_place_t *upscaler_at(const upscaler_trail_t *trail, long ordinal)
{
   if (ordinal < 0 || ordinal >= trail->num_places || !trail->places[ordinal].index)
      return NULL;
   return &trail->places[ordinal];
}

static void upscaler_trail_start(const rdp_upscaler_t *u, upscaler_trail_t *trail, uint64_t signature)
{
   uint32_t first = upscaler_table_find(&u->prev_table, signature);
   memset(trail, 0, sizeof(*trail));
   if (first)
   {
      /* (the place before the first has as many as there are) */
      trail->places     = &u->places[first];
      trail->num_places = (long)u->places[first - 1].index;
   }
}

/* Twice the area of a triangle, by which way round its corners are */
static float upscaler_area(const upscaler_prim_t *p, const unsigned char *perm)
{
   float x = p->cx[perm[0]], y = p->cy[perm[0]];
   return (p->cx[perm[1]] - x) * (p->cy[perm[2]] - y)
        - (p->cx[perm[2]] - x) * (p->cy[perm[1]] - y);
}

/* @p, given by its vertices, as it was in the frame before if it faced away
 * then: the one not drawn at @ordinal, if that has its texels. NULL, or
 * what is known of it, its corners, and in @cost how unlike it is as
 * upscaler_match has it. */
static const upscaler_prim_t *upscaler_match_away(rdp_upscaler_t *u, const upscaler_prim_t *p,
      const upscaler_trail_t *trail, long ordinal, const float *limit, float *cost, float *by)
{
   const upscaler_away_t *a;
   float dx[3], dy[3];
   unsigned i;
   if (     ordinal < 0 || ordinal >= trail->num_places
         || trail->places[ordinal].index || !trail->places[ordinal].texels)
      return NULL;
   a = &u->prev_away[trail->places[ordinal].texels - 1];
   if (a->texels != p->texels)
      return NULL;
   by[0] = by[1] = *cost = 0.0f;
   for (i = 0; i < 3; i++)
   {
      dx[i] = a->cx[i] - p->cx[i];
      dy[i] = a->cy[i] - p->cy[i];
      if (dx[i] * dx[i] + dy[i] * dy[i] > limit[i])
         return NULL;
      by[0] += dx[i] / 3.0f;
      by[1] += dy[i] / 3.0f;
   }
   for (i = 0; i < 3; i++)
      *cost += (dx[i] - by[0]) * (dx[i] - by[0]) + (dy[i] - by[1]) * (dy[i] - by[1]);
   *cost += UPSCALER_MOVE_COST * ((by[0] - trail->move_x) * (by[0] - trail->move_x)
         + (by[1] - trail->move_y) * (by[1] - trail->move_y));
   memset(&u->turned, 0, sizeof(u->turned));
   u->turned.signature = p->signature;
   u->turned.kind      = p->kind;
   u->turned.ordinal   = a->ordinal;
   u->turned.flags     = UPSCALER_VERTICES;
   u->turned.texels    = a->texels;
   memcpy(u->turned.cx, a->cx, sizeof(a->cx));
   memcpy(u->turned.cy, a->cy, sizeof(a->cy));
   return &u->turned;
}

/* The triangle of the frame before that @p is: of those drawn under its
 * signature with an ordinal near its own, the one most like it, its
 * vertices in @perm order; NULL when none is near enough.
 *
 * The nearest is not it in a mesh that went further than its triangles
 * are large: that is a neighbour. A triangle keeps its shape from one
 * frame to the next far better than its place, and the triangles of a mesh
 * come in the same order and move alike: @trail is of the one before @p,
 * and then of @p. (The RDP is not given those that face away: as a mesh
 * turns, the order slides.) */
static const upscaler_prim_t *upscaler_match(rdp_upscaler_t *u,
      const upscaler_prim_t *p, const rdp_upscaler_framebuffer_t *fb,
      float ox, float oy, int window, upscaler_trail_t *trail, unsigned *perm)
{
   int k, from, to, found      = 0;
   float found_x               = 0.0f;
   float found_y               = 0.0f;
   const float area            = upscaler_area(p, upscaler_perms[0]);
   float size                  = 0.0f;
   const upscaler_prim_t *best = NULL;
   float best_cost             = 0.0f;
   const float far2            = UPSCALER_FARTHEST * UPSCALER_FARTHEST;
   const upscaler_place_t *at  = upscaler_at(trail, (long)p->ordinal + trail->order);
   uint32_t exact              = at && upscaler_same_corners(p, &u->prev[at->index - 1]) ? at->index
      : upscaler_table_find(&u->prev_exact, upscaler_exact_key(p));
   const float middle_x        = (p->cx[0] + p->cx[1] + p->cx[2]) / 3.0f;
   const float middle_y        = (p->cy[0] + p->cy[1] + p->cy[2]) / 3.0f;
   int step;
   float limit[3];
   unsigned c;

   /* Where the same triangle was drawn the frame before, it stood still,
    * however many drawn under its signature came and went before it */
   if (exact)
   {
      const upscaler_prim_t *q = &u->prev[exact - 1];
      if (q->signature == p->signature && upscaler_same_corners(p, q))
      {
         perm[0] = 0;
         perm[1] = 1;
         perm[2] = 2;
         k       = (int)((long)q->ordinal - (long)p->ordinal);
         if (k >= -UPSCALER_ORDER_FARTHEST && k <= UPSCALER_ORDER_FARTHEST)
            trail->order = k;
         trail->move_x = 0.0f;
         trail->move_y = 0.0f;
         return q;
      }
   }

   /* A vertex off the screen, which the RDP never gets, goes further
    * than anything on it does when the camera turns: by the square of
    * how far out it is, in screens */
   for (c = 0; c < 3; c++)
   {
      limit[c] = far2;
      if (p->flags & UPSCALER_VERTICES)
      {
         float dx = p->cx[c] < ox ? ox - p->cx[c]
            : p->cx[c] > ox + (float)fb->width ? p->cx[c] - ox - (float)fb->width : 0.0f;
         float dy = p->cy[c] < oy ? oy - p->cy[c]
            : p->cy[c] > oy + (float)fb->height ? p->cy[c] - oy - (float)fb->height : 0.0f;
         float out = (dx * dx + dy * dy) / ((float)fb->width * (float)fb->width);
         limit[c] *= (1.0f + out) * (1.0f + out);
      }
   }

   for (c = 0; c < 3; c++)
   {
      float dx = p->cx[(c + 1) % 3] - p->cx[c];
      float dy = p->cy[(c + 1) % 3] - p->cy[c];
      size    += (dx * dx + dy * dy) / 3.0f;
   }

   /* around where the one before it was found, and around its own place,
    * to which a mesh lost sight of comes back */
   if (trail->order < -UPSCALER_ORDER_FARTHEST || trail->order > UPSCALER_ORDER_FARTHEST)
      trail->order = 0;
   from = trail->order < 0 ? trail->order : 0;
   to   = trail->order > 0 ? trail->order : 0;
   /* (the likeliest first: few of the others can then be as good) */
   for (step = from - window - 1; step <= to + window; step++)
   {
      unsigned i;
      const upscaler_prim_t *q;
      float least, was;
      bool turned, sided;
      if (step == from - window - 1)
         k = trail->order;
      else if (step == trail->order)
         continue;
      else
         k = step;
      if (!(at = upscaler_at(trail, (long)p->ordinal + k)))
         continue;
      /* how far off it is, whichever corner is which, is a part of the cost
       * already: it may be too much */
      least = UPSCALER_MOVE_COST * (
              (at->x - middle_x - trail->move_x) * (at->x - middle_x - trail->move_x)
            + (at->y - middle_y - trail->move_y) * (at->y - middle_y - trail->move_y));
      if (at->texels != p->texels)
         least = (least + 1.0f) * UPSCALER_TEXELS_COST;
      if (k == trail->order)
         least *= UPSCALER_ORDER_COST;
      if (best && least * 0.999f > best_cost)
         continue;
      q = &u->prev[at->index - 1];
      if ((q->flags & RDP_UPSCALER_NEAR_CUT) || q->stayed)
         continue;
      /* nothing turns into its mirror image; one seen edge on may be either
       * way round */
      was    = upscaler_area(q, upscaler_perms[0]);
      sided  = (area > 1.0f || area < -1.0f) && (was > 1.0f || was < -1.0f);
      turned = (area > 0.0f) != (was > 0.0f);
      for (i = 0; i < 6; i++)
      {
         unsigned j;
         float dx[3], dy[3];
         float mx = 0.0f, my = 0.0f, cost = 0.0f;
         if (sided && turned != upscaler_perm_turns[i])
            continue;
         for (j = 0; j < 3; j++)
         {
            dx[j] = q->cx[upscaler_perms[i][j]] - p->cx[j];
            dy[j] = q->cy[upscaler_perms[i][j]] - p->cy[j];
            if (dx[j] * dx[j] + dy[j] * dy[j] > limit[j])
               break;
            mx += dx[j] / 3.0f;
            my += dy[j] / 3.0f;
         }
         if (j < 3)
            continue;
         for (j = 0; j < 3; j++)
            cost += (dx[j] - mx) * (dx[j] - mx) + (dy[j] - my) * (dy[j] - my);
         /* (so far off, it is to be the same but for its place) */
         if (cost > UPSCALER_SHAPE_LEAST && (cost > UPSCALER_SHAPE_PART * size
                  || window > UPSCALER_ORDINAL_WINDOW)
               && !(p->flags & UPSCALER_VERTICES))
            continue;
         cost += UPSCALER_MOVE_COST * ((mx - trail->move_x) * (mx - trail->move_x)
               + (my - trail->move_y) * (my - trail->move_y));
         /* (vertices given come in their order, and those that face away
          * have their place in it) */
         if (i && (p->flags & UPSCALER_VERTICES))
            cost *= 4.0f;
         if (q->texels != p->texels)
            cost = (cost + 1.0f) * UPSCALER_TEXELS_COST;
         if (k == trail->order)
            cost *= UPSCALER_ORDER_COST;
         /* (the same ordinal wins a tie) */
         if (!best || cost < best_cost || (cost == best_cost && k == 0))
         {
            best      = q;
            found     = k;
            found_x   = mx;
            found_y   = my;
            best_cost = cost;
            perm[0]   = upscaler_perms[i][0];
            perm[1]   = upscaler_perms[i][1];
            perm[2]   = upscaler_perms[i][2];
         }
      }
   }
   /* (what turned to face was not drawn: a neighbour is not it) */
   for (step = 0; step < 2 && (p->flags & UPSCALER_VERTICES) && !(step && !trail->order); step++)
   {
      const int away = step ? 0 : trail->order;
      float cost, by[2];
      const upscaler_prim_t *q = upscaler_match_away(u, p, trail, (long)p->ordinal + away, limit, &cost, by);
      if (q && (!best || cost < best_cost))
      {
         best      = q;
         best_cost = cost;
         found     = away;
         found_x   = by[0];
         found_y   = by[1];
         perm[0]   = 0;
         perm[1]   = 1;
         perm[2]   = 2;
      }
   }
   if (best)
   {
      trail->move_x = found_x;
      trail->move_y = found_y;
      if (found >= -UPSCALER_ORDER_FARTHEST && found <= UPSCALER_ORDER_FARTHEST)
         trail->order = found;
   }
   return best;
}

/* The map taking @p's corners to where they were, @q's in @perm order:
 * a turn, scale and shift of the plane; a shift alone for a sliver */
static bool upscaler_affine(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const unsigned *perm, float *m)
{
   double x0  = p->cx[0], y0 = p->cy[0];
   double ax  = p->cx[1] - x0, ay = p->cy[1] - y0;
   double bx  = p->cx[2] - x0, by = p->cy[2] - y0;
   double det = ax * by - bx * ay;
   double qx0 = q->cx[perm[0]], qy0 = q->cy[perm[0]];
   double qax = q->cx[perm[1]] - qx0, qay = q->cy[perm[1]] - qy0;
   double qbx = q->cx[perm[2]] - qx0, qby = q->cy[perm[2]] - qy0;

   if (det > -1e-3 && det < 1e-3)
   {
      double tx = (qx0 + q->cx[perm[1]] + q->cx[perm[2]]
            - p->cx[0] - p->cx[1] - p->cx[2]) / 3.0;
      double ty = (qy0 + q->cy[perm[1]] + q->cy[perm[2]]
            - p->cy[0] - p->cy[1] - p->cy[2]) / 3.0;
      m[0] = 1.0f; m[1] = 0.0f; m[2] = (float)tx;
      m[3] = 0.0f; m[4] = 1.0f; m[5] = (float)ty;
      return true;
   }

   /* [qa qb] = M [a b], then the offset from the first corner */
   m[0] = (float)((qax * by - qbx * ay) / det);
   m[1] = (float)((qbx * ax - qax * bx) / det);
   m[3] = (float)((qay * by - qby * ay) / det);
   m[4] = (float)((qby * ax - qay * bx) / det);
   m[2] = (float)(qx0 - m[0] * x0 - m[1] * y0);
   m[5] = (float)(qy0 - m[3] * x0 - m[4] * y0);
   return true;
}

/* Where @p is looked at: the middle of its triangle's part on screen */
static void upscaler_reference(const upscaler_prim_t *p,
      double ox, double oy, double w, double h, double *rx, double *ry)
{
   /* the triangle cut to the screen, an edge at a time */
   double poly[2][9][2];
   unsigned n = 3, i, k, side = 0;
   double cx = 0.0, cy = 0.0;
   bool whole = true;
   for (i = 0; i < 3; i++)
   {
      poly[0][i][0] = p->cx[i];
      poly[0][i][1] = p->cy[i];
      whole         = whole && p->cx[i] >= ox && p->cx[i] <= ox + w && p->cy[i] >= oy && p->cy[i] <= oy + h;
   }
   for (k = 0; k < 4 && n && !whole; k++)
   {
      unsigned axis = k >> 1;
      double bound  = (k & 1) ? (axis ? oy + h : ox + w) : (axis ? oy : ox);
      double sign   = (k & 1) ? -1.0 : 1.0;
      unsigned m    = 0;
      for (i = 0; i < n; i++)
      {
         const double *a = poly[side][i];
         const double *b = poly[side][(i + 1) % n];
         double da = sign * (a[axis] - bound);
         double db = sign * (b[axis] - bound);
         if (da >= 0.0)
         {
            poly[side ^ 1][m][0] = a[0];
            poly[side ^ 1][m][1] = a[1];
            m++;
         }
         if ((da >= 0.0) != (db >= 0.0))
         {
            double t = da / (da - db);
            poly[side ^ 1][m][0] = a[0] + (b[0] - a[0]) * t;
            poly[side ^ 1][m][1] = a[1] + (b[1] - a[1]) * t;
            m++;
         }
      }
      n     = m;
      side ^= 1;
   }
   if (!n)
   {
      /* (none of it on screen: its middle, kept on screen) */
      for (i = 0; i < 3; i++)
      {
         cx += p->cx[i] / 3.0;
         cy += p->cy[i] / 3.0;
      }
      if (cx < ox) cx = ox;
      if (cy < oy) cy = oy;
      if (cx > ox + w) cx = ox + w;
      if (cy > oy + h) cy = oy + h;
   }
   else
      for (i = 0; i < n; i++)
      {
         cx += poly[side][i][0] / n;
         cy += poly[side][i][1] / n;
      }
   *rx = cx;
   *ry = cy;
}

/* Where the pixel of @p at (x, y) was in @q by the planes @pick, in
 * native pixels from it: what the pass's shader works out */
static bool upscaler_planes_motion(const double *const *a,
      const double *const *b, double x, double y, double *d)
{
   double w, u, v, l0x, l0y, l1x, l1y, r0, r1, det;
   w = a[2][0] + a[2][1] * x + a[2][2] * y;
   if (w == 0.0)
      return false;
   u   = (a[0][0] + a[0][1] * x + a[0][2] * y) / w;
   v   = (a[1][0] + a[1][1] * x + a[1][2] * y) / w;
   l0x = b[0][1] - u * b[2][1];
   l0y = b[0][2] - u * b[2][2];
   l1x = b[1][1] - v * b[2][1];
   l1y = b[1][2] - v * b[2][2];
   r0  = (b[0][0] - u * b[2][0]) + l0x * x + l0y * y;
   r1  = (b[1][0] - v * b[2][0]) + l1x * x + l1y * y;
   det = l0x * l1y - l0y * l1x;
   if (det == 0.0)
      return false;
   d[0] = (r1 * l0y - r0 * l1y) / det;
   d[1] = (r0 * l1x - r1 * l0x) / det;
   return fabs(d[0]) <= UPSCALER_FARTHEST && fabs(d[1]) <= UPSCALER_FARTHEST;
}

static bool upscaler_plane_motion(const upscaler_prim_t *p,
      const upscaler_prim_t *q, const unsigned *pick, double x, double y,
      double *d)
{
   static const double one[3] = { 1.0, 0.0, 0.0 };
   const double *a[3], *b[3];
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      a[i] = pick[i] == 7 ? one : p->plane[pick[i]];
      b[i] = pick[i] == 7 ? one : q->plane[pick[i]];
   }
   return upscaler_planes_motion(a, b, x, y, d);
}

/* The attributes whose planes tell where a pixel of @p was in @q: two
 * that vary independently over the primitive at (rx, ry), over w with
 * perspective (its texels), or the shade. The planes are indexes into
 * upscaler_prim_t.plane, the third 7 for a w of 1. @d: how far from there
 * it was. @q is looked at where that is: where a view turned up or down at
 * once there may have been no more than sky at (rx, ry). */
static bool upscaler_pick_planes(const upscaler_prim_t *p,
      const upscaler_prim_t *q, double rx, double ry, unsigned *pick, double *d)
{
   /* (not alpha: a fade is not a move) */
   static const unsigned tries[5][3] = {
      { 4, 5, 6 }, { 4, 5, 7 }, { 0, 1, 7 }, { 0, 2, 7 }, { 1, 2, 7 } };
   static const double one[3] = { 1.0, 0.0, 0.0 };
   unsigned t, k;
   for (t = 0; t < 5; t++)
   {
      if (t < 2 && (!(p->flags & RDP_UPSCALER_TEXTURED)
               || !(p->flags & RDP_UPSCALER_PERSPECTIVE) != (t == 1)))
         continue;
      if (t >= 2 && !(p->flags & RDP_UPSCALER_SHADED))
         break;
      for (k = 0; k < 2; k++)
      {
         const upscaler_prim_t *r = k ? q : p;
         const double *a = r->plane[tries[t][0]];
         const double *b = r->plane[tries[t][1]];
         const double *w = tries[t][2] == 7 ? one : r->plane[6];
         double x = rx, y = ry;
         double wv, av, bv, ux, uy, vx, vy, det, nu, nv;
         if (k)
         {
            if (!upscaler_plane_motion(p, q, tries[t], rx, ry, d))
               break;
            x += d[0];
            y += d[1];
         }
         wv = w[0] + w[1] * x + w[2] * y;
         av = a[0] + a[1] * x + a[2] * y;
         bv = b[0] + b[1] * x + b[2] * y;
         if (wv <= 0.0)
            break;
         /* the gradients of a / w and b / w */
         ux  = (a[1] * wv - av * w[1]) / (wv * wv);
         uy  = (a[2] * wv - av * w[2]) / (wv * wv);
         vx  = (b[1] * wv - bv * w[1]) / (wv * wv);
         vy  = (b[2] * wv - bv * w[2]) / (wv * wv);
         det = ux * vy - uy * vx;
         nu  = ux * ux + uy * uy;
         nv  = vx * vx + vy * vy;
         /* A unit of the attribute, the planes' precision, must be
          * under a hundredth of a pixel along either, and the two
          * must cross at an angle */
         if (     (!(r->flags & UPSCALER_VERTICES)
                  && (nu * wv * wv < 1e4 || nv * wv * wv < 1e4))
               || det * det < 0.0025 * nu * nv)
            break;
      }
      if (k == 2)
      {
         pick[0] = tries[t][0];
         pick[1] = tries[t][1];
         pick[2] = tries[t][2];
         return true;
      }
   }
   return false;
}

/* @p, thin, from its sharpest corner to the middle of the side across:
 * where that line is on screen, @from and @to. False when it is not thin, or
 * none of it is on screen. */
static bool upscaler_thin(const upscaler_prim_t *p, double ox, double oy, double w, double h,
      double *from, double *to)
{
   const double area = fabs((double)upscaler_area(p, upscaler_perms[0]));
   double shortest   = 0.0, longest = 0.0, t0 = 0.0, t1 = 1.0;
   double end[2], lo[2], hi[2];
   unsigned i, corner = 0;
   for (i = 0; i < 3; i++)
   {
      const unsigned a = (i + 1) % 3, b = (i + 2) % 3;
      const double x   = (double)p->cx[b] - p->cx[a], y = (double)p->cy[b] - p->cy[a];
      const double l   = x * x + y * y;
      if (!i || l < shortest)
      {
         shortest = l;
         corner   = i;
      }
      if (l > longest)
         longest = l;
   }
   if (longest < 16.0 * UPSCALER_THIN * UPSCALER_THIN || area * area >= UPSCALER_THIN * UPSCALER_THIN * longest)
      return false;
   i       = corner;
   from[0] = p->cx[i];
   from[1] = p->cy[i];
   to[0]   = ((double)p->cx[(i + 1) % 3] + p->cx[(i + 2) % 3]) * 0.5;
   to[1]   = ((double)p->cy[(i + 1) % 3] + p->cy[(i + 2) % 3]) * 0.5;
   lo[0]   = ox;
   lo[1]   = oy;
   hi[0]   = ox + w;
   hi[1]   = oy + h;
   for (i = 0; i < 2; i++)
   {
      const double by = to[i] - from[i];
      double a, b;
      if (fabs(by) < 1e-6)
      {
         if (from[i] < lo[i] || from[i] > hi[i])
            return false;
         continue;
      }
      a = (lo[i] - from[i]) / by;
      b = (hi[i] - from[i]) / by;
      if (a > b)
      {
         const double c = a;
         a = b;
         b = c;
      }
      if (a > t0) t0 = a;
      if (b < t1) t1 = b;
   }
   if (t1 <= t0)
      return false;
   for (i = 0; i < 2; i++)
   {
      const double by = to[i] - from[i];
      end[i]   = from[i] + by * t1;
      from[i] += by * t0;
   }
   to[0] = end[0];
   to[1] = end[1];
   return true;
}

/* The map @m of a thin triangle that at @from was @a off and at @to @b: in
 * between by how far along, and the same across. */
static void upscaler_along(const double *from, const double *to, const double *a, const double *b, float *m)
{
   const double x = to[0] - from[0], y = to[1] - from[1];
   const double l = x * x + y * y;
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      const double gx = l > 0.0 ? (b[i] - a[i]) * x / l : 0.0;
      const double gy = l > 0.0 ? (b[i] - a[i]) * y / l : 0.0;
      m[3 * i]     = (float)(gx + (i ? 0.0 : 1.0));
      m[3 * i + 1] = (float)(gy + (i ? 1.0 : 0.0));
      m[3 * i + 2] = (float)(a[i] - gx * from[0] - gy * from[1]);
   }
}

/* Whether what @p and @q show can be told apart by their coordinates */
static bool upscaler_same_picture(const upscaler_prim_t *p, const upscaler_prim_t *q)
{
   return p->picture && p->picture == q->picture
      && !((p->flags ^ q->flags) & RDP_UPSCALER_PERSPECTIVE)
      && p->period[0] == q->period[0] && p->period[1] == q->period[1];
}

/* The planes of what @p shows, now and in the frame before, those of @q with
 * @slid taken off its coordinates; and how far that was at (@rx, @ry), @d.
 * False if it is not known, or further than one goes. */
static bool upscaler_picture_planes(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const double *slid, double rx, double ry, double (*now)[3], double (*was)[3], double *d)
{
   const bool perspective = (p->flags & RDP_UPSCALER_PERSPECTIVE) != 0;
   const double *a[3], *b[3];
   unsigned i, k;
   for (k = 0; k < 3; k++)
   {
      now[2][k] = perspective ? p->plane[6][k] : k ? 0.0 : 1.0;
      was[2][k] = perspective ? q->plane[6][k] : k ? 0.0 : 1.0;
      for (i = 0; i < 2; i++)
      {
         now[i][k] = p->plane[p->picture + i][k];
         was[i][k] = q->plane[q->picture + i][k] - slid[i] * was[2][k];
      }
   }
   for (i = 0; i < 3; i++)
   {
      a[i] = now[i];
      b[i] = was[i];
   }
   return upscaler_planes_motion(a, b, rx, ry, d);
}

/* Of one that fills the screen, and did: the planes of what it shows, now
 * and in the frame before, where it moved within its corners. */
static bool upscaler_backdrop(const upscaler_prim_t *p, const upscaler_prim_t *q,
      double rx, double ry, double (*now)[3], double (*was)[3])
{
   double d[2], slid[2];
   unsigned i;
   if (!upscaler_same_picture(p, q))
      return false;
   for (i = 0; i < 2; i++)
   {
      /* (it starts over after a period) */
      slid[i] = q->start[i] - p->start[i];
      if (p->period[i] > 0.0)
         slid[i] -= p->period[i] * floor(slid[i] / p->period[i] + 0.5);
   }
   if (slid[0] == 0.0 && slid[1] == 0.0 && p->texels == q->texels)
      return false;
   return upscaler_picture_planes(p, q, slid, rx, ry, now, was, d)
      && d[0] * d[0] + d[1] * d[1] <= UPSCALER_BACKDROP * UPSCALER_BACKDROP;
}

/* How far it is from where a picture started to where it does, by the
 * shortest way there is, as it repeats after @period or, at 0, does not */
static double upscaler_start_apart(double was, double now, double period)
{
   const double by = was - now;
   return period > 0.0 ? by - period * floor(by / period + 0.5) : by;
}

/* Of a triangle with two pictures mixed, whether they slide as one */
static bool upscaler_slides_as_one(const upscaler_prim_t *p, const upscaler_prim_t *q)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      const double by    = upscaler_start_apart(q->start[i], p->start[i], p->period[i]);
      const double other = upscaler_start_apart(q->other_start[i], p->other_start[i], p->other_period[i]);
      /* (the one's texels are not the other's) */
      if (fabs(by - other) > (fabs(by) + fabs(other)) / 64.0)
         return false;
   }
   return true;
}

/* And where they slide apart, by how much of another picture that makes it
 * what it was: lightning is each frame another, a river hardly is. In
 * RDP_UPSCALER_FADE_LEVELS, all of them from a render pixel on that either
 * went. */
static unsigned upscaler_changes(const upscaler_prim_t *p, const upscaler_prim_t *q, float s)
{
   static const double none[2] = { 0.0, 0.0 };
   double now[3][3], was[3][3], at[2], most = 0.0;
   double x = 0.0, y = 0.0;
   unsigned i, k;
   if (!p->mixed || !q->mixed || !upscaler_same_picture(p, q) || upscaler_slides_as_one(p, q))
      return 0;
   for (k = 0; k < 3; k++)
   {
      x += p->cx[k] / 3.0;
      y += p->cy[k] / 3.0;
   }
   if (!upscaler_picture_planes(p, q, none, x, y, now, was, at))
      return 0;
   for (k = 0; k < 2; k++)
   {
      double slid[2], by[2], far;
      for (i = 0; i < 2; i++)
         slid[i] = k ? upscaler_start_apart(q->other_start[i], p->other_start[i], p->other_period[i])
            : upscaler_start_apart(q->start[i], p->start[i], p->period[i]);
      /* (further than one goes) */
      if (!upscaler_picture_planes(p, q, slid, x, y, now, was, by))
         return RDP_UPSCALER_FADE_LEVELS;
      by[0] -= at[0];
      by[1] -= at[1];
      far    = sqrt(by[0] * by[0] + by[1] * by[1]) * s;
      if (far > most)
         most = far;
   }
   return most >= 1.0 ? RDP_UPSCALER_FADE_LEVELS : (unsigned)(most * RDP_UPSCALER_FADE_LEVELS);
}

/* Whether the picture of a triangle slides on it (water, a belt, a screen's
 * text): by where the picture starts, and by its coordinates where those
 * changed by as much at each corner. @perm: which of @q's corners @p's are;
 * NULL where the screen cut them, and its coordinates were followed as they
 * are. @slid: for upscaler_picture_planes. */
static bool upscaler_slides(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const unsigned *perm, double *slid)
{
   const bool perspective = (p->flags & RDP_UPSCALER_PERSPECTIVE) != 0;
   double by[2][3];
   bool slides = false;
   unsigned i, k;
   /* (one picture over another, a river's: neither says where the whole of
    * it goes, and the triangle does as well) */
   if (!upscaler_same_picture(p, q) || (p->mixed && !upscaler_slides_as_one(p, q)))
      return false;
   for (i = 0; i < 2; i++)
      slid[i] = q->start[i] - p->start[i];
   if (slid[0] == 0.0 && slid[1] == 0.0
         && (!perm || ((p->flags & UPSCALER_VERTICES) && p->texels == q->texels)
            /* (drawn again where it was, as most is while the view stands) */
            || (upscaler_same_corners(p, q)
               && !memcmp(p->plane[p->picture], q->plane[p->picture], 2 * sizeof(p->plane[0])))))
      return false;
   memset(by, 0, sizeof(by));
   for (k = 0; k < 3 && perm; k++)
   {
      const double x = p->cx[k], y = p->cy[k], u = q->cx[perm[k]], v = q->cy[perm[k]];
      const double pw = perspective ? p->plane[6][0] + p->plane[6][1] * x + p->plane[6][2] * y : 1.0;
      const double qw = perspective ? q->plane[6][0] + q->plane[6][1] * u + q->plane[6][2] * v : 1.0;
      if (pw <= 0.0 || qw <= 0.0)
         return false;
      for (i = 0; i < 2; i++)
      {
         const double *a = p->plane[p->picture + i], *b = q->plane[q->picture + i];
         by[i][k] = (b[0] + b[1] * u + b[2] * v) / qw - (a[0] + a[1] * x + a[2] * y) / pw;
      }
   }
   for (i = 0; i < 2; i++)
   {
      double low = by[i][0], high = by[i][0], all;
      for (k = 1; k < 3; k++)
      {
         low  = by[i][k] < low ? by[i][k] : low;
         high = by[i][k] > high ? by[i][k] : high;
      }
      all = (by[i][0] + by[i][1] + by[i][2]) / 3.0 - slid[i];
      /* (it starts over after a period, as a picture that repeats looks the
       * same a period on) */
      if (p->period[i] > 0.0)
      {
         const double periods = p->period[i] * floor(all / p->period[i] + 0.5);
         slid[i] += periods;
         all     -= periods;
      }
      if (fabs(all) > (high - low) * UPSCALER_SLIDE_EVEN)
         slides = true;
   }
   return slides;
}

/* How far on the screen what @p shows slid on it, in native pixels at its
 * middle, from where that went with its corners */
static bool upscaler_slid_by(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const unsigned *perm, const double *slid, double *by)
{
   double now[3][3], was[3][3];
   double x = 0.0, y = 0.0, u = 0.0, v = 0.0;
   unsigned k;
   for (k = 0; k < 3; k++)
   {
      x += p->cx[k] / 3.0;
      y += p->cy[k] / 3.0;
      u += q->cx[perm[k]] / 3.0;
      v += q->cy[perm[k]] / 3.0;
   }
   if (!upscaler_picture_planes(p, q, slid, x, y, now, was, by))
      return false;
   by[0] -= u - x;
   by[1] -= v - y;
   return true;
}

/* Whether what the triangle before or after @p shows, which was that before
 * or after @q, slid on the screen as what @p shows did, by @slid: water does,
 * and a screen's text. What shines slides on each side of a thing its own
 * way, and takes the thing's edges with it if it is followed. One that is
 * alone is taken at its word. */
static bool upscaler_slides_together(const rdp_upscaler_t *u, const upscaler_record_t *rec,
      const upscaler_prim_t *p, const upscaler_prim_t *q, const unsigned *perm, const double *slid)
{
   static const unsigned own[3] = { 0, 1, 2 };
   const long at  = (long)(p - rec->prims);
   const long was = (long)(q - u->prev);
   bool alone     = true;
   long side;
   double by[2];
   if (!upscaler_slid_by(p, q, perm, slid, by))
      return false;
   for (side = -1; side <= 1; side += 2)
   {
      const upscaler_prim_t *a, *b;
      double other[2], also[2], apart[2];
      if (at + side < 0 || at + side >= (long)rec->num_prims || was + side < 0 || was + side >= (long)u->prev_count)
         continue;
      a = &rec->prims[at + side];
      b = &u->prev[was + side];
      if (a->signature != p->signature || b->signature != p->signature || a->picture != p->picture)
         continue;
      alone = false;
      if (!upscaler_slides(a, b, own, other) || !upscaler_slid_by(a, b, own, other, also))
         continue;
      apart[0] = also[0] - by[0];
      apart[1] = also[1] - by[1];
      if (apart[0] * apart[0] + apart[1] * apart[1]
            <= UPSCALER_SLIDE_APART * UPSCALER_SLIDE_APART * (by[0] * by[0] + by[1] * by[1]) + 1.0 / 16.0)
         return true;
   }
   return alone;
}

/* How many corners of @p are at the edge of the screen or beyond it, where
 * the RSP cut the triangle, and may have cut it elsewhere the frame before */
static unsigned upscaler_cut(const upscaler_prim_t *p, float ox, float oy,
      float w, float h)
{
   unsigned i, count = 0;
   for (i = 0; i < 3; i++)
      if (     p->cx[i] < ox + UPSCALER_EDGE || p->cx[i] > ox + w - UPSCALER_EDGE
            || p->cy[i] < oy + UPSCALER_EDGE || p->cy[i] > oy + h - UPSCALER_EDGE)
         count++;
   return count;
}

/* Whether (@x, @y) is in the triangle, or within a pixel of it */
static bool upscaler_inside(const upscaler_prim_t *p, double x, double y)
{
   double side = upscaler_area(p, upscaler_perms[0]) < 0.0f ? -1.0 : 1.0;
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      double ex = p->cx[(i + 1) % 3] - p->cx[i];
      double ey = p->cy[(i + 1) % 3] - p->cy[i];
      double at = side * (ex * (y - p->cy[i]) - ey * (x - p->cx[i]));
      if (at < 0.0 && at * at > ex * ex + ey * ey)
         return false;
   }
   return true;
}

/* Whether the planes @pick take what is around (@x, @y), which they say was
 * @d away, about as far: by @strain of a pixel a pixel. A surface does not
 * stretch by more in a frame; another one with its texture may. But one that
 * goes by does, the ground under a race: twice its move over how far it is,
 * on the screen, from its horizon, where w is 0. It is not half as far from
 * that then, nor twice: that is the next tile of it. */
static bool upscaler_rigid(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const unsigned *pick, double x, double y, const double *d, double strain)
{
   double at[2];
   unsigned i;
   if (pick[2] == 6)
   {
      const double *w    = p->plane[6], *v = q->plane[6];
      const double steep = sqrt(w[1] * w[1] + w[2] * w[2]);
      /* (what is over its slope is pixels) */
      const double now   = (w[0] + w[1] * x + w[2] * y) * sqrt(v[1] * v[1] + v[2] * v[2]);
      const double then  = (v[0] + v[1] * (x + d[0]) + v[2] * (y + d[1])) * steep;
      if (now > 0.0 && then > 0.5 * now && then < 2.0 * now)
         strain += 2.0 * sqrt(d[0] * d[0] + d[1] * d[1]) * steep / (w[0] + w[1] * x + w[2] * y);
   }
   for (i = 0; i < 2; i++)
      if (     !upscaler_plane_motion(p, q, pick, x + (i ? 0.0 : 8.0), y + (i ? 8.0 : 0.0), at)
            || fabs(at[0] - d[0]) > 8.0 * strain || fabs(at[1] - d[1]) > 8.0 * strain)
         return false;
   return true;
}

/* As upscaler_match, for a triangle the screen cut. Its corners say nothing
 * then: its texels do, or its shade. Of those drawn under its signature
 * near its place, the one whose attributes say that its pixel at
 * (@rx, @ry) was in it, and went the way of the one before it: by @d. The
 * planes of another give those texels too, somewhere it is not. (The next
 * tile of a wall has them, a tile away; the pieces a triangle was cut in
 * all have its planes.) NULL when none can tell, nor when it is not cut
 * itself and none that was can. */
static const upscaler_prim_t *upscaler_match_cut(const rdp_upscaler_t *u,
      const upscaler_prim_t *p, const rdp_upscaler_framebuffer_t *fb,
      float ox, float oy, double rx, double ry, int window, upscaler_trail_t *trail, unsigned *pick, double *d)
{
   const upscaler_prim_t *best = NULL;
   double best_cost            = 0.0;
   int from                    = trail->order < 0 ? trail->order : 0;
   int to                      = trail->order > 0 ? trail->order : 0;
   int k, found                = 0;
   const float w               = (float)fb->width;
   const float h               = (float)fb->height;
   const bool cut              = upscaler_cut(p, ox, oy, w, h) != 0;

   for (k = from - window; k <= to + window; k++)
   {
      const upscaler_prim_t *q;
      unsigned planes[3];
      double at[2], dx, dy, cost;
      const upscaler_place_t *place = upscaler_at(trail, (long)p->ordinal + k);
      if (!place)
         continue;
      q = &u->prev[place->index - 1];
      if (     (!cut && !upscaler_cut(q, ox, oy, w, h))
            || !upscaler_pick_planes(p, q, rx, ry, planes, at)
            || !upscaler_rigid(p, q, planes, rx, ry, at,
                  window > UPSCALER_ORDINAL_WINDOW ? UPSCALER_WIDE_STRAIN : UPSCALER_STRAIN))
         continue;
      dx   = at[0] - trail->move_x;
      dy   = at[1] - trail->move_y;
      cost = dx * dx + dy * dy;
      /* what came from off the screen had been cut off there */
      dx   = rx + at[0];
      dy   = ry + at[1];
      if (dx < ox || dx > ox + fb->width || dy < oy || dy > oy + fb->height)
         cost += 1e6;
      else if (!upscaler_inside(q, dx, dy))
         continue;
      /* (pieces of one triangle say the same: the same ordinal wins) */
      if (!best || cost < best_cost - 0.01
            || (cost < best_cost + 0.01 && abs(k - trail->order) < abs(found - trail->order)))
      {
         best      = q;
         best_cost = cost;
         found     = k;
         memcpy(pick, planes, sizeof(planes));
         memcpy(d, at, sizeof(at));
      }
   }
   if (best)
   {
      trail->move_x = (float)d[0];
      trail->move_y = (float)d[1];
      if (found >= -UPSCALER_ORDER_FARTHEST && found <= UPSCALER_ORDER_FARTHEST)
         trail->order = found;
   }
   return best;
}

/* 1 less the depth of @p at @x, @y, in native pixels: as one over how far away
 * it is there, and @slope, if not NULL, how much more that is a pixel right,
 * and down. 0 where that cannot be said. */
static double upscaler_nearness_slope(const upscaler_prim_t *p, double x, double y, double *slope)
{
   /* (an outline's are along its left and its right edge, some of them one) */
   static const unsigned char upscaler_threes[4][3] = { { 0, 1, 2 }, { 0, 3, 5 }, { 0, 2, 4 }, { 1, 3, 5 } };
   const unsigned tries = (p->flags & UPSCALER_VERTICES) ? 1 : 4;
   const unsigned char *of = NULL;
   double most = 1.0, near_by, a, b;
   double x1, y1, x2, y2, z1, z2;
   unsigned i;
   for (i = 0; i < tries; i++)
   {
      const unsigned char *t = upscaler_threes[i];
      const double twice = ((double)p->x[t[1]] - p->x[t[0]]) * ((double)p->y[t[2]] - p->y[t[0]])
         - ((double)p->x[t[2]] - p->x[t[0]]) * ((double)p->y[t[1]] - p->y[t[0]]);
      if (fabs(twice) > fabs(most))
      {
         most = twice;
         of   = t;
      }
   }
   if (!of)
      return 0.0;
   x      -= p->x[of[0]];
   y      -= p->y[of[0]];
   x1      = (double)p->x[of[1]] - p->x[of[0]];
   y1      = (double)p->y[of[1]] - p->y[of[0]];
   x2      = (double)p->x[of[2]] - p->x[of[0]];
   y2      = (double)p->y[of[2]] - p->y[of[0]];
   z1      = (double)p->z[of[1]] - p->z[of[0]];
   z2      = (double)p->z[of[2]] - p->z[of[0]];
   a       = (x * y2 - y * x2) / most;
   b       = (y * x1 - x * y1) / most;
   near_by = 1.0 - (p->z[of[0]] + a * z1 + b * z2);
   if (slope)
   {
      slope[0] = (z2 * y1 - z1 * y2) / most;
      slope[1] = (z1 * x2 - z2 * x1) / most;
   }
   return near_by > 0.0 ? near_by : 0.0;
}

static double upscaler_nearness(const upscaler_prim_t *p, double x, double y)
{
   return upscaler_nearness_slope(p, x, y, NULL);
}

/* Whether @p at (@x, @y), @was in the frame before, is as far away as it was
 * there, by half or twice, or that cannot be said: nothing goes farther in a
 * frame, and the next one of its kind, along a corridor, is. */
static bool upscaler_as_near(const upscaler_prim_t *p, double x, double y,
      const upscaler_prim_t *was, double was_x, double was_y)
{
   const double now  = upscaler_nearness(p, x, y);
   const double then = upscaler_nearness(was, was_x, was_y);
   return now <= 1e-5 || then <= 1e-5 || (then < now * 2.0 && now < then * 2.0);
}

/* As upscaler_match, for a triangle given by its vertices, by the texels
 * those have, which are what they were, wherever it is in the order: a game
 * draws a part of the scene or does not, and all that come after it are
 * elsewhere. Where one is that reaches behind the eye, a floor, its corners
 * do not tell, as where it is cut they are anywhere: its planes do. Of
 * several the one in its place, or else that went the way of the one
 * before it. */
static const upscaler_prim_t *upscaler_match_texels(const rdp_upscaler_t *u,
      const upscaler_prim_t *p, double rx, double ry,
      upscaler_trail_t *trail)
{
   static const unsigned pick[3] = { 4, 5, 6 };
   const upscaler_prim_t *best   = NULL;
   double best_cost              = 0.0;
   upscaler_trail_t found        = *trail;
   unsigned looked;
   uint32_t index;

   if (!(p->flags & RDP_UPSCALER_PERSPECTIVE))
      return NULL;
   index = upscaler_table_find(&u->prev_texels, upscaler_texels_key(p->signature, p->texels));
   for (looked = 0; index && looked < UPSCALER_ALIKE; looked++)
   {
      const upscaler_prim_t *q = &u->prev[index - 1];
      double d[2], dx, dy, cost;
      long k;
      index = q->alike;
      if (     q->signature != p->signature || q->texels != p->texels
            || !(q->flags & RDP_UPSCALER_PERSPECTIVE)
            || !upscaler_plane_motion(p, q, pick, rx, ry, d)
            || !upscaler_as_near(p, rx, ry, q, rx + d[0], ry + d[1]))
         continue;
      k    = (long)q->ordinal - (long)p->ordinal;
      dx   = d[0] - trail->move_x;
      dy   = d[1] - trail->move_y;
      cost = dx * dx + dy * dy;
      if (k == trail->order)
         cost *= UPSCALER_ORDER_COST * UPSCALER_ORDER_COST;
      if (!best || cost < best_cost)
      {
         best         = q;
         best_cost    = cost;
         found.move_x = (float)d[0];
         found.move_y = (float)d[1];
         found.order  = (int)k;
      }
   }
   *trail = found;
   return best;
}

/* Along one side of two rectangles, @p's and @q's from *_at to *_to on the
 * screen and *_from to *_till in the picture both show: how far from where
 * it is each end of @p's was, by what is seen there. False when they show
 * too little of the same, or one is of quite another size. */
static bool upscaler_image_side(double p_at, double p_to, double p_from, double p_till,
      double q_at, double q_to, double q_from, double q_till, double *move)
{
   const double shown = p_till - p_from;
   const double was   = q_till - q_from;
   const double wide  = p_to - p_at;
   double low, high, step, ratio;
   if (wide <= 0.0 || q_to <= q_at)
      return false;
   /* one texel drawn out: end to end */
   if (shown == 0.0 && was == 0.0 && p_from == q_from)
   {
      move[0] = q_at - p_at;
      move[1] = q_to - p_to;
      return true;
   }
   if (shown * was <= 0.0)
      return false;
   step  = (q_to - q_at) / was;
   ratio = step * shown / wide;
   if (ratio < 1.0 / UPSCALER_IMAGE_SCALE || ratio > UPSCALER_IMAGE_SCALE)
      return false;
   move[0] = q_at + (p_from - q_from) * step - p_at;
   move[1] = q_at + (p_till - q_from) * step - p_to;
   /* how much of it was on the screen */
   low     = p_at + move[0] > q_at ? p_at + move[0] : q_at;
   high    = p_to + move[1] < q_to ? p_to + move[1] : q_to;
   return high - low >= UPSCALER_IMAGE_SHARED * wide * ratio;
}

/* A rectangle that shows a part of a picture, and none of its size did:
 * where that part was. @move: how far from where they are its left and
 * right, then its top and bottom were. */
static const upscaler_prim_t *upscaler_match_image(const rdp_upscaler_t *u,
      const upscaler_prim_t *p, upscaler_trail_t *trail, double *move)
{
   const upscaler_prim_t *best = NULL;
   double best_cost            = 0.0;
   float found_x               = 0.0f;
   float found_y               = 0.0f;
   unsigned looked;
   uint32_t index = p->texels
      ? upscaler_table_find(&u->prev_texels, upscaler_texels_key(0, p->texels)) : 0;
   for (looked = 0; index && looked < UPSCALER_ALIKE; looked++)
   {
      const upscaler_prim_t *q = &u->prev[index - 1];
      double m[4], mx, my, cost;
      index = q->alike;
      if (     !(q->flags & RDP_UPSCALER_RECT) || q->texels != p->texels || q->stayed
            || !upscaler_image_side(p->x[0], p->x[1], p->plane[0][0], p->plane[0][1],
                  q->x[0], q->x[1], q->plane[0][0], q->plane[0][1], &m[0])
            || !upscaler_image_side(p->y[0], p->y[1], p->plane[1][0], p->plane[1][1],
                  q->y[0], q->y[1], q->plane[1][0], q->plane[1][1], &m[2]))
         continue;
      mx = (m[0] + m[1]) / 2.0;
      my = (m[2] + m[3]) / 2.0;
      if (mx * mx + my * my > UPSCALER_FARTHEST * UPSCALER_FARTHEST)
         continue;
      cost = (mx - trail->move_x) * (mx - trail->move_x)
           + (my - trail->move_y) * (my - trail->move_y);
      if (!best || cost < best_cost)
      {
         best      = q;
         best_cost = cost;
         found_x   = (float)mx;
         found_y   = (float)my;
         memcpy(move, m, sizeof(m));
      }
   }
   if (best)
   {
      trail->move_x = found_x;
      trail->move_y = found_y;
   }
   return best;
}

/* A rectangle that shows a picture the frame before had not: the one of its
 * kind, now gone, that showed as much of another, nearest to where the one
 * before it went */
static const upscaler_prim_t *upscaler_match_rect_kin(const rdp_upscaler_t *u,
      const upscaler_record_t *rec, const upscaler_prim_t *p,
      upscaler_trail_t *trail, double *move)
{
   const upscaler_prim_t *best = NULL;
   double best_cost            = 0.0;
   const double wide           = p->x[1] - p->x[0];
   const double high           = p->y[1] - p->y[0];
   const double shown_x        = p->plane[0][1] - p->plane[0][0];
   const double shown_y        = p->plane[1][1] - p->plane[1][0];
   unsigned looked;
   uint32_t index = upscaler_table_find(&u->prev_texels, upscaler_texels_key(p->kind, 0));
   for (looked = 0; index && looked < UPSCALER_KIN; looked++)
   {
      const upscaler_prim_t *q = &u->prev[index - 1];
      double mx, my, cost, off_x, off_y;
      index = q->kin;
      if (     q->stayed
            || fabs(q->plane[0][1] - q->plane[0][0] - shown_x) > fabs(shown_x) / 64.0
            || fabs(q->plane[1][1] - q->plane[1][0] - shown_y) > fabs(shown_y) / 64.0
            || (q->x[1] - q->x[0]) > wide * UPSCALER_IMAGE_SCALE
            || (q->x[1] - q->x[0]) * UPSCALER_IMAGE_SCALE < wide
            || (q->y[1] - q->y[0]) > high * UPSCALER_IMAGE_SCALE
            || (q->y[1] - q->y[0]) * UPSCALER_IMAGE_SCALE < high)
         continue;
      mx    = ((double)q->x[0] + q->x[1] - p->x[0] - p->x[1]) / 2.0;
      my    = ((double)q->y[0] + q->y[1] - p->y[0] - p->y[1]) / 2.0;
      off_x = fabs(mx - trail->move_x);
      off_y = fabs(my - trail->move_y);
      /* (further off is the one next to it) */
      if (off_x > wide / 2.0 || off_y > high / 2.0
            || mx * mx + my * my > UPSCALER_FARTHEST * UPSCALER_FARTHEST)
         continue;
      cost = off_x * off_x + off_y * off_y;
      if ((!best || cost < best_cost) && !upscaler_table_find(&rec->ordinals, q->signature))
      {
         best      = q;
         best_cost = cost;
         move[0]   = q->x[0] - p->x[0];
         move[1]   = q->x[1] - p->x[1];
         move[2]   = q->y[0] - p->y[0];
         move[3]   = q->y[1] - p->y[1];
      }
   }
   if (best)
   {
      trail->move_x = (float)((move[0] + move[1]) / 2.0);
      trail->move_y = (float)((move[2] + move[3]) / 2.0);
   }
   return best;
}

/* rdp_upscaler_t's kin_places: those that @rec has nothing more of */
static bool upscaler_make_kin(rdp_upscaler_t *u, const upscaler_record_t *rec)
{
   unsigned i;
   const unsigned num  = u->prev ? u->prev_count : 0;
   u->kin_made        = true;
   u->num_kin_places  = 0;
   upscaler_table_clear(&u->kin_table);
   upscaler_table_clear(&u->kin_ranks);
   for (i = 0; i < num; i++)
   {
      upscaler_prim_t *q = &u->prev[i];
      uint32_t *count;
      q->gone = q->kind && !(q->flags & (RDP_UPSCALER_RECT | RDP_UPSCALER_SECOND_HALF))
         && !upscaler_table_find(&rec->ordinals, q->signature);
      if (!q->gone)
         continue;
      if (!(count = upscaler_table_get(&u->kin_ranks, q->kind)))
         return false;
      (*count)++;
   }
   for (i = 0; i < num; i++)
   {
      const upscaler_prim_t *q = &u->prev[i];
      upscaler_place_t *place;
      uint32_t *first;
      if (!q->gone)
         continue;
      if (!(first = upscaler_table_get(&u->kin_table, q->kind)))
         return false;
      if (!*first)
      {
         const uint32_t count = upscaler_table_find(&u->kin_ranks, q->kind);
         if (!upscaler_grow((void**)&u->kin_places, &u->cap_kin_places,
                  u->num_kin_places + count + 1, sizeof(*u->kin_places)))
            return false;
         u->kin_places[u->num_kin_places].index = 0;
         *first             = u->num_kin_places + 1;
         u->num_kin_places += count + 1;
      }
      /* (the place before the first has as many as there are) */
      place         = &u->kin_places[*first + u->kin_places[*first - 1].index++];
      place->x      = (q->cx[0] + q->cx[1] + q->cx[2]) / 3.0f;
      place->y      = (q->cy[0] + q->cy[1] + q->cy[2]) / 3.0f;
      place->texels = q->texels;
      place->index  = i + 1;
   }
   upscaler_table_clear(&u->kin_ranks);
   return true;
}

/* A triangle that shows a picture the frame before had not: of those of its
 * kind whose picture is gone, the one that is like it, about as far on in
 * the order those were drawn in */
static const upscaler_prim_t *upscaler_match_kin(rdp_upscaler_t *u,
      const upscaler_record_t *rec, const upscaler_prim_t *p,
      const rdp_upscaler_framebuffer_t *fb, float ox, float oy,
      upscaler_trail_t *trail, uint64_t *kind, unsigned *perm)
{
   upscaler_prim_t kin;
   uint32_t *rank;
   uint32_t first;
   if (!u->kin_made && !upscaler_make_kin(u, rec))
      u->num_kin_places = 0;
   if (!u->num_kin_places || !(first = upscaler_table_find(&u->kin_table, p->kind)))
      return NULL;
   if (*kind != p->kind)
   {
      *kind = p->kind;
      memset(trail, 0, sizeof(*trail));
      trail->places     = &u->kin_places[first];
      trail->num_places = (long)u->kin_places[first - 1].index;
   }
   if (!(rank = upscaler_table_get(&u->kin_ranks, p->kind)))
      return NULL;
   kin         = *p;
   kin.ordinal = (*rank)++;
   return upscaler_match(u, &kin, fb, ox, oy, UPSCALER_ORDINAL_WINDOW, trail, perm);
}

/* Sparks, smoke: a crowd of small things drawn one after another, each of
 * which shows another picture in every frame, that another of them had. By
 * its picture @p was @q, NULL for none, further off than half its size.
 * Nearer than half that, of its kind, size and shape, drawn at about its
 * turn, @turn in the frame before: that was it. */
static const upscaler_prim_t *upscaler_match_in_turn(const rdp_upscaler_t *u,
      const upscaler_prim_t *p, const upscaler_prim_t *q, const unsigned *perm, long turn)
{
   const upscaler_prim_t *best = NULL;
   float size = 0.0f, nearest;
   unsigned k;
   long j;
   for (k = 1; k < 3; k++)
   {
      const float x = fabsf(p->cx[k] - p->cx[0]), y = fabsf(p->cy[k] - p->cy[0]);
      if (x > size) size = x;
      if (y > size) size = y;
   }
   if (size > UPSCALER_SPARK)
      return NULL;
   nearest = size * size;
   if (q)
   {
      float x = 0.0f, y = 0.0f;
      for (k = 0; k < 3; k++)
      {
         x += (q->cx[perm[k]] - p->cx[k]) / 3.0f;
         y += (q->cy[perm[k]] - p->cy[k]) / 3.0f;
      }
      if (x * x + y * y <= size * size / 4.0f)
         return NULL;
      nearest = (x * x + y * y) / 4.0f;
   }
   for (j = turn - UPSCALER_TURNS; j <= turn + UPSCALER_TURNS; j++)
   {
      const upscaler_prim_t *a;
      float x = 0.0f, y = 0.0f;
      if (j < 0 || j >= (long)u->prev_count)
         continue;
      a = &u->prev[j];
      /* (of its own picture the one that fits the rest best was taken) */
      if (     a->kind != p->kind || a->flags != p->flags
            || (a->signature == p->signature && a->texels == p->texels))
         continue;
      for (k = 0; k < 3; k++)
      {
         const float dx = a->cx[k] - p->cx[k], dy = a->cy[k] - p->cy[k];
         if (     fabsf(dx - (a->cx[0] - p->cx[0])) > size / 8.0f
               || fabsf(dy - (a->cy[0] - p->cy[0])) > size / 8.0f)
            break;
         x += dx / 3.0f;
         y += dy / 3.0f;
      }
      if (k == 3 && x * x + y * y < nearest)
      {
         best    = a;
         nearest = x * x + y * y;
      }
   }
   return best;
}

/* The planes that tell where each pixel of a triangle on the screen was by
 * its corners, through perspective: over w, how much of it is the first
 * corner's and the second's. What a map of the corners says is right at
 * them, and in the middle of a wall that goes into the distance was a third
 * of a native pixel out. @corner: which of the triangle's each is. The w
 * is the RDP's own; false without one that tells, or that need not. */
static bool upscaler_corner_planes(const upscaler_prim_t *p,
      const unsigned *corner, double out[3][3])
{
   unsigned i;
   double w[3], least, most;
   const double x0  = p->cx[corner[0]], y0 = p->cy[corner[0]];
   const double x1  = p->cx[corner[1]], y1 = p->cy[corner[1]];
   const double x2  = p->cx[corner[2]], y2 = p->cy[corner[2]];
   const double det = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
   if (fabs(det) < 2.0)
      return false;
   w[0]  = p->plane[6][0] + p->plane[6][1] * x0 + p->plane[6][2] * y0;
   w[1]  = p->plane[6][0] + p->plane[6][1] * x1 + p->plane[6][2] * y1;
   w[2]  = p->plane[6][0] + p->plane[6][1] * x2 + p->plane[6][2] * y2;
   least = most = w[0];
   for (i = 1; i < 3; i++)
   {
      if (w[i] < least) least = w[i];
      if (w[i] > most)  most  = w[i];
   }
   if (most <= 0.0 || least < most / 256.0)
      return false;
   /* (each of its own scale, as the RSP gives them: to be alike) */
   w[0] /= most * det;
   w[1] /= most * det;
   out[0][1] = (y1 - y2) * w[0];
   out[0][2] = (x2 - x1) * w[0];
   out[0][0] = (x1 * y2 - x2 * y1) * w[0];
   out[1][1] = (y2 - y0) * w[1];
   out[1][2] = (x0 - x2) * w[1];
   out[1][0] = (x2 * y0 - x0 * y2) * w[1];
   for (i = 0; i < 3; i++)
      out[2][i] = p->plane[6][i] / most;
   return true;
}

/* The planes @pick of @p, and how far @q's differ from them, over the
 * pass's pixels from their centre; all scaled alike, to be of order one */
static void upscaler_planes_out(const double (*p)[3], const double (*q)[3],
      const unsigned *pick, double ax, double ay, double s, float *out)
{
   static const double one[3] = { 1.0, 0.0, 0.0 };
   unsigned i, k;
   double m = 0.0;
   double v[2][3][3];
   for (k = 0; k < 2; k++)
      for (i = 0; i < 3; i++)
      {
         const double *c = pick[i] == 7 ? one : (k ? q : p)[pick[i]];
         v[k][i][0] = c[0] + c[1] * ax + c[2] * ay;
         v[k][i][1] = c[1] / s;
         v[k][i][2] = c[2] / s;
      }
   for (i = 0; i < 3; i++)
      for (k = 0; k < 3; k++)
      {
         if (fabs(v[0][i][k]) > m) m = fabs(v[0][i][k]);
         v[1][i][k] -= v[0][i][k];
      }
   if (m == 0.0)
      m = 1.0;
   for (k = 0; k < 2; k++)
      for (i = 0; i < 3; i++)
      {
         /* (as the shader dots them with (x, y, 1)) */
         out[k * 9 + i * 3 + 0] = (float)(v[k][i][1] / m);
         out[k * 9 + i * 3 + 1] = (float)(v[k][i][2] / m);
         out[k * 9 + i * 3 + 2] = (float)(v[k][i][0] / m);
      }
}

/* Has @pl, upscaler_planes_out's, say too how much nearer each pixel was in the
 * frame before: the planes @q's are then scaled for their w to be to @p's as
 * the two are near, and the motion they give is the same at any scale. @x, @y:
 * a pixel of @p's, from the middle of the pass's image, that is @rx, @ry in
 * native pixels, @s of those to one. @affine: how it moved where @pl does not
 * say, or NULL where it did not; then that is all @pl says. Without @q it was
 * @near_by there. */
static void upscaler_planes_near(float *pl, const upscaler_prim_t *p, const upscaler_prim_t *q, double near_by,
      double rx, double ry, double x, double y, double s, const float *affine)
{
   double d[2] = { 0.0, 0.0 };
   double now, was, by = 1.0, w = 0.0, k;
   const bool any = pl[6] != 0.0f || pl[7] != 0.0f || pl[8] != 0.0f;
   unsigned i;
   if (any)
   {
      double l[2][2], r[2], det;
      w = pl[6] * x + pl[7] * y + pl[8];
      if (w == 0.0)
         return;
      /* (as upscaler_motion.h has it) */
      for (i = 0; i < 2; i++)
      {
         const float *a = &pl[3 * i], *c = &pl[9 + 3 * i];
         const double u = (a[0] * x + a[1] * y + a[2]) / w;
         l[i][0] = (double)a[0] + c[0] - u * ((double)pl[6] + pl[15]);
         l[i][1] = (double)a[1] + c[1] - u * ((double)pl[7] + pl[16]);
         r[i]    = (c[0] - u * pl[15]) * x + (c[1] - u * pl[16]) * y + (c[2] - u * pl[17]);
      }
      det = l[0][0] * l[1][1] - l[0][1] * l[1][0];
      if (det != 0.0)
      {
         d[0] = (r[1] * l[0][1] - r[0] * l[1][1]) / det;
         d[1] = (r[0] * l[1][0] - r[1] * l[0][0]) / det;
      }
   }
   else if (affine)
   {
      d[0] = (affine[0] * rx + affine[1] * ry + affine[2] - rx) * s;
      d[1] = (affine[3] * rx + affine[4] * ry + affine[5] - ry) * s;
   }
   now = upscaler_nearness(p, rx, ry);
   was = q ? upscaler_nearness(q, rx + d[0] / s, ry + d[1] / s) : near_by;
   /* (as far as can be is no distance; and twice as near is another thing) */
   if (now > 1e-5 && was > 1e-5 && was < now * 2.0 && now < was * 2.0)
      by = was / now;
   if (!any)
   {
      /* (less is what is allowed for without) */
      if (fabs(by - 1.0) >= 0.01)
      {
         pl[8]  = 1.0f;
         pl[17] = (float)(by - 1.0);
      }
      return;
   }
   k = ((double)pl[6] + pl[15]) * (x + d[0]) + ((double)pl[7] + pl[16]) * (y + d[1]) + ((double)pl[8] + pl[17]);
   if (k == 0.0)
      return;
   k = by * w / k;
   for (i = 0; i < 9; i++)
      pl[9 + i] = (float)(k * pl[9 + i] + (k - 1.0) * pl[i]);
}

/* Whether @p, the next of its frame's primitives, may show what is behind it:
 * not of the first layer of the frame, a sky over the cleared screen, which
 * is all those drawn alike. @layer: how the last was drawn, 0 for none yet;
 * @over: the first layer is done. */
static bool upscaler_blended(const upscaler_prim_t *p, uint64_t *layer, bool *over)
{
   const bool blended = (p->flags & RDP_UPSCALER_TRANSLUCENT) != 0;
   const uint64_t how = p->kind ? p->kind : p->signature;
   /* (the screen cleared, or a flat rectangle dimmed) */
   if ((p->flags & UPSCALER_FLAT) || ((p->flags & RDP_UPSCALER_RECT) && !p->texels && !blended))
      return false;
   if (!blended || (*layer && *layer != how))
      *over = true;
   *layer = how;
   return blended && *over;
}

/* The points of a primitive, and how far what is there was: over their x,
 * their y and 1 */
typedef struct upscaler_shape
{
   float x[UPSCALER_OUTLINE], y[UPSCALER_OUTLINE], z[UPSCALER_OUTLINE];
   double motion[6];
} upscaler_shape_t;

static void upscaler_put_outline(rdp_upscaler_outline_t *o, const upscaler_shape_t *shape,
      const float *plane, float writer_low, float writer_high)
{
   unsigned k;
   for (k = 0; k < 4; k++)
   {
      o->x[k] = shape->x[k];
      o->y[k] = shape->y[k];
      o->z[k] = shape->z[k];
   }
   for (k = 0; k < 2; k++)
   {
      o->last_x[k] = shape->x[4 + k];
      o->last_y[k] = shape->y[4 + k];
      o->last_z[k] = shape->z[4 + k];
   }
   o->writer_low  = writer_low;
   o->writer_high = writer_high;
   for (k = 0; k < 6; k++)
      o->motion[k] = (float)shape->motion[k];
   if (plane)
      memcpy(o->plane, plane, sizeof(o->plane));
   else
      memset(o->plane, 0, sizeof(o->plane));
}

/* A rectangle for the motion pass, as an outline or as six vertices: from
 * @x[0], @y[0] to @x[1], @y[1] in native pixels of the image, @move how far
 * its left, right, top and bottom are from where they were */
static void upscaler_put_rect(rdp_upscaler_outline_t *outline, rdp_upscaler_vertex_t *v,
      const rdp_upscaler_geometry_t *out, const float *x, const float *y, const double *move,
      float ox, float oy, float s, float depth, uint32_t writer, uint32_t novelty)
{
   static const unsigned char corners[6][2] = {
      { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
   const float writer_low  = (float)(writer & 0xffffu);
   const float writer_high = (float)(((writer >> 16) & 0xffu) | novelty);
   unsigned j;
   if (outline)
   {
      const double wide = x[1] - x[0], high = y[1] - y[0];
      upscaler_shape_t shape;
      memset(&shape, 0, sizeof(shape));
      /* (round the corners, and at the last of them for the rest) */
      for (j = 0; j < UPSCALER_OUTLINE; j++)
      {
         shape.x[j] = (x[j == 1 || j == 2] - ox) * s + out->jitter_x;
         shape.y[j] = (y[j >= 2] - oy) * s + out->jitter_y;
         shape.z[j] = depth;
      }
      shape.motion[0] = wide != 0.0 ? (move[1] - move[0]) / wide : 0.0;
      shape.motion[2] = move[0] * s - shape.motion[0] * shape.x[0];
      shape.motion[4] = high != 0.0 ? (move[3] - move[2]) / high : 0.0;
      shape.motion[5] = move[2] * s - shape.motion[4] * shape.y[0];
      upscaler_put_outline(outline, &shape, NULL, writer_low, writer_high);
   }
   for (j = 0; j < 6 && v; j++)
   {
      v[j].x        = (x[corners[j][0]] - ox) * s + out->jitter_x;
      v[j].y        = (y[corners[j][1]] - oy) * s + out->jitter_y;
      v[j].z        = depth;
      v[j].motion_x = (float)move[corners[j][0]] * s;
      v[j].motion_y = (float)move[corners[j][1] + 2] * s;
      memset(v[j].plane, 0, sizeof(v[j].plane));
      v[j].writer_low  = writer_low;
      v[j].writer_high = writer_high;
   }
}

/* Of the frame before, what was laid over its scene as rectangles and is not
 * where it was: their places, from 1, to @lifted; how many */
static unsigned upscaler_lifted(const rdp_upscaler_t *u, unsigned *lifted)
{
   unsigned count = 0;
   unsigned i;
   for (i = u->prev_count; i > 0 && count < UPSCALER_LIFTED; i--)
   {
      const upscaler_prim_t *q = &u->prev[i - 1];
      if (q->flags & (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE))
         break;
      if ((q->flags & RDP_UPSCALER_RECT) && q->signature && !q->stayed && !(q->flags & UPSCALER_FLAT))
         lifted[count++] = i;
   }
   return count;
}

/* What of @p, a rectangle in front of the scene that was @q, came out from
 * under @over, which was drawn after that: @x and @y, or false. (The depth of
 * both is the nearest there is, and does not tell.) */
static bool upscaler_laid_bare(const upscaler_prim_t *p, const upscaler_prim_t *q,
      const upscaler_prim_t *over, float s, float *x, float *y)
{
   const float move_x = q->x[0] - p->x[0];
   const float move_y = q->y[0] - p->y[0];
   /* (its edge was elsewhere by a part of a pixel, with the frame's jitter) */
   const float edge   = 1.0f / s;
   if (over <= q)
      return false;
   x[0] = over->x[0] - move_x - edge;
   x[1] = over->x[1] - move_x + edge;
   y[0] = over->y[0] - move_y - edge;
   y[1] = over->y[1] - move_y + edge;
   if (x[0] < p->x[0])
      x[0] = p->x[0];
   if (x[1] > p->x[1])
      x[1] = p->x[1];
   if (y[0] < p->y[0])
      y[0] = p->y[0];
   if (y[1] > p->y[1])
      y[1] = p->y[1];
   return x[0] < x[1] && y[0] < y[1];
}

/* How much of the screen @p is, in native pixels, at most a part of it: what
 * is off the screen is not of it */
static double upscaler_view_area(const upscaler_prim_t *p, const rdp_upscaler_framebuffer_t *fb)
{
   const double most = fb->width * (double)fb->height / 16.0;
   const double area = fabs(upscaler_area(p, upscaler_perms[0])) / 2.0;
   return area < most ? area : most;
}

/* Whether all of @p is given one depth: a sky is, which is not that near and
 * does not come nearer as the view goes on. (A wall seen straight from the
 * front is that rarely, and is known without.) */
static bool upscaler_view_even(const upscaler_prim_t *p)
{
   const double a    = upscaler_nearness(p, p->cx[0], p->cy[0]);
   const double b    = upscaler_nearness(p, p->cx[1], p->cy[1]);
   const double c    = upscaler_nearness(p, p->cx[2], p->cy[2]);
   const double most = a > b ? (a > c ? a : c) : (b > c ? b : c);
   return fabs(a - b) <= 0.0005 * most && fabs(a - c) <= 0.0005 * most;
}

/* What @p, that was @q, says of how the view moved: its corners, by @perm, or
 * without that the planes @pick, from its pixel at (@rx, @ry) half way to
 * those */
static void upscaler_view_known(rdp_upscaler_t *u, const upscaler_prim_t *p, const upscaler_prim_t *q,
      const unsigned *perm, const unsigned *pick, double rx, double ry, float ox, float oy,
      const rdp_upscaler_framebuffer_t *fb)
{
   const double weight = upscaler_view_area(p, fb);
   upscaler_view_sample_t sample;
   unsigned i, at;
   if (weight < 1.0)
      return;
   for (i = 0; i < 3; i++)
   {
      double *now = sample.now[i], *was = sample.was[i];
      now[0] = p->cx[i];
      now[1] = p->cy[i];
      if (perm)
      {
         was[0] = q->cx[perm[i]];
         was[1] = q->cy[perm[i]];
      }
      else
      {
         double d[2];
         now[0] = now[0] < ox ? ox : now[0] > ox + fb->width  ? ox + fb->width  : now[0];
         now[1] = now[1] < oy ? oy : now[1] > oy + fb->height ? oy + fb->height : now[1];
         now[0] = (now[0] + rx) / 2.0;
         now[1] = (now[1] + ry) / 2.0;
         if (!upscaler_plane_motion(p, q, pick, now[0], now[1], d))
            return;
         was[0] = now[0] + d[0];
         was[1] = now[1] + d[1];
      }
      now[2] = upscaler_nearness(p, now[0], now[1]);
      was[2] = upscaler_nearness(q, was[0], was[1]);
      sample.over_w[0][i] = p->plane[6][0] + p->plane[6][1] * now[0] + p->plane[6][2] * now[1];
      sample.over_w[1][i] = q->plane[6][0] + q->plane[6][1] * was[0] + q->plane[6][2] * was[1];
      if (now[2] <= 1e-5 || was[2] <= 1e-5 || sample.over_w[0][i] <= 0.0)
         return;
   }
   sample.weight = weight;
   at = u->view_seen++;
   if (at >= UPSCALER_VIEW_SAMPLES)
      /* (any of them as likely as any other) */
      at = (unsigned)(((uint64_t)(uint32_t)(at * 2654435761u) * (at + 1u)) >> 32);
   if (at < UPSCALER_VIEW_SAMPLES)
      u->view_samples[at] = sample;
}

/* The place @at after the movement @view: false where it is behind the eye */
static bool upscaler_view_apply(const double *view, const double *at, double *out)
{
   const double w = view[12] * at[0] + view[13] * at[1] + view[14] * at[2] + 1.0;
   unsigned i;
   if (w < 1e-3)
      return false;
   for (i = 0; i < 3; i++)
      out[i] = (view[4 * i] * at[0] + view[4 * i + 1] * at[1] + view[4 * i + 2] * at[2] + view[4 * i + 3]) / w;
   return true;
}

/* How near the farthest a depth can say is. A depth is one over how far away
 * it is less that, and w one over that alone, but for a scale: each triangle
 * that comes nearer says it. The middle one of @count, by their weights; 0
 * where too few do. Of the frame @before, or this. */
static double upscaler_view_far(const upscaler_view_sample_t *samples, unsigned count, bool before)
{
   double far_at[UPSCALER_VIEW_SAMPLES], weight[UPSCALER_VIEW_SAMPLES];
   double all    = 0.0;
   double so_far = 0.0;
   unsigned i, j, n = 0;
   for (i = 0; i < count; i++)
   {
      const upscaler_view_sample_t *v = &samples[i];
      const double (*at_of)[3]        = (const double (*)[3])(before ? v->was : v->now);
      const double *over_w            = v->over_w[before ? 1 : 0];
      unsigned near_by = 0, away = 0;
      double w_near, w_away, at;
      for (j = 1; j < 3; j++)
      {
         if (at_of[j][2] > at_of[near_by][2]) near_by = j;
         if (at_of[j][2] < at_of[away][2])    away    = j;
      }
      w_near = over_w[near_by];
      w_away = over_w[away];
      if (w_away <= 0.0 || w_near < 1.05 * w_away || at_of[near_by][2] < 1.05 * at_of[away][2])
         continue;
      at = (at_of[near_by][2] * w_away - at_of[away][2] * w_near) / (w_near - w_away);
      /* in its order */
      for (j = n++; j > 0 && far_at[j - 1] > at; j--)
      {
         far_at[j] = far_at[j - 1];
         weight[j] = weight[j - 1];
      }
      far_at[j] = at;
      weight[j] = v->weight;
      all      += v->weight;
   }
   if (n < UPSCALER_VIEW_LEAST)
      return 0.0;
   for (i = 0; i < n - 1; i++)
   {
      so_far += weight[i];
      if (so_far >= 0.5 * all)
         break;
   }
   return far_at[i] > 0.0 ? far_at[i] : 0.0;
}

/* The movement @view that takes the @count samples @of, or the first that
 * many, nearest to where they were, each by its @weight, or alike. How much
 * nearer each place was, and that times where it was, are each a plane over
 * where it is, as only a view moves. What they do not say, as where all are
 * on one plane, is that nothing moved. */
static bool upscaler_view_solve(const upscaler_view_sample_t *samples, const unsigned *of,
      const double *weight, unsigned count, double *view)
{
   double m[4][7];
   double sum = 0.0;
   unsigned i, j, k, n;
   memset(m, 0, sizeof(m));
   for (n = 0; n < count; n++)
   {
      const upscaler_view_sample_t *v = &samples[of ? of[n] : n];
      const double by                 = weight ? weight[n] : 1.0;
      if (by <= 0.0)
         continue;
      for (k = 0; k < 3; k++)
      {
         const double *a = v->now[k];
         const double *b = v->was[k];
         const double w  = a[2] / b[2];
         double row[7];
         row[0] = a[0];
         row[1] = a[1];
         row[2] = a[2];
         row[3] = 1.0;
         row[4] = b[0] * w;
         row[5] = b[1] * w;
         row[6] = w;
         for (i = 0; i < 4; i++)
            for (j = i; j < 7; j++)
               m[i][j] += by * row[i] * row[j];
      }
   }
   for (i = 0; i < 4; i++)
      sum += m[i][i];
   if (!(sum > 0.0))
      return false;
   sum *= 1e-9 / 4.0;
   for (i = 0; i < 4; i++)
   {
      m[i][i] += sum;
      for (j = 0; j < i; j++)
         m[i][j] = m[j][i];
   }
   m[0][4] += sum;
   m[1][5] += sum;
   m[3][6] += sum;
   for (i = 0; i < 4; i++)
   {
      if (!(m[i][i] > sum * 1e-6))
         return false;
      for (j = i + 1; j < 4; j++)
      {
         const double by = m[j][i] / m[i][i];
         for (k = i; k < 7; k++)
            m[j][k] -= by * m[i][k];
      }
   }
   for (k = 0; k < 3; k++)
      for (i = 4; i-- > 0;)
      {
         double v = m[i][4 + k];
         for (j = i + 1; j < 4; j++)
            v -= m[i][j] * m[j][4 + k];
         m[i][4 + k] = v / m[i][i];
      }
   if (!(m[3][6] > 1e-3))
      return false;
   for (i = 0; i < 4; i++)
   {
      view[i]     = m[i][4] / m[3][6];
      view[4 + i] = m[i][5] / m[3][6];
      view[8 + i] = i == 2 ? 1.0 / m[3][6] : 0.0;
      if (i < 3)
         view[12 + i] = m[i][6] / m[3][6];
   }
   return true;
}

/* How far from where it was the movement @view takes the farthest place of
 * @sample, squared, over how far that may be */
static double upscaler_view_off(const double *view, const upscaler_view_sample_t *sample, double unit)
{
   double most = 0.0;
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      const double dx    = sample->was[i][0] - sample->now[i][0];
      const double dy    = sample->was[i][1] - sample->now[i][1];
      const double loose = UPSCALER_VIEW_WITHIN * unit + UPSCALER_VIEW_LOOSE * sqrt(dx * dx + dy * dy);
      double to[3], off;
      if (!upscaler_view_apply(view, sample->now[i], to))
         return 1e9;
      to[0] -= sample->was[i][0];
      to[1] -= sample->was[i][1];
      off    = (to[0] * to[0] + to[1] * to[1]) / (loose * loose);
      if (off > most)
         most = off;
   }
   return most;
}

/* How much of the screen's @count samples went as @view says, but for @within of
 * what they may be off, squared; 0 as soon as that cannot be @least */
static double upscaler_view_agree(const double *view, const upscaler_view_sample_t *samples,
      unsigned count, double unit, double within, double all, double least)
{
   double part = 0.0;
   unsigned i;
   for (i = 0; i < count; i++)
   {
      if (upscaler_view_off(view, &samples[i], unit) < within)
         part += samples[i].weight;
      else if ((all -= samples[i].weight) <= least)
         return 0.0;
   }
   return part;
}

/* @view made to be that of all that went about its way, the closer the more */
static bool upscaler_view_refine(const upscaler_view_sample_t *samples, unsigned count,
      double unit, double *view)
{
   double weight[UPSCALER_VIEW_SAMPLES];
   double wide = 9.0;
   unsigned i, t;
   for (t = 0; t < 5; t++, wide = wide > 0.5 ? wide * 0.4 : wide)
   {
      for (i = 0; i < count; i++)
      {
         const double off = upscaler_view_off(view, &samples[i], unit) / wide;
         weight[i] = off < 4.0 ? samples[i].weight / ((1.0 + off) * (1.0 + off)) : 0.0;
      }
      if (!upscaler_view_solve(samples, NULL, weight, count, view))
         return false;
   }
   return true;
}

/* Whether two movements are about one, as a few of the samples have it */
static bool upscaler_view_same(const double *a, const double *b,
      const upscaler_view_sample_t *samples, unsigned count, double unit)
{
   unsigned i, same = 0;
   for (i = 0; i < 8; i++)
   {
      const double *at = samples[i * count / 8].now[0];
      double p[3], q[3];
      if (     upscaler_view_apply(a, at, p) && upscaler_view_apply(b, at, q)
            && fabs(p[0] - q[0]) < 8.0 * unit && fabs(p[1] - q[1]) < 8.0 * unit)
         same++;
   }
   return same >= 6;
}

/* How the view may have moved, of what is known of where things were: those
 * ways most of it went, by how much of the screen it is, the first the most.
 * In half widths of the image, @unit a native pixel, from its middle. How many
 * there are in @view, up to UPSCALER_VIEW_BEST; @went: how much of the whole
 * went the first. */
static unsigned upscaler_view_fit(const upscaler_view_sample_t *samples, unsigned count,
      double unit, double (*view)[15], double *went)
{
   double upto[UPSCALER_VIEW_SAMPLES];
   double parts[UPSCALER_VIEW_BEST];
   double all     = 0.0;
   double missing = 1.0;
   uint32_t dice  = 1;
   unsigned i, k, t, found = 0;
   *went = 0.0;
   if (count < UPSCALER_VIEW_LEAST)
      return 0;
   for (i = 0; i < count; i++)
      upto[i] = all += samples[i].weight;
   /* until one of nothing but what is right has most likely been made */
   for (t = 0; t < UPSCALER_VIEW_GUESSES && missing > 0.01; t++)
   {
      unsigned some[UPSCALER_VIEW_GUESS];
      double guess[15];
      double part, right;
      for (i = 0; i < UPSCALER_VIEW_GUESS; i++)
      {
         unsigned low = 0, high = count - 1;
         double at;
         dice = dice * 1664525u + 1013904223u;
         at   = all * (dice / 4294967296.0);
         while (low < high)
         {
            const unsigned mid = (low + high) / 2;
            if (upto[mid] <= at)
               low = mid + 1;
            else
               high = mid;
         }
         some[i] = low;
      }
      if (upscaler_view_solve(samples, some, NULL, UPSCALER_VIEW_GUESS, guess))
      {
         /* (a guess of so few is off by more) */
         part = upscaler_view_agree(guess, samples, count, unit, 4.0, all,
               found < UPSCALER_VIEW_BEST ? 0.0 : parts[found - 1]);
         if (part > 0.0)
         {
            for (k = 0; k < found; k++)
               if (upscaler_view_same(guess, view[k], samples, count, unit))
                  break;
            if (k == found && found < UPSCALER_VIEW_BEST)
               parts[found++] = 0.0;
            else if (k == found)
               k--;
            if (part > parts[k])
            {
               /* in its order */
               for (; k > 0 && parts[k - 1] < part; k--)
               {
                  parts[k] = parts[k - 1];
                  memcpy(view[k], view[k - 1], sizeof(guess));
               }
               parts[k] = part;
               memcpy(view[k], guess, sizeof(guess));
            }
         }
      }
      right   = found ? parts[0] / all : 0.0;
      missing = 1.0;
      for (i = 0; i <= t; i++)
         missing *= 1.0 - right * right * right;
   }
   if (found)
      *went = parts[0] / all;
   return found;
}

static bool upscaler_cell_put(rdp_upscaler_t *u, unsigned cell, uint32_t index)
{
   if (!upscaler_grow((void**)&u->cells, &u->cap_cells, u->num_cells + 1, sizeof(*u->cells)))
      return false;
   u->cells[u->num_cells].index = index;
   u->cells[u->num_cells].next  = u->cell_first[cell];
   u->cell_first[cell]          = ++u->num_cells;
   return true;
}

/* The triangles of the frame before that wrote their depth, by the cells of the
 * screen, from (@ox, @oy), they are in */
static void upscaler_make_cells(rdp_upscaler_t *u, float ox, float oy, const rdp_upscaler_framebuffer_t *fb)
{
   const float wide = UPSCALER_CELLS_WIDE / (float)fb->width;
   const float high = UPSCALER_CELLS_HIGH / (float)fb->height;
   unsigned i;
   int x, y;
   if (u->cells_made)
      return;
   u->cells_made = true;
   u->num_cells  = 0;
   memset(u->cell_first, 0, sizeof(u->cell_first));
   for (i = 0; i < u->prev_count; i++)
   {
      const upscaler_prim_t *q = &u->prev[i];
      float x0, x1, y0, y1;
      int from_x, to_x, from_y, to_y;
      if ((q->flags & RDP_UPSCALER_RECT) || !(q->flags & RDP_UPSCALER_DEPTH_WRITE) || !q->signature)
         continue;
      x0 = x1 = q->cx[0];
      y0 = y1 = q->cy[0];
      for (x = 1; x < 3; x++)
      {
         if (q->cx[x] < x0) x0 = q->cx[x];
         if (q->cx[x] > x1) x1 = q->cx[x];
         if (q->cy[x] < y0) y0 = q->cy[x];
         if (q->cy[x] > y1) y1 = q->cy[x];
      }
      /* (upscaler_inside has it a pixel larger) */
      x0 = (x0 - 1.0f - ox) * wide;
      x1 = (x1 + 1.0f - ox) * wide;
      y0 = (y0 - 1.0f - oy) * high;
      y1 = (y1 + 1.0f - oy) * high;
      if (!(x1 >= 0.0f && y1 >= 0.0f && x0 <= UPSCALER_CELLS_WIDE && y0 <= UPSCALER_CELLS_HIGH))
         continue;
      from_x = x0 > 0.0f ? (int)x0 : 0;
      from_y = y0 > 0.0f ? (int)y0 : 0;
      to_x   = x1 < UPSCALER_CELLS_WIDE - 1 ? (int)x1 : UPSCALER_CELLS_WIDE - 1;
      to_y   = y1 < UPSCALER_CELLS_HIGH - 1 ? (int)y1 : UPSCALER_CELLS_HIGH - 1;
      if ((to_x - from_x + 1) * (to_y - from_y + 1) > UPSCALER_CELLS_MOST)
      {
         if (!upscaler_cell_put(u, UPSCALER_CELLS_WIDE * UPSCALER_CELLS_HIGH, i))
            return;
         continue;
      }
      for (y = from_y; y <= to_y; y++)
         for (x = from_x; x <= to_x; x++)
            if (!upscaler_cell_put(u, y * UPSCALER_CELLS_WIDE + x, i))
               return;
   }
}

/* The next after @at, or the first where that is 0, of the frame before's that
 * are drawn as @p is, in its part of the screen, and have (@x, @y) in them;
 * NULL: no other.
 * @large: whether it is at the large ones, false for the first. */
static const upscaler_prim_t *upscaler_cell_next(const rdp_upscaler_t *u, unsigned cell,
      const upscaler_prim_t *p, double x, double y, uint32_t *at, bool *large)
{
   uint32_t next = *at ? u->cells[*at - 1].next : u->cell_first[cell];
   for (;;)
   {
      const upscaler_prim_t *q;
      if (!next)
      {
         if (*large)
            return NULL;
         *large = true;
         next   = u->cell_first[UPSCALER_CELLS_WIDE * UPSCALER_CELLS_HIGH];
         if (!next)
            return NULL;
      }
      q = &u->prev[u->cells[next - 1].index];
      if (q->signature == p->signature && q->part == p->part && upscaler_inside(q, x, y))
      {
         *at = next;
         return q;
      }
      next = u->cells[next - 1].next;
   }
}

/* Of the frame before the triangle that is what @p is where the view's
 * movement has @p's pixel at (@rx, @ry), at (@x, @y) and @near_by, or NULL:
 * then it is another that was there, or it went its own way. @pick: the
 * planes that say so too, of one that shows there what @p does; without
 * @unlike it is to, within @apart, and @stretch pixels farther 8 pixels right
 * and down of there. *@alike: whether it does. */
static const upscaler_prim_t *upscaler_match_view(const rdp_upscaler_t *u, unsigned cell,
      const upscaler_prim_t *p, double rx, double ry, double x, double y, double near_by,
      const double (*stretch)[2], double apart, bool unlike, unsigned *pick, bool *alike)
{
   static const unsigned texels[3] = { 2, 3, 6 };
   const upscaler_prim_t *best = NULL;
   double least                = UPSCALER_VIEW_NEAR * near_by;
   const upscaler_prim_t *q;
   uint32_t at = 0;
   bool large  = false;
   *alike      = false;
   while ((q = upscaler_cell_next(u, cell, p, x, y, &at, &large)))
   {
      unsigned planes[3], k;
      double off, d[2];
      bool shows;
      off = fabs(upscaler_nearness(q, x, y) - near_by);
      if (off >= UPSCALER_VIEW_NEAR * near_by)
         continue;
      /* (the texels of one given by its vertices, not how much of each of
       * those it is there: it may be cut another way) */
      if (p->picture == 2 && q->picture == 2)
      {
         memcpy(planes, texels, sizeof(planes));
         shows = upscaler_plane_motion(p, q, planes, rx, ry, d);
      }
      else
         shows = upscaler_pick_planes(p, q, rx, ry, planes, d) && planes[0] == 4;
      shows = shows && fabs(rx + d[0] - x) < apart && fabs(ry + d[1] - y) < apart;
      for (k = 0; k < 2 && shows; k++)
      {
         double to[2];
         shows = upscaler_plane_motion(p, q, planes, k ? rx : rx + 8.0, k ? ry + 8.0 : ry, to)
            && fabs(to[0] - d[0] - stretch[k][0]) < 8.0 * UPSCALER_VIEW_STRAIN
            && fabs(to[1] - d[1] - stretch[k][1]) < 8.0 * UPSCALER_VIEW_STRAIN;
      }
      if ((!shows && (!unlike || off >= UPSCALER_VIEW_THERE * near_by)) || (*alike && !shows) || (*alike == shows && off >= least))
         continue;
      least  = off;
      best   = q;
      *alike = shows;
      if (shows)
         memcpy(pick, planes, sizeof(planes));
   }
   return best;
}

/* Where @stray, @p, was after all: by @dx, @dy render pixels away, or as the
 * planes @pl say. What the renderer draws from may be written to only. */
static void upscaler_stray_out(const upscaler_stray_t *stray, const upscaler_prim_t *p, uint32_t novelty,
      double dx, double dy, const float *pl, rdp_upscaler_vertex_t *vertices, rdp_upscaler_outline_t *outlines)
{
   const float writer_high = (float)(((p->writer >> 16) & 0xffu) | novelty);
   unsigned j;
   if (outlines)
   {
      rdp_upscaler_outline_t *o = &outlines[stray->first];
      for (j = 0; j < 6; j++)
         o->motion[j] = j == 2 ? (float)dx : j == 5 ? (float)dy : 0.0f;
      memcpy(o->plane, pl, sizeof(o->plane));
      o->writer_high = writer_high;
      return;
   }
   for (j = 0; j < stray->count; j++)
   {
      rdp_upscaler_vertex_t *v = &vertices[stray->first + j];
      v->motion_x    = (float)dx;
      v->motion_y    = (float)dy;
      v->writer_high = writer_high;
      memcpy(v->plane, pl, sizeof(v->plane));
   }
}

/* The view as its movement was found: @view over what is @unit a native pixel
 * from (@mid_x, @mid_y), and as near as it is and @far_at over @depth */
typedef struct upscaler_view_moved
{
   double view[15];
   double mid_x, mid_y, unit;
   double far_at, depth;   /* that of the frame before is @far_was */
   double far_was;
} upscaler_view_moved_t;

/* A triangle's place, which the view's movement has elsewhere */
typedef struct upscaler_view_place
{
   double x, y;            /* a pixel of it, */
   double move[2];         /* how far from there it was, */
   double near_by;         /* and how near */
   double stretch[2][2];   /* how much farther 8 pixels right, and down, are */
   double slope[3];        /* its nearness over the screen, as the view has it */
   double apart;           /* how many pixels off that may be */
} upscaler_view_place_t;

/* The samples as the view is to have them */
static void upscaler_view_measure(const upscaler_view_moved_t *m, upscaler_view_sample_t *samples, unsigned count)
{
   unsigned i, j;
   for (i = 0; i < count; i++)
      for (j = 0; j < 6; j++)
      {
         double *at = j > 2 ? samples[i].was[j - 3] : samples[i].now[j];
         at[0] = (at[0] - m->mid_x) * m->unit;
         at[1] = (at[1] - m->mid_y) * m->unit;
         at[2] = (at[2] + (j > 2 ? m->far_was : m->far_at)) / m->depth;
      }
}

/* Where @p's pixel at (@rx, @ry) went as the view did. False where that cannot
 * be said. */
static bool upscaler_view_place(const upscaler_view_moved_t *m, const upscaler_prim_t *p,
      double rx, double ry, upscaler_view_place_t *out)
{
   const double unit = m->unit;
   double at[3], to[3];
   double *n = out->slope;
   unsigned k;
   at[2] = upscaler_nearness_slope(p, rx, ry, n + 1);
   if (at[2] <= 1e-5)
      return false;
   n[1] /= unit * m->depth;
   n[2] /= unit * m->depth;
   at[0] = (rx - m->mid_x) * unit;
   at[1] = (ry - m->mid_y) * unit;
   at[2] = (at[2] + m->far_at) / m->depth;
   n[0]  = at[2] - n[1] * at[0] - n[2] * at[1];
   if (!upscaler_view_apply(m->view, at, to) || to[2] <= 0.0)
      return false;
   out->x       = rx;
   out->y       = ry;
   out->move[0] = to[0] / unit + m->mid_x - rx;
   out->move[1] = to[1] / unit + m->mid_y - ry;
   out->near_by = to[2] * m->depth - m->far_was;
   for (k = 0; k < 2; k++)
   {
      double by[3], went[3];
      by[0] = at[0] + (k ? 0.0 : 8.0 * unit);
      by[1] = at[1] + (k ? 8.0 * unit : 0.0);
      by[2] = at[2] + 8.0 * unit * n[1 + k];
      if (!upscaler_view_apply(m->view, by, went))
         return false;
      out->stretch[k][0] = (went[0] - to[0]) / unit - (k ? 0.0 : 8.0);
      out->stretch[k][1] = (went[1] - to[1]) / unit - (k ? 8.0 : 0.0);
   }
   out->apart = UPSCALER_VIEW_APART * (UPSCALER_VIEW_WITHIN + UPSCALER_VIEW_LOOSE
         * sqrt(out->move[0] * out->move[0] + out->move[1] * out->move[1]));
   return true;
}

/* How far from where it is said to have been @stray was by the view */
static double upscaler_stray_off(const upscaler_stray_t *stray, const upscaler_view_place_t *at)
{
   const double x = fabs(at->move[0] - stray->move[0]);
   const double y = fabs(at->move[1] - stray->move[1]);
   return x > y ? x : y;
}

/* Whether @stray may well have been where it is said to: as near as the view
 * has it, and off to one side alone. What is known of the view, off a floor or
 * a wall, says less of what is not on it, and is off by how far that is from
 * it: along the one or the other. */
static bool upscaler_stray_beside(const upscaler_stray_t *stray, const upscaler_view_place_t *at)
{
   double near_by;
   if (!stray->known)
      return false;
   if (     fabs(at->move[0] - stray->move[0]) >= at->apart
         && fabs(at->move[1] - stray->move[1]) >= at->apart)
      return false;
   near_by = upscaler_nearness(stray->was, at->x + stray->move[0], at->y + stray->move[1]);
   return fabs(near_by - at->near_by) < UPSCALER_VIEW_LEVEL * at->near_by;
}

/* The cell of the screen (@x, @y) is in, which is on it */
static unsigned upscaler_view_cell(double x, double y, const rdp_upscaler_framebuffer_t *fb)
{
   unsigned cx = (unsigned)(x * UPSCALER_CELLS_WIDE / fb->width);
   unsigned cy = (unsigned)(y * UPSCALER_CELLS_HIGH / fb->height);
   if (cx > UPSCALER_CELLS_WIDE - 1) cx = UPSCALER_CELLS_WIDE - 1;
   if (cy > UPSCALER_CELLS_HIGH - 1) cy = UPSCALER_CELLS_HIGH - 1;
   return cy * UPSCALER_CELLS_WIDE + cx;
}

/* upscaler_match_view, where that is on the screen */
static const upscaler_prim_t *upscaler_stray_match(const rdp_upscaler_t *u, const upscaler_prim_t *p,
      const upscaler_view_place_t *at, float ox, float oy,
      const rdp_upscaler_framebuffer_t *fb, bool unlike, unsigned *pick, bool *alike)
{
   const double x = at->x + at->move[0];
   const double y = at->y + at->move[1];
   *alike = false;
   if (x < ox || x > ox + fb->width || y < oy || y > oy + fb->height)
      return NULL;
   return upscaler_match_view(u, upscaler_view_cell(x - ox, y - oy, fb), p, at->x, at->y, x, y, at->near_by,
         (const double (*)[2])at->stretch, at->apart, unlike, pick, alike);
}

/* What the triangles say of the view as @m has its movement: those that went as
 * it has it, and those it finds. How much of all there is that is. Of each
 * @step'th of them in @part of the screen. */
static double upscaler_view_gather(rdp_upscaler_t *u, const upscaler_record_t *rec,
      const rdp_upscaler_framebuffer_t *fb, float ox, float oy, const upscaler_view_moved_t *m, uint32_t part, unsigned step)
{
   double all = 0.0, some = 0.0;
   unsigned i;
   u->view_seen = 0;
   for (i = 0; i < u->num_strays; i += step)
   {
      const upscaler_stray_t *stray = &u->strays[i];
      const upscaler_prim_t *p      = &rec->prims[stray->prim];
      double area;
      const upscaler_prim_t *q;
      upscaler_view_place_t at;
      double rx, ry;
      unsigned pick[3];
      bool alike;
      if (p->part != part)
         continue;
      area = upscaler_view_area(p, fb);
      all += area;
      upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
      if (!upscaler_view_place(m, p, rx, ry, &at))
         continue;
      if (stray->known && upscaler_stray_off(stray, &at) < at.apart)
         upscaler_view_known(u, p, stray->was, stray->corners ? stray->of : NULL, stray->of, rx, ry, ox, oy, fb);
      else if ((q = upscaler_stray_match(u, p, &at, ox, oy, fb, false, pick, &alike)))
         upscaler_view_known(u, p, q, NULL, pick, rx, ry, ox, oy, fb);
      else
      {
         if (upscaler_stray_beside(stray, &at))
            upscaler_view_known(u, p, stray->was, stray->corners ? stray->of : NULL, stray->of, rx, ry, ox, oy, fb);
         continue;
      }
      some += area;
   }
   return all > 0.0 ? some / all : 0.0;
}

#define UPSCALER_LIT_NOW  0x80000000u
#define UPSCALER_LIT_MANY 0x40000000u

/* What @p is drawn with and how its vertices are lit, by which one of a
 * landscape is told from the next of its tile; 0 where that is not known. (Not
 * the shade's alpha: that is how much fog there is, or it may be.) */
static uint64_t upscaler_lit(const upscaler_prim_t *p)
{
   const uint32_t taken = p->shade_taken & 0xffffff00u;
   uint64_t h           = p->signature;
   unsigned i;
   if (!(p->flags & UPSCALER_VERTICES) || !(p->flags & RDP_UPSCALER_DEPTH_WRITE) || !taken || !h)
      return 0;
   for (i = 0; i < 3; i++)
      h = rdp_upscaler_hash(h, p->shade[i] & taken);
   return h ? h : 1;
}

/* The samples of those of the triangles in the part @which of the screen that
 * are lit as but one was in the frame before, and no other is now: that is
 * where they were. How many. */
static unsigned upscaler_view_tell_lit(rdp_upscaler_t *u, const upscaler_record_t *rec,
      const rdp_upscaler_framebuffer_t *fb, float ox, float oy, uint32_t which)
{
   static const unsigned own[3] = { 0, 1, 2 };
   unsigned i, round;
   u->view_seen = 0;
   upscaler_table_clear(&u->lit);
   for (i = 0; i < u->prev_count; i++)
   {
      const upscaler_prim_t *q = &u->prev[i];
      const uint64_t h         = q->part == which ? upscaler_lit(q) : 0;
      uint32_t *slot           = h ? upscaler_table_get(&u->lit, h) : NULL;
      if (slot)
         *slot = *slot ? UPSCALER_LIT_MANY : i + 1;
   }
   for (round = 0; round < 2; round++)
      for (i = 0; i < u->num_strays; i++)
      {
         const upscaler_prim_t *p = &rec->prims[u->strays[i].prim];
         const uint64_t h         = p->part == which ? upscaler_lit(p) : 0;
         uint32_t *slot;
         if (!h || !(slot = upscaler_table_get(&u->lit, h)) || !*slot || (*slot & UPSCALER_LIT_MANY))
            continue;
         if (!round)
            *slot = *slot & UPSCALER_LIT_NOW ? UPSCALER_LIT_MANY : *slot | UPSCALER_LIT_NOW;
         else
            upscaler_view_known(u, p, &u->prev[(*slot & ~UPSCALER_LIT_NOW) - 1], own, own,
                  0.0, 0.0, ox, oy, fb);
      }
   return u->view_seen < UPSCALER_VIEW_SAMPLES ? u->view_seen : UPSCALER_VIEW_SAMPLES;
}

/* How the view moved, of what the frame's triangles say: the ways most of them
 * went are made out first, and the one before it, which it may go on with, and
 * hold where those are. That is right which finds the most. What went as that
 * has it, or is found by it, says more, until all the screen does. False where
 * it is not of enough of them. @went: how much of all did at once. That of the
 * player whose part of the screen is @which. */
static bool upscaler_view_find(rdp_upscaler_t *u, const upscaler_record_t *rec,
      const rdp_upscaler_framebuffer_t *fb, float ox, float oy, uint32_t which,
      upscaler_view_moved_t *m, double *went)
{
   double views[2 * UPSCALER_VIEW_BEST + 1][15];
   double part = 0.0;
   unsigned count, i, t, found, lit;
   const bool given = u->view_known[which];
   u->view_known[which] = false;
   u->view_seen         = 0;
   for (i = 0; i < u->num_strays; i++)
   {
      const upscaler_stray_t *stray = &u->strays[i];
      const upscaler_prim_t *p      = &rec->prims[stray->prim];
      double rx, ry;
      if (!stray->known || p->part != which)
         continue;
      upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
      upscaler_view_known(u, p, stray->was, stray->corners ? stray->of : NULL, stray->of, rx, ry, ox, oy, fb);
   }
   count = u->view_seen < UPSCALER_VIEW_SAMPLES ? u->view_seen : UPSCALER_VIEW_SAMPLES;
   if (count < UPSCALER_VIEW_LEAST)
      return false;
   m->mid_x   = ox + fb->width / 2.0;
   m->mid_y   = oy + fb->height / 2.0;
   m->unit    = 2.0 / fb->width;
   m->far_at  = upscaler_view_far(u->view_samples, count, false);
   m->far_was = upscaler_view_far(u->view_samples, count, true);
   /* (one, but for how well each is known, unless the game has another) */
   if (fabs(m->far_at - m->far_was) < 0.03 * m->far_at)
      m->far_at = m->far_was = (m->far_at + m->far_was) / 2.0;
   m->depth   = 0.0;
   for (i = 0; i < count; i++)
      m->depth += u->view_samples[i].now[0][2] + m->far_at;
   m->depth /= count;
   upscaler_view_measure(m, u->view_samples, count);
   found = upscaler_view_fit(u->view_samples, count, m->unit, views, went);
   if (*went >= UPSCALER_VIEW_ALL)
   {
      memcpy(m->view, views[0], sizeof(m->view));
      upscaler_view_refine(u->view_samples, count, m->unit, m->view);
      return true;
   }
   /* (most of a landscape may have taken the next of its tile for its own, and
    * all of them alike, as if the view had moved less by one: not those that
    * are lit as no other is) */
   lit = upscaler_view_tell_lit(u, rec, fb, ox, oy, which);
   if (lit >= UPSCALER_VIEW_LIT)
   {
      double some;
      unsigned more;
      upscaler_view_measure(m, u->view_samples, lit);
      more = upscaler_view_fit(u->view_samples, lit, m->unit, views + found, &some);
      if (some >= UPSCALER_VIEW_LIT_ALL)
      {
         memmove(views, views + found, more * sizeof(*views));
         found = 0;
      }
      found += more;
   }
   if (given)
   {
      memcpy(views[found], u->view[which], sizeof(u->view[which]));
      /* (of another measure of nearness) */
      for (i = 2; i < 15; i += 4)
         views[found][i] *= m->depth / u->view_depth[which];
      for (i = 8; i < 12; i++)
         views[found][i] *= u->view_depth[which] / m->depth;
      found++;
   }
   upscaler_make_cells(u, ox, oy, fb);
   for (i = 0; i < found; i++)
   {
      double finds;
      memcpy(m->view, views[i], sizeof(m->view));
      finds = upscaler_view_gather(u, rec, fb, ox, oy, m, which, 1 + u->num_strays / UPSCALER_VIEW_JUDGES);
      if (finds > part)
      {
         part = finds;
         memcpy(views[0], views[i], sizeof(m->view));
      }
   }
   if (part <= 0.0)
      return false;
   memcpy(m->view, views[0], sizeof(m->view));
   part = upscaler_view_gather(u, rec, fb, ox, oy, m, which, 1 + u->num_strays / UPSCALER_VIEW_TELL);
   for (t = 0; t < UPSCALER_VIEW_ROUNDS; t++)
   {
      double finds;
      count = u->view_seen < UPSCALER_VIEW_SAMPLES ? u->view_seen : UPSCALER_VIEW_SAMPLES;
      if (count < UPSCALER_VIEW_LEAST)
         break;
      upscaler_view_measure(m, u->view_samples, count);
      if (!upscaler_view_refine(u->view_samples, count, m->unit, m->view))
         break;
      finds = upscaler_view_gather(u, rec, fb, ox, oy, m, which, 1 + u->num_strays / UPSCALER_VIEW_TELL);
      if (finds < part)
         break;
      part = finds;
      memcpy(views[0], m->view, sizeof(m->view));
   }
   memcpy(m->view, views[0], sizeof(m->view));
   if (part < UPSCALER_VIEW_PART)
      return false;
   memcpy(u->view[which], m->view, sizeof(m->view));
   u->view_depth[which] = m->depth;
   u->view_known[which] = true;
   return true;
}

/* Whether all that is @p's in the frame before, where the view has it, is
 * farther than it was: nothing hid it then, and the view is not known well
 * there */
static bool upscaler_view_beyond(const rdp_upscaler_t *u, const upscaler_prim_t *p, const upscaler_view_place_t *at,
      float ox, float oy, const rdp_upscaler_framebuffer_t *fb)
{
   const double x = at->x + at->move[0];
   const double y = at->y + at->move[1];
   const upscaler_prim_t *q;
   uint32_t from = 0;
   bool large    = false;
   bool beyond   = false;
   unsigned cell;
   if (x < ox || x > ox + fb->width || y < oy || y > oy + fb->height)
      return false;
   cell = upscaler_view_cell(x - ox, y - oy, fb);
   while ((q = upscaler_cell_next(u, cell, p, x, y, &from, &large)))
   {
      if (upscaler_nearness(q, x, y) > (1.0 - 2.0 * UPSCALER_VIEW_THERE) * at->near_by)
         return false;
      beyond = true;
   }
   return beyond;
}

/* @stray, @p, was where the view's movement has it, @at: as @pick, its planes
 * and those of what it was, @q, say, or without as the plane it is in went. @q
 * is NULL where nothing is known to have been it. */
static void upscaler_stray_follow(const upscaler_stray_t *stray, upscaler_prim_t *p, const upscaler_prim_t *q,
      const upscaler_view_moved_t *m, const upscaler_view_place_t *at, const unsigned *pick, float s,
      rdp_upscaler_vertex_t *vertices, rdp_upscaler_outline_t *outlines)
{
   static const unsigned own[3] = { 0, 1, 2 };
   const double x   = at->x + at->move[0];
   const double y   = at->y + at->move[1];
   uint32_t novelty = stray->novelty & UPSCALER_FRONT;
   uint32_t fade, changes;
   float affine[6]  = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
   float pl[18];
   affine[2] = (float)at->move[0];
   affine[5] = (float)at->move[1];
   if (pick)
      upscaler_planes_out((const double (*)[3])p->plane, (const double (*)[3])q->plane, pick,
            m->mid_x, m->mid_y, s, pl);
   else
   {
      /* (over 1, x and y in native pixels) */
      double now[3][3], was[3][3];
      unsigned k;
      for (k = 0; k < 3; k++)
      {
         const double *row = &m->view[k == 2 ? 12 : 4 * k];
         const double one  = k == 2 ? 1.0 : row[3];
         now[k][1] = (row[0] + row[2] * at->slope[1]) * m->unit;
         now[k][2] = (row[1] + row[2] * at->slope[2]) * m->unit;
         now[k][0] = one + row[2] * at->slope[0] - now[k][1] * m->mid_x - now[k][2] * m->mid_y;
         was[k][0] = k == 0 ? -m->mid_x * m->unit : k == 1 ? -m->mid_y * m->unit : 1.0;
         was[k][1] = k == 0 ? m->unit : 0.0;
         was[k][2] = k == 1 ? m->unit : 0.0;
      }
      upscaler_planes_out((const double (*)[3])now, (const double (*)[3])was, own, m->mid_x, m->mid_y, s, pl);
   }
   upscaler_planes_near(pl, p, pick ? q : NULL, at->near_by, at->x, at->y, (at->x - m->mid_x) * s, (at->y - m->mid_y) * s, s, affine);
   p->owed[0] = p->owed[1] = 0.0;
   if (q)
   {
      fade     = upscaler_fade(p, q, upscaler_shade_apart(p, q, own, at->x, at->y, x, y));
      changes  = upscaler_changes(p, q, s) << RDP_UPSCALER_FADE_SHIFT;
      novelty |= changes > fade ? changes : fade;
   }
   upscaler_stray_out(stray, p, novelty, at->move[0] * s, at->move[1] * s, pl, vertices, outlines);
}

/* The triangles that took another for theirs, or found none: a landscape cut
 * anew as it comes nearer, one of the same tile over and over. The view's
 * movement says where they were, where the frame before had their surface
 * there: that of the player whose @part of the screen it is. */
static void upscaler_follow_view(rdp_upscaler_t *u, const upscaler_record_t *rec,
      const rdp_upscaler_framebuffer_t *fb, float ox, float oy, float s,
      uint32_t part, rdp_upscaler_vertex_t *vertices, rdp_upscaler_outline_t *outlines)
{
   static const float none[18];
   const float *edge = rec->parts[part];
   upscaler_view_moved_t m;
   double went;
   unsigned i, round;

   if (!upscaler_view_find(u, rec, fb, ox, oy, part, &m, &went))
      return;
   upscaler_table_clear(&u->view_votes);
   upscaler_make_cells(u, ox, oy, fb);
   /* Those that show there what they do first. Then what is of the scenery, as
    * others of its picture are that went with the view, and says it was
    * elsewhere: that is another it took for its own. What goes by itself has
    * no others that did. Where nothing is that it is, it was off the screen,
    * or hidden, or cut another way: which of them the motion pass sees, and it
    * has no history for this one frame, or it has. */
   for (round = 0; round < 2; round++)
      for (i = 0; i < u->num_strays; i++)
      {
         upscaler_stray_t *stray = &u->strays[i];
         upscaler_prim_t *p      = &rec->prims[stray->prim];
         const upscaler_prim_t *q;
         upscaler_view_place_t at;
         uint32_t *votes;
         double rx, ry, off;
         unsigned pick[3];
         bool alike;

         if (p->part != part)
            continue;
         if (round ? !stray->astray : stray->known && went >= UPSCALER_VIEW_ALL)
            continue;
         upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
         if (!upscaler_view_place(&m, p, rx, ry, &at))
            continue;
         off = upscaler_stray_off(stray, &at);
         if (!round)
         {
            q     = NULL;
            votes = upscaler_table_get(&u->view_votes, p->signature);
            if (     (stray->known && off < at.apart)
                  || (q = upscaler_stray_match(u, p, &at, ox, oy, fb, false, pick, &alike)))
            {
               if (votes && (*votes & 0xffffu) < 0xffffu)
                  *votes += 1u;
               if (q)
                  upscaler_stray_follow(stray, p, q, &m, &at, pick, s, vertices, outlines);
               continue;
            }
            stray->astray = !upscaler_stray_beside(stray, &at);
            if (!stray->astray)
               continue;
            if (stray->known && votes && *votes < 0xffff0000u)
               *votes += 1u << 16;
            continue;
         }
         votes = upscaler_table_get(&u->view_votes, p->signature);
         q     = upscaler_stray_match(u, p, &at, ox, oy, fb, true, pick, &alike);
         if (     (stray->known || !q)
               && (!votes || (*votes & 0xffffu) < 2 || (*votes & 0xffffu) * 2 < *votes >> 16))
            continue;
         if (!q && upscaler_view_beyond(u, p, &at, ox, oy, fb))
            continue;
         /* (an edge of the screen is where the view is known the least) */
         if (!q && stray->known && off < 2.0 * at.apart)
            continue;
         /* (off its part of the screen it is another player's that is there) */
         rx += at.move[0];
         ry += at.move[1];
         if (     !q && rec->num_parts > 1 && (rx < edge[0] || ry < edge[1] || rx > edge[2] || ry > edge[3])
               && rx >= ox && ry >= oy && rx <= ox + fb->width && ry <= oy + fb->height)
         {
            p->owed[0] = p->owed[1] = 0.0;
            upscaler_stray_out(stray, p, (stray->novelty & UPSCALER_FRONT) | UPSCALER_FRESH, 0.0, 0.0, none,
                  vertices, outlines);
         }
         else
            upscaler_stray_follow(stray, p, q, &m, &at, NULL, s, vertices, outlines);
      }
}

static void upscaler_build(rdp_upscaler_t *u, const upscaler_record_t *rec,
      const rdp_upscaler_framebuffer_t *fb, unsigned scale, bool still,
      rdp_upscaler_outlines_fn outlines_of, void *ctx,
      rdp_upscaler_geometry_t *out)
{
   unsigned i, j;
   unsigned room         = 0;
   rdp_upscaler_vertex_t *vertices  = NULL;
   rdp_upscaler_outline_t *outlines = NULL;
   /* vertices, or outlines */
   unsigned num_vertices = 0;
   unsigned num_draws    = 0;
   uint32_t offset       = (fb->origin - rec->addr) >> rec->size_log2;
   float ox              = (float)(offset % rec->stride);
   float oy              = (float)(offset / rec->stride);
   float s               = (float)scale;
   unsigned overlay      = 0;
   unsigned ground       = rec->num_prims;
   uint64_t signature    = 0;
   unsigned wide         = UPSCALER_WIDE_MISSES;
   unsigned view_moved   = 0;
   uint64_t layer        = 0;
   bool over             = false;
   /* nothing but one colour is behind the scene so far */
   bool plain            = true;
   unsigned view_stayed  = 0;
   unsigned known        = 0;
   const double still_under = u->view_moved ? 1.0 / 32.0 : 0.25;
   upscaler_trail_t trail;
   upscaler_trail_t image_trail;
   upscaler_trail_t kin_trail;
   uint64_t kin_kind     = 0;
   /* how much earlier in the frame before the last one known was drawn */
   long turn             = 0;
   unsigned lifted[UPSCALER_LIFTED];
   unsigned num_lifted   = 0;
   unsigned num_bare     = 0;
   unsigned bare;

   if (!rec->num_prims || !upscaler_grow((void**)&u->draws, &u->cap_draws,
            rec->num_prims, sizeof(*u->draws)))
      return;

   memset(&image_trail, 0, sizeof(image_trail));
   memset(&kin_trail, 0, sizeof(kin_trail));
   u->kin_made   = false;
   u->num_strays = 0;
   u->cells_made = false;
   upscaler_trail_start(u, &trail, signature);
   /* From here on nothing is drawn that depth has a say in: the
    * rectangles are what is laid over the scene, not its background. And
    * up to @ground nothing has a depth: what is drawn without one is behind
    * all of it. After it a picture of all of a room is over the walls it is
    * to be behind, whose depth it has. */
   for (i = 0; i < rec->num_prims; i++)
   {
      const unsigned flags = rec->prims[i].flags;
      if (flags & (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE))
         overlay = i + 1;
      if ((flags & RDP_UPSCALER_DEPTH_WRITE) && ground > i)
         ground = i;
      room += (flags & RDP_UPSCALER_RECT) ? 6 : (flags & UPSCALER_VERTICES) ? 3 : UPSCALER_FAN;
   }

   /* A digit still in a score is not the one that came to stand beside it */
   for (i = 0; i < rec->num_prims && !still; i++)
   {
      const upscaler_prim_t *p = &rec->prims[i];
      uint32_t index;
      if (     (p->flags & RDP_UPSCALER_RECT) && p->signature
            && (index = upscaler_table_find(&u->prev_exact, upscaler_exact_key(p))))
         u->prev[index - 1].stayed = true;
   }
   if (!still)
      num_lifted = upscaler_lifted(u, lifted);
   bare = num_lifted ? UPSCALER_BARE : 0;

   if (outlines_of)
      outlines = outlines_of(ctx, rec->num_prims + bare);
   else if (upscaler_grow((void**)&u->vertices, &u->cap_vertices, room + bare * 6, sizeof(*u->vertices)))
      vertices = u->vertices;
   if (!vertices && !outlines)
      return;

   for (i = 0; i < rec->num_prims; i++)
   {
      const upscaler_prim_t *p = &rec->prims[i];
      rdp_upscaler_vertex_t *v = vertices ? &vertices[num_vertices] : NULL;
      unsigned count           = 3;
      bool fresh               = false;
      uint32_t novelty;
      float depth;
      bool blended;
      unsigned flags           = p->flags
         & (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_TRANSLUCENT
         | RDP_UPSCALER_CUT_OUT);

      if (p->signature != signature)
      {
         signature = p->signature;
         upscaler_trail_start(u, &trail, signature);
      }

      blended = upscaler_blended(p, &layer, &over);
      if (p->flags & RDP_UPSCALER_RECT)
      {
         unsigned perm[3];
         const upscaler_prim_t *q;
         /* Nothing on it shows where it is: all there is to see is behind
          * it, a room gone dim, a menu's panel, and moves as that does. But
          * in front of a part of the scene, and most of a pixel, it hides
          * it: what comes out from behind that has no history. */
         const bool panel = (p->flags & UPSCALER_FLAT) != 0;
         if (panel && (i < overlay || !p->writer
                  || (   p->x[0] < ox + UPSCALER_EDGE && p->x[1] > ox + (float)fb->width - UPSCALER_EDGE
                      && p->y[0] < oy + UPSCALER_EDGE && p->y[1] > oy + (float)fb->height - UPSCALER_EDGE)))
         {
            known++;
            continue;
         }
         double move[4];
         q = still || !p->signature ? NULL
            : upscaler_match(u, p, fb, ox, oy, UPSCALER_ORDINAL_WINDOW, &trail, perm);
         memset(move, 0, sizeof(move));
         if (panel && !q)
            known++;
         /* (of the same size, by its signature: it only slides) */
         if (q && perm[0] == 0 && perm[1] == 1)
         {
            move[0] = move[1] = q->x[0] - p->x[0];
            move[2] = move[3] = q->y[0] - p->y[0];
            image_trail.move_x = (float)move[0];
            image_trail.move_y = (float)move[2];
            known++;
         }
         else if (!still && p->signature && upscaler_match_image(u, p, &image_trail, move))
            known++;
         else if (!still && p->texels)
         {
            const bool glyph = p->x[1] - p->x[0] <= UPSCALER_GLYPH_WIDE
               && p->y[1] - p->y[0] <= UPSCALER_GLYPH_HIGH;
            /* (a film's, whole or in strips, or what is behind all of it) */
            const bool film = p->x[1] - p->x[0] >= (float)fb->width - UPSCALER_EDGE
               || (p->x[1] - p->x[0]) * (p->y[1] - p->y[0]) * 4.0f >= (float)fb->width * (float)fb->height;
            /* (a digit may be one that is elsewhere too) */
            if (glyph || !upscaler_table_find(&u->prev_texels, upscaler_texels_key(0, p->texels)))
            {
               /* Another picture where that of its kind was: a sprite in
                * its next pose is much as it was before, and the most of
                * its history holds. A digit that changed has none, nor has
                * the next picture of a film. */
               if (p->kind && upscaler_match_rect_kin(u, rec, p, &image_trail, move))
               {
                  known++;
                  fresh = glyph || film;
               }
               else
                  fresh = true;
            }
         }
         /* In front of the scene, on the pixels it wrote: an upscaler
          * takes the motion of the nearest thing around a pixel, which at
          * the edge of a score or a map was that of what is behind it */
         flags = i >= overlay && p->writer
            ? RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_CUT_OUT : 0;
         /* (without a scene there is nothing for it to be in front of) */
         novelty = (fresh ? UPSCALER_FRESH : 0u) | (flags && overlay ? UPSCALER_FRONT : 0u);
         if (q)
            novelty |= upscaler_fade(p, q, 0);
         /* (and what is not, a backdrop, is behind all of it: that depth is
          * not kept, but says what hid it. Nothing did a picture over it,
          * which may be in strips.) */
         depth   = flags || (i > ground && p->x[0] < ox + UPSCALER_EDGE
               && p->x[1] > ox + (float)fb->width - UPSCALER_EDGE) ? 0.0f : 1.0f;
         if (!flags && !blended && p->texels)
            plain = false;
         upscaler_put_rect(outlines ? &outlines[num_vertices] : NULL, v, out, p->x, p->y, move,
               ox, oy, s, depth, p->writer, novelty);
         count = outlines ? 1 : 6;
         /* (again, over itself) */
         for (j = 0; j < num_lifted && (novelty & UPSCALER_FRONT) && q && !fresh && num_bare < bare; j++)
         {
            float x[2], y[2];
            if (!upscaler_laid_bare(p, q, &u->prev[lifted[j] - 1], s, x, y))
               continue;
            upscaler_put_rect(outlines ? &outlines[num_vertices + count] : NULL, v ? v + count : NULL, out, x, y,
                  move, ox, oy, s, depth, p->writer, novelty | UPSCALER_FRESH);
            count += outlines ? 1 : 6;
            num_bare++;
         }
         if (p->flags & RDP_UPSCALER_TRANSLUCENT)
            flags |= RDP_UPSCALER_CUT_OUT | (blended && !panel ? RDP_UPSCALER_BLENDED : 0);
      }
      else
      {
         /* the outline as a fan from its first point */
         static const unsigned char fan[UPSCALER_FAN] = {
            0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5 };
         float affine[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
         unsigned perm[3];
         unsigned pick[3];
         double d[2], slid[2];
         double owed[2] = { 0.0, 0.0 };
         double rx = 0.0, ry = 0.0;
         float pl[18];
         const upscaler_prim_t *q = NULL;
         bool planes = false;
         bool moved  = false;
         bool told   = false;
         bool texels = false;
         bool front  = false;
         bool hidden = false;
         bool by_corners = false;
         bool backdrop   = false;
         bool picture    = false;
         bool slides     = false;
         static const unsigned order[3] = { 0, 1, 2 };
         unsigned shade  = 0;
         uint32_t fade, changes;

         if (!still)
         {
            const float w           = (float)fb->width;
            const float h           = (float)fb->height;
            upscaler_trail_t before = trail;
            bool same;
            unsigned cut;
            q    = NULL;
            if (!(p->flags & RDP_UPSCALER_NEAR_CUT))
               q = upscaler_match(u, p, fb, ox, oy, UPSCALER_ORDINAL_WINDOW, &trail, perm);
            /* A picture the frame before had not. Where that of its kind
             * was says where it went; what it shows, a kart turned
             * further, a puff of smoke, is another. */
            if (     !q && p->signature && (p->flags & RDP_UPSCALER_TEXTURED)
                  && !upscaler_table_find(&u->prev_table, p->signature))
            {
               if (p->kind && !(p->flags & RDP_UPSCALER_NEAR_CUT))
                  q = upscaler_match_kin(u, rec, p, fb, ox, oy, &kin_trail, &kin_kind, perm);
               fresh = true;
            }
            /* (where it was cut behind the eye and is not now, its corners
             * found the next of its kind) */
            if ((p->flags & UPSCALER_VERTICES) && q && q != &u->turned && !upscaler_same_corners(p, q))
            {
               float to[6];
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
               upscaler_affine(p, q, perm, to);
               if (!upscaler_as_near(p, rx, ry, q, to[0] * rx + to[1] * ry + to[2], to[3] * rx + to[4] * ry + to[5]))
                  q = NULL;
            }
            if ((p->flags & UPSCALER_VERTICES) && (!q || q->texels != p->texels))
            {
               const upscaler_prim_t *r;
               upscaler_trail_t by_texels = before;
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
               r = upscaler_match_texels(u, p, rx, ry, &by_texels);
               if (r)
               {
                  q       = r;
                  trail   = by_texels;
                  perm[0] = 0;
                  perm[1] = 1;
                  perm[2] = 2;
                  texels  = true;
               }
            }
            if (p->kind && (p->flags & RDP_UPSCALER_TEXTURED) && !(p->flags & RDP_UPSCALER_NEAR_CUT))
            {
               const upscaler_prim_t *r = upscaler_match_in_turn(u, p, q, perm, (long)i + turn);
               if (r)
               {
                  q       = r;
                  trail   = before;
                  fresh   = q->signature != p->signature || q->texels != p->texels;
                  texels  = false;
                  perm[0] = 0;
                  perm[1] = 1;
                  perm[2] = 2;
               }
            }
            /* (it faced away: nobody saw it, and where it was something else
             * was seen) */
            if (q == &u->turned)
               fresh = true;
            else if (q)
               turn = (long)(q - u->prev) - (long)i;
            same = !texels && q && upscaler_same_corners(p, q);
            cut  = upscaler_cut(p, ox, oy, w, h);
            /* Where the screen cuts it now or did, its corners do not say
             * where it went. (Drawn again where it was, it stood still,
             * whatever its attributes did: the RSP's rounding of them
             * drifts. With all its corners at the edge it is a floor that
             * fills the screen, and slides.) */
            if (     !(p->flags & UPSCALER_VERTICES) && !(same && cut < 3)
                  && (cut || !q || upscaler_cut(q, ox, oy, w, h)))
            {
               const upscaler_prim_t *r;
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
               r = upscaler_match_cut(u, p, fb, ox, oy, rx, ry,
                     UPSCALER_ORDINAL_WINDOW, &before, pick, d);
               if (!r && !q && wide)
               {
                  r = upscaler_match_cut(u, p, fb, ox, oy, rx, ry,
                        UPSCALER_WIDE_WINDOW, &before, pick, d);
                  if (!r && !cut)
                  {
                     q    = upscaler_match(u, p, fb, ox, oy, UPSCALER_WIDE_WINDOW, &trail, perm);
                     same = q && upscaler_same_corners(p, q);
                  }
                  if (!r && !q)
                     wide--;
               }
               if (r)
               {
                  q         = r;
                  trail     = before;
                  /* (under a quarter of a pixel, the RSP's rounding as
                   * much as a move where the view stands still: so does it.
                   * In a slow pan it is one, two pixels at 8 times the
                   * size.) What comes and goes adds up to nothing, and a
                   * view that creeps on to a move, without which the
                   * history falls behind by all of it */
                  moved     = planes = fabs(d[0]) >= still_under || fabs(d[1]) >= still_under;
                  if (moved)
                     memcpy(owed, q->owed, sizeof(owed));
                  else
                  {
                     d[0] += q->owed[0];
                     d[1] += q->owed[1];
                     moved = fabs(d[0]) >= still_under || fabs(d[1]) >= still_under;
                     if (!moved)
                        memcpy(owed, d, sizeof(owed));
                  }
                  affine[2] = (float)d[0];
                  affine[5] = (float)d[1];
                  told      = true;
               }
            }
            if (texels)
            {
               /* (each pixel as its planes say) */
               moved     = true;
               affine[2] = trail.move_x;
               affine[5] = trail.move_y;
            }
            else if (!told)
            {
               moved = q && !same && upscaler_affine(p, q, perm, affine);
               /* (all its corners where the screen cut it, and none of those
                * like it says where it was) */
               if (moved && cut == 3 && !(p->flags & UPSCALER_VERTICES) && (p->flags & RDP_UPSCALER_TEXTURED))
                  fresh = true;
               if (same)
                  memcpy(owed, q->owed, sizeof(owed));
            }
            memcpy(rec->prims[i].owed, owed, sizeof(owed));
            if (q && !told && !cut && (p->flags & RDP_UPSCALER_DEPTH_TEST))
            {
               if (same)
                  view_stayed++;
               else
                  view_moved++;
            }
            /* One given by its vertices has exact planes, of those in
             * their order: they say where every pixel of it was, which
             * its corners, through perspective, only do at the corners.
             * (Another's corners are its vertices, on screen, which a
             * change of texture or lighting does not move.) */
            if (     moved && !told && (p->flags & q->flags & UPSCALER_VERTICES)
                  && perm[0] == 0 && perm[1] == 1 && perm[2] == 2)
            {
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
               planes = upscaler_pick_planes(p, q, rx, ry, pick, d);
               if (!planes)
               {
                  d[0] = affine[0] * rx + affine[1] * ry + affine[2] - rx;
                  d[1] = affine[3] * rx + affine[4] * ry + affine[5] - ry;
               }
               /* (exact: a pan of a quarter of a pixel, as the RSP's
                * rounding is, was a pixel at 4 times the size, its history
                * smeared by as much) */
               if (fabs(d[0]) < 1.0 / 256.0 && fabs(d[1]) < 1.0 / 256.0)
               {
                  moved  = false;
                  planes = false;
               }
            }
         }
         if (q)
            known++;
         /* Where it was is not known (which of the sparks of before it is,
          * or how far the view turned at once): it is drawn as standing
          * still, and no history is taken for it */
         else if (!still && (p->flags & RDP_UPSCALER_TEXTURED))
            fresh = true;
         if (     !still && q && p->picture
               /* (its corners a line or a column within the screen's) */
               && upscaler_cut(p, ox + 1.0f, oy + 1.0f, (float)fb->width - 2.0f, (float)fb->height - 2.0f) == 3
               && upscaler_cut(q, ox + 1.0f, oy + 1.0f, (float)fb->width - 2.0f, (float)fb->height - 2.0f) == 3)
         {
            static const unsigned own[3] = { 0, 1, 2 };
            double now[3][3], was[3][3];
            upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
            backdrop = upscaler_backdrop(p, q, rx, ry, now, was);
            if (backdrop)
            {
               upscaler_planes_out((const double (*)[3])now, (const double (*)[3])was, own,
                     ox + fb->width / 2.0, oy + fb->height / 2.0, s, pl);
               moved = false;
            }
         }
         if (     !still && q && !backdrop && !texels && p->picture
               && upscaler_slides(p, q, told ? NULL : perm, slid)
               && (told || upscaler_slides_together(u, rec, p, q, perm, slid)))
         {
            static const unsigned own[3] = { 0, 1, 2 };
            const double least = (p->flags & UPSCALER_VERTICES) ? UPSCALER_SLIDE_EXACT : UPSCALER_SLIDE_RDP;
            double now[3][3], was[3][3], apart;
            upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
            if (upscaler_picture_planes(p, q, slid, rx, ry, now, was, d))
            {
               /* from where the triangle itself was */
               if (moved)
               {
                  d[0] -= affine[0] * rx + affine[1] * ry + affine[2] - rx;
                  d[1] -= affine[3] * rx + affine[4] * ry + affine[5] - ry;
               }
               apart  = d[0] * d[0] + d[1] * d[1];
               slides = apart >= least * least && apart <= UPSCALER_BACKDROP * UPSCALER_BACKDROP;
            }
            if (slides)
               upscaler_planes_out((const double (*)[3])now, (const double (*)[3])was, own,
                     ox + fb->width / 2.0, oy + fb->height / 2.0, s, pl);
         }
         /* (what the screen cut is told by its texels, and what is given
          * by its vertices has their planes) */
         if (     moved && !planes && !told && !slides && !((p->flags | q->flags) & UPSCALER_VERTICES)
               && (p->flags & q->flags & RDP_UPSCALER_PERSPECTIVE))
         {
            static const unsigned own[3] = { 0, 1, 2 };
            double now[3][3], was[3][3];
            by_corners = upscaler_corner_planes(p, own, now) && upscaler_corner_planes(q, perm, was);
            if (by_corners)
               upscaler_planes_out((const double (*)[3])now, (const double (*)[3])was, own,
                     ox + fb->width / 2.0, oy + fb->height / 2.0, s, pl);
         }
         /* (cut off a floor at the edge of the view: every pixel of it is
          * some way across) */
         if (moved && !backdrop && !slides && (planes || !told) && !(p->flags & UPSCALER_VERTICES))
         {
            double from[2], to[2], a[2], b[2];
            if (upscaler_thin(p, ox, oy, fb->width, fb->height, from, to))
            {
               bool along = true;
               if (planes)
                  along = upscaler_plane_motion(p, q, pick, from[0], from[1], a)
                     && upscaler_plane_motion(p, q, pick, to[0], to[1], b);
               else
                  for (j = 0; j < 2; j++)
                  {
                     const double *at = j ? to : from;
                     double *by       = j ? b : a;
                     by[0] = affine[0] * at[0] + affine[1] * at[1] + affine[2] - at[0];
                     by[1] = affine[3] * at[0] + affine[4] * at[1] + affine[5] - at[1];
                  }
               if (along)
                  upscaler_along(from, to, a, b, affine);
               planes = by_corners = false;
            }
         }
         if (backdrop || slides)
            planes = false;
         else if (planes)
            upscaler_planes_out((const double (*)[3])p->plane, (const double (*)[3])q->plane, pick,
                  ox + fb->width / 2.0, oy + fb->height / 2.0, s, pl);
         else if (!by_corners)
            memset(pl, 0, sizeof(pl));
         if (q && !still && !fresh && !backdrop)
         {
            upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
            upscaler_planes_near(pl, p, q, 0.0, rx, ry, (rx - ox - fb->width / 2.0) * s, (ry - oy - fb->height / 2.0) * s,
                  s, moved ? affine : NULL);
         }
         count = outlines ? 1 : (p->flags & UPSCALER_VERTICES) ? 3 : UPSCALER_FAN;
         /* Where it is the pixel's writer it is what is seen there, whether
          * or not the game had it write its depth: a star, a shadow. Its own
          * then, where it was tested against the scene's; in front of the
          * scene where it was not, and was drawn over all of it, as a map or
          * a place in a race is. Without, an upscaler had it the farthest
          * thing there is, and moved its edges with the scenery. */
         if (p->writer && !(flags & RDP_UPSCALER_DEPTH_WRITE)
               && ((flags & RDP_UPSCALER_DEPTH_TEST) || i >= overlay))
         {
            front  = !(flags & RDP_UPSCALER_DEPTH_TEST);
            flags |= RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_CUT_OUT;
         }
         /* (a sky's clouds may still let through what cleared the screen) */
         if (p->flags & RDP_UPSCALER_TRANSLUCENT)
            flags |= blended ? RDP_UPSCALER_BLENDED : RDP_UPSCALER_CUT_OUT;
         if (blended && (p->flags & RDP_UPSCALER_DEPTH_WRITE))
            flags |= RDP_UPSCALER_BLENDED_SOLID;
         novelty = (fresh ? UPSCALER_FRESH : 0u) | (front && overlay ? UPSCALER_FRONT : 0u);
         if (q)
         {
            if (p->shade_taken && !(p->flags & UPSCALER_VERTICES))
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
            shade    = upscaler_shade_apart(p, q, told ? order : perm, rx, ry,
                  moved ? affine[0] * rx + affine[1] * ry + affine[2] : rx,
                  moved ? affine[3] * rx + affine[4] * ry + affine[5] : ry);
            fade     = upscaler_fade(p, q, shade);
            changes  = upscaler_changes(p, q, s) << RDP_UPSCALER_FADE_SHIFT;
            novelty |= changes > fade ? changes : fade;
         }
         if (     !still && !(p->flags & RDP_UPSCALER_TRANSLUCENT) && !backdrop && !slides
               && (p->flags & RDP_UPSCALER_DEPTH_WRITE)
               && (p->flags & RDP_UPSCALER_TEXTURED) && (p->flags & RDP_UPSCALER_PERSPECTIVE)
               && !upscaler_view_even(p))
         {
            if (upscaler_grow((void**)&u->strays, &u->cap_strays, u->num_strays + 1, sizeof(*u->strays)))
            {
               upscaler_stray_t *stray = &u->strays[u->num_strays++];
               upscaler_reference(p, ox, oy, fb->width, fb->height, &rx, &ry);
               stray->prim    = i;
               stray->first   = num_vertices;
               stray->count   = count;
               stray->novelty = novelty;
               stray->known   = !fresh;
               stray->astray  = false;
               stray->was     = q;
               stray->corners = !told && !planes;
               memcpy(stray->of, stray->corners ? perm : pick, sizeof(stray->of));
               stray->move[0] = told || planes ? d[0] : moved ? affine[0] * rx + affine[1] * ry + affine[2] - rx : 0.0;
               stray->move[1] = told || planes ? d[1] : moved ? affine[3] * rx + affine[4] * ry + affine[5] - ry : 0.0;
            }
         }
         /* (as a backdrop's rectangles are) */
         hidden  = !(flags & (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE));
         /* (one that fills the screen: of what is smaller, a part of the
          * scenery, someone who goes past hid it) */
         picture = hidden && i > ground
            && upscaler_cut(p, ox + 1.0f, oy + 1.0f, (float)fb->width - 2.0f, (float)fb->height - 2.0f) == 3;
         if (hidden && !blended)
            plain = false;
         if (plain && blended && (p->flags & RDP_UPSCALER_DEPTH_TEST))
            flags |= RDP_UPSCALER_OVER_PLAIN;
         if (outlines)
         {
            upscaler_shape_t shape;
            memset(shape.motion, 0, sizeof(shape.motion));
            for (j = 0; j < UPSCALER_OUTLINE; j++)
            {
               /* (one given by its vertices has three) */
               const unsigned k = (p->flags & UPSCALER_VERTICES) && j > 2 ? 2 : j;
               shape.x[j] = (p->x[k] - ox) * s + p->grow_x[k] + out->jitter_x;
               shape.y[j] = (p->y[k] - oy) * s + p->grow_y[k] + out->jitter_y;
               shape.z[j] = front || picture ? 0.0f : hidden ? 1.0f : p->z[k];
            }
            for (j = 0; j < 2 && moved; j++)
            {
               const float *a = &affine[3 * j];
               double *m      = &shape.motion[3 * j];
               /* (from native pixels of the image) */
               m[0] = a[0] - (j ? 0.0 : 1.0);
               m[1] = a[1] - (j ? 1.0 : 0.0);
               m[2] = (m[0] * ox + m[1] * oy + a[2]) * s - m[0] * out->jitter_x - m[1] * out->jitter_y;
            }
            upscaler_put_outline(&outlines[num_vertices], &shape, pl, (float)(p->writer & 0xffffu),
                  (float)(((p->writer >> 16) & 0xffu) | novelty));
         }
         for (j = 0; j < count && v; j++)
         {
            unsigned k    = fan[j];
            float x       = p->x[k] + p->grow_x[k] / s;
            float y       = p->y[k] + p->grow_y[k] / s;
            v[j].x        = (x - ox) * s + out->jitter_x;
            v[j].y        = (y - oy) * s + out->jitter_y;
            v[j].z        = front || picture ? 0.0f : hidden ? 1.0f : p->z[k];
            v[j].motion_x = moved ? (affine[0] * x + affine[1] * y + affine[2] - x) * s : 0.0f;
            v[j].motion_y = moved ? (affine[3] * x + affine[4] * y + affine[5] - y) * s : 0.0f;
            memcpy(v[j].plane, pl, sizeof(pl));
            v[j].writer_low  = (float)(p->writer & 0xffffu);
            v[j].writer_high = (float)(((p->writer >> 16) & 0xffu) | novelty);
         }
      }

      if (num_draws && u->draws[num_draws - 1].flags == flags)
         u->draws[num_draws - 1].count += count;
      else
      {
         u->draws[num_draws].first = num_vertices;
         u->draws[num_draws].count = count;
         u->draws[num_draws].flags = flags;
         num_draws++;
      }
      num_vertices += count;
   }

   if (!still)
   {
      for (i = 0; i < rec->num_parts && u->num_strays; i++)
         upscaler_follow_view(u, rec, fb, ox, oy, s, i, vertices, outlines);
      u->view_moved = view_moved > view_stayed;
      out->reset    = rec->num_prims >= UPSCALER_SCENE_LEAST && known * UPSCALER_SCENE_KNOWN < rec->num_prims;
   }
   out->farthest     = UPSCALER_FARTHEST * s;
   out->image_addr   = rec->addr;
   out->image_x      = (unsigned)(offset % rec->stride) * scale;
   out->image_y      = (unsigned)(offset / rec->stride) * scale;
   out->vertices     = vertices;
   out->outlines     = outlines;
   out->draws        = u->draws;
   out->num_vertices = vertices ? num_vertices : 0;
   out->num_outlines = outlines ? num_vertices : 0;
   out->num_draws    = num_draws;
}

static void upscaler_keep(rdp_upscaler_t *u, upscaler_record_t *rec)
{
   unsigned i;
   uint64_t signature      = 0;
   upscaler_place_t *place = NULL;

   u->num_places  = 0;
   u->prev        = rec->prims;
   u->prev_record = rec;
   u->prev_count  = rec->num_prims;
   u->prev_away   = rec->away;
   upscaler_table_clear(&u->prev_table);
   upscaler_table_clear(&u->prev_exact);
   upscaler_table_clear(&u->prev_texels);
   for (i = 0; i < rec->num_prims; i++)
   {
      upscaler_prim_t *p = &rec->prims[i];
      uint32_t *slot;
      if (     ((p->flags & RDP_UPSCALER_RECT) && !p->signature)
            || (p->flags & RDP_UPSCALER_SECOND_HALF))
         continue;
      if (!place || p->signature != signature)
      {
         if (!(slot = upscaler_table_get(&u->prev_table, p->signature)))
            break;
         if (!*slot)
         {
            /* as many as were drawn, or were not as they face away; that
             * is before the first */
            uint32_t count = upscaler_table_find(&rec->ordinals, p->signature);
            if (!upscaler_grow((void**)&u->places, &u->cap_places,
                     u->num_places + count + 1, sizeof(*u->places)))
               break;
            memset(&u->places[u->num_places], 0, (count + 1) * sizeof(*u->places));
            u->places[u->num_places].index = count;
            *slot          = u->num_places + 1;
            u->num_places += count + 1;
         }
         place     = &u->places[*slot];
         signature = p->signature;
      }
      place[p->ordinal].x      = (p->cx[0] + p->cx[1] + p->cx[2]) / 3.0f;
      place[p->ordinal].y      = (p->cy[0] + p->cy[1] + p->cy[2]) / 3.0f;
      place[p->ordinal].texels = p->texels;
      place[p->ordinal].index  = i + 1;
      if (!(slot = upscaler_table_get(&u->prev_exact, upscaler_exact_key(p))))
         break;
      if (!*slot)
         *slot = i + 1;
      if (!(p->flags & UPSCALER_VERTICES) && !((p->flags & RDP_UPSCALER_RECT) && p->texels))
         continue;
      if (!(slot = upscaler_table_get(&u->prev_texels, upscaler_texels_key(
               (p->flags & RDP_UPSCALER_RECT) ? 0 : p->signature, p->texels))))
         break;
      p->alike = *slot;
      *slot    = i + 1;
      if (!(p->flags & RDP_UPSCALER_RECT) || !p->kind)
         continue;
      if (!(slot = upscaler_table_get(&u->prev_texels, upscaler_texels_key(p->kind, 0))))
         break;
      p->kin = *slot;
      *slot  = i + 1;
   }
   for (i = 0; i < rec->num_away; i++)
   {
      /* (where none of a mesh was drawn, none turns: it comes into view) */
      const upscaler_away_t *a = &rec->away[i];
      const uint32_t first     = upscaler_table_find(&u->prev_table, a->signature);
      if (first && !u->places[first + a->ordinal].index)
         u->places[first + a->ordinal].texels = i + 1;
   }
}

/* The part of @fb @rec's scene was drawn in, in native pixels: open where
 * that goes as far as the picture does, and all round without a scene */
static void upscaler_view_of(const upscaler_record_t *rec, const rdp_upscaler_framebuffer_t *fb, float *view)
{
   const uint32_t offset = (fb->origin - rec->addr) >> rec->size_log2;
   const float x         = (float)(offset % rec->stride);
   const float y         = (float)(offset / rec->stride);
   const bool any        = rec->view[2] > rec->view[0] && rec->view[3] > rec->view[1];
   const float left      = fb->shown_x1 > fb->shown_x0 ? (float)fb->shown_x0 : 0.0f;
   const float right     = fb->shown_x1 > fb->shown_x0 ? (float)fb->shown_x1 : (float)fb->width;
   view[0] = view[1] = -UPSCALER_VIEW_OPEN;
   view[2] = view[3] = UPSCALER_VIEW_OPEN;
   /* (black beside the picture is no scene either) */
   if (left > 0.0f)
      view[0] = left;
   if (right < (float)fb->width)
      view[2] = right;
   if (!any)
      return;
   if (rec->view[0] - x > left)
      view[0] = rec->view[0] - x;
   if (rec->view[1] - y > 0.0f)
      view[1] = rec->view[1] - y;
   if (rec->view[2] - x < right)
      view[2] = rec->view[2] - x;
   if (rec->view[3] - y < (float)fb->height)
      view[3] = rec->view[3] - y;
}

/* The record of what was last drawn of @fb, or NULL */
static upscaler_record_t *upscaler_record_shown(rdp_upscaler_t *u, const rdp_upscaler_framebuffer_t *fb)
{
   unsigned i;
   upscaler_record_t *rec = NULL;
   upscaler_origin_t o;
   o.addr      = fb->origin;
   o.stride    = fb->stride;
   o.size_log2 = fb->size_log2;
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      upscaler_record_t *r = &u->records[i];
      if (     r->used
            && upscaler_origin_in(&o, r->addr, r->stride, r->size_log2)
            && (!rec || r->serial > rec->serial))
         rec = r;
   }
   return rec;
}

/* What was drawn, as a number: which, where, and in what colours */
static uint64_t upscaler_sum(const upscaler_prim_t *prims, unsigned count)
{
   uint64_t h = rdp_upscaler_hash_init();
   unsigned i, k;
   for (i = 0; i < count; i++)
   {
      const upscaler_prim_t *p = &prims[i];
      uint32_t at[9];
      memcpy(&at[0], p->cx, sizeof(p->cx));
      memcpy(&at[3], p->cy, sizeof(p->cy));
      memcpy(&at[6], p->z, 3 * sizeof(float));
      h = rdp_upscaler_hash(h, (uint32_t)p->signature);
      h = rdp_upscaler_hash(h, (uint32_t)(p->signature >> 32));
      for (k = 0; k < 9; k++)
         h = rdp_upscaler_hash(h, at[k]);
      h = rdp_upscaler_hash(h, p->texels);
      h = rdp_upscaler_hash(h, p->colors[0]);
      h = rdp_upscaler_hash(h, p->colors[1]);
      if (!p->shade_taken || !(p->flags & UPSCALER_VERTICES))
         continue;
      for (k = 0; k < 3; k++)
         h = rdp_upscaler_hash(h, p->shade[k]);
   }
   return h;
}

void rdp_upscaler_pass_over(rdp_upscaler_t *u, const rdp_upscaler_framebuffer_t *fb)
{
   upscaler_record_t *rec;
   if (!u || !u->active)
      return;
   upscaler_remember_origin(u, fb);
   rec = upscaler_record_shown(u, fb);
   /* (what is drawn next is another frame) */
   if (rec)
      rec->shown = true;
   u->drawing = NULL;
}

void rdp_upscaler_ignore(rdp_upscaler_t *u, bool ignore)
{
   if (u)
      u->ignoring = ignore;
}

void rdp_upscaler_state_saved(rdp_upscaler_t *u, const void *state, uint32_t loaded)
{
   unsigned i;
   upscaler_mark_t *to;
   if (!u || !u->active)
      return;
   if (u->num_marks == UPSCALER_MARKS)
   {
      u->first_mark = (u->first_mark + 1) % UPSCALER_MARKS;
      u->num_marks--;
   }
   to = &u->marks[(u->first_mark + u->num_marks++) % UPSCALER_MARKS];
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      const upscaler_record_t *rec = &u->records[i];
      upscaler_record_mark_t *mark = &to->records[i];
      mark->serial    = rec->serial;
      mark->num_prims = rec->num_prims;
      mark->num_away  = rec->num_away;
      mark->num_named = rec->num_named;
      memcpy(mark->view, rec->view, sizeof(mark->view));
      mark->num_parts = rec->num_parts;
      mark->used      = rec->used;
      mark->shown     = rec->shown;
   }
   to->state        = state;
   to->loaded       = loaded;
   to->serial       = u->serial;
   to->drawn_aside  = u->drawn_aside;
   to->jitter_index = u->jitter_index;
}

/* As many triangles of each signature as @rec has */
static bool upscaler_count_again(upscaler_record_t *rec)
{
   unsigned i;
   uint32_t *count;
   upscaler_table_clear(&rec->ordinals);
   for (i = 0; i < rec->num_prims; i++)
   {
      if (!(count = upscaler_table_get(&rec->ordinals, rec->prims[i].signature)))
         return false;
      if (*count <= rec->prims[i].ordinal)
         *count = rec->prims[i].ordinal + 1;
   }
   for (i = 0; i < rec->num_away; i++)
   {
      if (!(count = upscaler_table_get(&rec->ordinals, rec->away[i].signature)))
         return false;
      if (*count <= rec->away[i].ordinal)
         *count = rec->away[i].ordinal + 1;
   }
   return true;
}

/* @rec as it was at @mark, to be drawn on in */
static bool upscaler_go_back(rdp_upscaler_t *u, upscaler_record_t *rec, const upscaler_record_mark_t *mark)
{
   rec->shown = mark->shown;
   /* (whole: the next to be drawn there is another) */
   if (mark->shown)
      return true;
   if (u->prev_record == rec)
   {
      const upscaler_prim_t *prims = rec->prims;
      const upscaler_away_t *away  = rec->away;
      upscaler_leave_before(u, rec);
      rec->num_prims = rec->num_away = 0;
      if (     !upscaler_grow((void**)&rec->prims, &rec->cap_prims, mark->num_prims, sizeof(*rec->prims))
            || !upscaler_grow((void**)&rec->away, &rec->cap_away, mark->num_away, sizeof(*rec->away)))
         return false;
      if (mark->num_prims)
         memcpy(rec->prims, prims, mark->num_prims * sizeof(*prims));
      if (mark->num_away)
         memcpy(rec->away, away, mark->num_away * sizeof(*away));
   }
   rec->num_prims = mark->num_prims;
   rec->num_away  = mark->num_away;
   rec->num_named = mark->num_named;
   memcpy(rec->view, mark->view, sizeof(rec->view));
   rec->num_parts = mark->num_parts;
   return upscaler_count_again(rec);
}

void rdp_upscaler_state_loaded(rdp_upscaler_t *u, const void *state, uint32_t *loaded)
{
   unsigned i;
   const upscaler_mark_t *from = NULL;
   if (!u || !u->active)
      return;
   /* (those saved after it are of frames there will not have been) */
   while (u->num_marks && !from)
   {
      const upscaler_mark_t *last = &u->marks[(u->first_mark + u->num_marks - 1) % UPSCALER_MARKS];
      if (last->state == state)
         from = last;
      else
         u->num_marks--;
   }
   for (i = 0; i < UPSCALER_RECORDS; i++)
   {
      upscaler_record_t *rec             = &u->records[i];
      const upscaler_record_mark_t *mark = from ? &from->records[i] : NULL;
      /* (one begun since is not of the frames there are now; what it was
       * then is gone, and is drawn over again before it is shown) */
      if (     !rec->used || !mark || !mark->used
            || mark->serial != rec->serial || !upscaler_go_back(u, rec, mark))
         rec->used = false;
   }
   /* The frames drawn again are the ones there were, under the jitter they
    * had: what is shown goes through all of it in its turn, not every other
    * or third of it */
   if (from)
   {
      if (loaded)
         *loaded      = from->loaded;
      u->serial       = from->serial;
      u->drawn_aside  = from->drawn_aside;
      u->jitter_index = from->jitter_index;
   }
   if (!u->went_back && u->prev)
      u->shown_sum = upscaler_sum(u->prev, u->prev_count);
   u->went_back = true;
   u->drawing   = NULL;
}

uint64_t rdp_upscaler_drawn(rdp_upscaler_t *u, const rdp_upscaler_framebuffer_t *fb)
{
   const upscaler_record_t *rec = upscaler_record_shown(u, fb);
   u->shown_start = fb->origin;
   u->shown_end   = fb->origin + ((fb->stride * fb->height) << fb->size_log2);
   if (rec && u->went_back)
      return rdp_upscaler_hash(rdp_upscaler_hash(upscaler_sum(rec->prims, rec->num_prims), (uint32_t)rec->serial), u->drawn_aside);
   return ((rec ? rec->serial : 0) << 32) | u->drawn_aside;
}

void rdp_upscaler_resolve(rdp_upscaler_t *u,
      const rdp_upscaler_framebuffer_t *fb, unsigned scale,
      rdp_upscaler_geometry_t *out)
{
   rdp_upscaler_resolve_into(u, fb, scale, NULL, NULL, out);
}

void rdp_upscaler_resolve_into(rdp_upscaler_t *u,
      const rdp_upscaler_framebuffer_t *fb, unsigned scale,
      rdp_upscaler_outlines_fn outlines_of, void *ctx,
      rdp_upscaler_geometry_t *out)
{
   unsigned i;
   upscaler_record_t *rec;

   memset(out, 0, sizeof(*out));
   out->view[0]  = out->view[1] = -UPSCALER_VIEW_OPEN;
   out->view[2]  = out->view[3] = UPSCALER_VIEW_OPEN;
   memcpy(out->scene, out->view, sizeof(out->scene));
   out->shown_x0 = fb->shown_x0 * scale;
   out->shown_x1 = fb->shown_x1 * scale;
   upscaler_remember_origin(u, fb);

   rec = upscaler_record_shown(u, fb);
   if (rec)
   {
      /* shown again, unchanged: it stands still */
      const uint64_t sum = u->went_back ? upscaler_sum(rec->prims, rec->num_prims) : 0;
      bool still    = rec->serial == u->shown_serial && sum == u->shown_sum;
      float scene[4];
      out->jitter_x = rec->jitter_x;
      out->jitter_y = rec->jitter_y;
      upscaler_build(u, rec, fb, scale, still, outlines_of, ctx, out);
      out->still    = still;
      upscaler_view_of(rec, fb, scene);
      for (i = 0; i < 4; i++)
         if (fabsf(scene[i]) < UPSCALER_VIEW_OPEN)
            out->scene[i] = scene[i] * (float)scale;
      if (!still)
      {
         for (i = 0; i < 4; i++)
            if (u->prev && fabsf(u->view_before[i]) < UPSCALER_VIEW_OPEN)
               out->view[i] = u->view_before[i] * (float)scale;
         memcpy(u->view_before, scene, sizeof(scene));
         upscaler_keep(u, rec);
         u->shown_serial = rec->serial;
         u->shown_sum    = sum;
      }
      rec->shown = true;
   }

   u->drawing       = NULL;
   /* A picture the RDP drew nothing of, a film the CPU puts there: nothing says
    * how it moves, and it is not jittered, so there is no more to be had of the
    * frames before than of this one, only what they had. And it is not what the
    * next that is drawn has moved from. */
   out->reset       = u->reset_pending || out->reset || !rec;
   u->reset_pending = !rec;
}
