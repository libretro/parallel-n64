/* rdp_emit_bridge.c -- self-contained C89 bridge from a geometry frontend
 * to the RDP command encoder (rdp_emit.c). MSVC-compatible ISO C89.
 *
 * bridge_add_triangle() takes three clip-space vertices (exact s15.16), applies
 * the N64 SP viewport map (vscale/vtrans, all s15.16), performs the perspective
 * divide with the RSP's exact fixed-point reciprocal of w, and preserves the
 * per-vertex inverse-w (rhw) coefficient. Integer-only: the RSP/RDP never use
 * floating point, so neither does this bridge.
 *
 * Build check:
 *   gcc -std=c89 -pedantic -Wall -Wdeclaration-after-statement -Werror
 */

#include "rdp_emit.h"
#include <stdio.h>
#include <string.h>
#include "rdp_emit_bridge.h"
#include "rdp_emit_recip.h"
#include "rdp_emit_rsp.h"
#include "rdp_emit_f3dtri.h"
#include "rdp_emit_state.h"

void bridge_compute_screen(const BridgeVertex *v, const BridgeViewport *vp,
                           int32_t *out_x, int32_t *out_y, int32_t *out_z,
                           int64_t *w_raw, int *out_rsp_ok, int32_t *out_rsp_invw)
{
    EmitVertex tmp;
    EmitVertex *e = &tmp;
{
    /* RSP-exact vertex transform: when in-domain it supersedes the screen
     * position of the divide below with the microcode's own MAC-chain
     * results, making the downstream triangle write bit-identical to the
     * LLE RSP; the divide then is not needed. */
    e->rsp_ok = 0;
    e->rsp_invw = 0;
    if (vp->rs_model)
    {
        int32_t sx, sy, sz, iwv;
        if (rsp_vtx_screen_rs(v->cx, v->cy, v->cz, v->cw,
                              (int32_t)(vp->persp_norm & 0xffffu),
                              vp->rs_vs, vp->rs_vt,
                              &sx, &sy, &sz, &iwv))
        {
            e->x = sx << 14;
            e->y = sy << 14;
            e->z = sz;
            e->rsp_ok = 1;
            e->rsp_invw = iwv;
        }
    }
    else if (vp->rsp_screen_model)
    {
        int32_t sx, sy, sz, iw;
        if (rsp_vtx_screen(v->cx, v->cy, v->cz, v->cw,
                           (int32_t)(vp->persp_norm ? vp->persp_norm : 0xffffu),
                           vp->vscale_x >> 14, vp->vscale_y >> 14,
                           vp->vscale_z >> 16,
                           vp->vtrans_x >> 14, vp->vtrans_y >> 14,
                           vp->vtrans_z >> 16,
                           &sx, &sy, &sz, &iw))
        {
            e->x = sx << 14;
            e->y = sy << 14;
            e->z = sz;
            e->rsp_ok = 1;
            e->rsp_invw = iw;
        }
    }
    if (!e->rsp_ok)
    {
        /* Perspective divide. The RSP uses the double-precision reciprocal
         * (VRCPL, refined from the VRCP div_ROM estimate) for the screen-
         * coordinate divide, which is full 32-bit precision. The single VRCP
         * estimate (rsp_recip_div) has only ~10-bit mantissa -- fine for X/Y
         * (sub-pixel) but far too coarse for the Z plane, where near-coplanar
         * vertices differ only in the low bits of z and the coarse reciprocal
         * turned those differences into noise (the scrambled-depth bug).
         * Compute the NDC with the exact full-precision divide ndc = (clip <<
         * 16) / cw (s15.16), matching VRCPL. cw>0 is guaranteed by the
         * caller's clip/cull (degenerate and w<=0 triangles are dropped). */
        int32_t ndcx, ndcy, ndcz;
        if (v->cw != 0)
        {
            /* Saturate the s15.16 NDC instead of letting the int32 cast wrap: a
             * vertex barely in front of the eye (tiny cw) projects to coordinates
             * far beyond the s15.16 range, and wrapped values would masquerade as
             * sane screen positions. */
            int64_t nx64 = ((int64_t)v->cx << 16) / v->cw;
            int64_t ny64 = ((int64_t)v->cy << 16) / v->cw;
            int64_t nz64 = ((int64_t)v->cz << 16) / v->cw;
            int64_t lim = (int64_t)1 << 30;
            if (nx64 >  lim) nx64 =  lim;
            if (nx64 < -lim) nx64 = -lim;
            if (ny64 >  lim) ny64 =  lim;
            if (ny64 < -lim) ny64 = -lim;
            if (nz64 >  lim) nz64 =  lim;
            if (nz64 < -lim) nz64 = -lim;
            ndcx = (int32_t)nx64;
            ndcy = (int32_t)ny64;
            ndcz = (int32_t)nz64;
        }
        else
        {
            ndcx = ndcy = ndcz = 0;
        }

        e->x = (int32_t)(((int64_t)ndcx * vp->vscale_x) >> 16) + vp->vtrans_x;
        /* NDC +y points up (guPerspective), screen y grows downward and the Vp
         * vscale[1] is stored positive (View_ViewportToVp: height*2), so the
         * RSP screen map negates the y term: y = vtrans - ndc_y * vscale.
         * Verified against the cxd4 stream (single-pass triangle y sets match
         * exactly). */
        e->y = vp->vtrans_y - (int32_t)(((int64_t)ndcy * vp->vscale_y) >> 16);

        /* The RSP stores vertex screen coordinates as S13.2 -- quarter-pixel
         * precision -- and ALL of its edge and attribute setup happens on the
         * quantized values. Keeping the full s15.16 here made the emitted edge
         * slopes inconsistent with the .2-quantized YH/YM/YL fields the
         * rasterizer walks from (up to ~6% on short edges), so silhouette
         * edges overshot their true vertices by up to half a pixel: on OoT
         * actors a closer surface leaked single-pixel runs past its boundary
         * (hair past the hat/face seam -- the in-game "streak" artifact).
         * Truncate to the .25 grid before any setup; the oracle's coefficient
         * sets (xh == xm at the shared top vertex, dxm == (xl-xh)/(ym-yh)
         * exactly over the quantized deltas) confirm the RSP convention. */
        e->x = (int32_t)((uint32_t)e->x & ~0x3fffu);
        e->y = (int32_t)((uint32_t)e->y & ~0x3fffu);
        e->z = (int32_t)(((int64_t)ndcz * vp->vscale_z) >> 16) + vp->vtrans_z;
    }
    /* Inverse-w: hand the caller the full-precision (1/w) * perspNorm as a
     * 64-bit value, (pn << 41) / cw. The absolute scale of the RDP W
     * coefficient is free -- the rasterizer's tcdiv normalises the leading
     * bit of w and only the S:T:W ratios matter -- but its precision is not:
     * the RSP stores the reciprocal mantissa-normalised, so the emitted W
     * always lands near 2^30 regardless of the actual depth. Verified against
     * the cxd4 LLE stream: a pause-menu wall at w ~ 80 under perspNorm 10 and
     * an ortho HUD quad at w == 1 under perspNorm 0xFFFF both carry W ~
     * 0x40000000. A fixed post-shift (the previous << 8) is only correct for
     * one w * pn regime and overflowed int32 for the ortho HUD (negative
     * garbage W made the per-pixel texture divide collapse, e.g. the A-button
     * oval vanished). bridge_add_triangle normalises the triangle's three raw
     * values with one common shift instead. */
    {
        unsigned int pn = vp->persp_norm ? vp->persp_norm : 0xffffu;
        if (v->cw > 0)
            *w_raw = ((int64_t)(int)pn << 41) / v->cw;
        else
            *w_raw = 0;
    }
}
    *out_x = e->x;
    *out_y = e->y;
    *out_z = e->z;
    *out_rsp_ok = e->rsp_ok;
    *out_rsp_invw = e->rsp_invw;
}

static int s_clip_degenerate_cull = 0;

/* Enable the zero-area reject on clip-generated (screen-authoritative but
 * out-of-reciprocal-domain) sub-triangles. Off by default so titles whose
 * clip fragments were not audited against this keep their prior output;
 * Wipeout 64's F3DLX clip path turns it on. */
void bridge_set_clip_degenerate_cull(int on) { s_clip_degenerate_cull = on ? 1 : 0; }

static void clip_to_emit(EmitVertex *e, const BridgeVertex *v,
                         const BridgeViewport *vp, int64_t *w_raw)
{
    if (v->scr_valid)
    {
        e->x = v->scr_x;
        e->y = v->scr_y;
        e->z = v->scr_z;
        *w_raw = v->w_raw;
        e->rsp_ok = v->rsp_ok;
        e->rsp_invw = v->rsp_invw;
        e->rs_pw = v->rs_pw;
    }
    else
    {
        bridge_compute_screen(v, vp, &e->x, &e->y, &e->z, w_raw,
                              &e->rsp_ok, &e->rsp_invw);
        /* the compute above just ran the Rogue Squadron vertex model
         * when active; latch its perspNorm'd w for the texture
         * normalizer fold */
        e->rs_pw = rsp_vtx_last_pw();
    }
    e->w = 0; /* set by the caller after triangle-wide normalisation */
    e->r = v->r; e->g = v->g; e->b = v->b; e->a = v->a;
    e->s = v->s; e->t = v->t;
}

/* RSP-exact path: convert the bridge vertices into the microcode's
 * per-vertex domain and run the transcribed triangle write. Returns the
 * word count (0 for a degenerate cull) or -1 when the inputs fall outside
 * the RSP's representable domain and the caller must use the legacy
 * emitters. */
static int try_rsp_tri_write(int32_t *cmd,
                             const EmitVertex *ea, const EmitVertex *eb,
                             const EmitVertex *ec,
                             const BridgeVertex *v0, const BridgeVertex *v1,
                             const BridgeVertex *v2,
                             int textured, int z_buffered, int shaded,
                             int smooth,
                             int tile, int level,
                             int32_t dx_scale, int32_t idy_scale,
                             int32_t frac_mask, int32_t vcr_bound,
                             const BridgeViewport *vp, int cull_mode)
{
    RspTriVtx r[3];
    const EmitVertex *ev[3];
    const BridgeVertex *bv[3];

    int i;

    ev[0] = ea; ev[1] = eb; ev[2] = ec;
    bv[0] = v0; bv[1] = v1; bv[2] = v2;

    for (i = 0; i < 3; i++)
    {
        int32_t x102 = ev[i]->x >> 14;
        int32_t y102 = ev[i]->y >> 14;
        /* The microcode's triangle write reloads the stored VTX_TC shorts;
         * bv[i]->sv/tv carry those exactly (the s/t fields are the doubled
         * S10.5 domain, which wraps int32 for large coordinates and is only
         * kept for the non-RSP fallback's wide-arithmetic gradients). */
        int32_t tcs = bv[i]->sv;
        int32_t tct = bv[i]->tv;
        if (!ev[i]->rsp_ok)
            return -1;
        if (x102 < -32768 || x102 > 32767 ||
            y102 < -32768 || y102 > 32767)
            return -1;
        if (textured &&
            (tcs < -32768 || tcs > 32767 || tct < -32768 || tct > 32767))
            return -1;
        r[i].x = (int16_t)x102;
        r[i].y = (int16_t)y102;
        r[i].z = ev[i]->z;
        r[i].r = (ev[i]->r >> 16) & 0xff;
        r[i].g = (ev[i]->g >> 16) & 0xff;
        r[i].b = (ev[i]->b >> 16) & 0xff;
        r[i].a = (ev[i]->a >> 16) & 0xff;
        r[i].s = tcs;
        r[i].t = tct;
        r[i].invw = ev[i]->rsp_invw;
        r[i].pw = ev[i]->rs_pw;
        r[i].cx = bv[i]->cx;
        r[i].cy = bv[i]->cy;
        r[i].cz = bv[i]->cz;
        r[i].cw = bv[i]->cw;
        r[i].f3d_flags = 0;
        r[i].flat2d = bv[i]->flat2d;
    }
    if (vp->f3d_tri_rev != F3D_TRI_NONE)
    {
        /* Fast3D (the revision A builds; revision B runs its whole
         * triangle command from the frontend): rebuild the microcode's
         * geometry-mode word (F3D bit layout) from the resolved flags */
        F3dTriState st;
        memset(&st, 0, sizeof(st));
        st.rev = vp->f3d_tri_rev;
        st.geometry_mode = (z_buffered ? 0x1u : 0u) | (textured ? 0x2u : 0u)
                         | (shaded ? 0x4u : 0u) | (smooth ? 0x200u : 0u)
                         | ((unsigned int)(cull_mode & 3) << 12);
        st.persp_norm = vp->persp_norm;
        st.tile = tile;
        st.level = level;
        st.zclamp = vp->f3d_zclamp;
        st.flat_select = vp->f3d_flat_select;
        st.flat_vtx = vp->f3d_flat_vtx;
        st.tex_scale_a = vp->f3d_tex_scale_a;
        return rsp_tri_write_f3d(cmd, &r[0], &r[1], &r[2], &st);
    }
    return rsp_tri_write(cmd, &r[0], &r[1], &r[2],
                         textured, z_buffered, shaded, smooth, tile, level,
                         dx_scale, idy_scale, frac_mask, vcr_bound);
}

int bridge_add_triangle(int32_t *cmd,
                        const BridgeVertex *v0, const BridgeVertex *v1,
                        const BridgeVertex *v2,
                        const BridgeViewport *vp,
                        int textured, int z_buffered, int shaded, int smooth,
                        int cull_mode,
                        int tile, int max_level, int tex_w, int tex_h)
{
    EmitVertex a, b, c;
    int n;
    int id;
    int64_t wa, wb, wc, wmax;

    clip_to_emit(&a, v0, vp, &wa);
    clip_to_emit(&b, v1, vp, &wb);
    clip_to_emit(&c, v2, vp, &wc);

    /* tri_to_rdp's face cull: the cross product of the three 10.2 screen
     * positions in command order, taken as the vmudh/vmadh lanes -- the
     * 32-bit sum saturated to 16 bits and sign-extended (mfc2 of element
     * 0) -- plus the gCullMagicNumbers word for the geometry-mode cull
     * bits; the triangle is culled when the sum's sign bit is clear.
     * Afterwards a zero cross product culls as degenerate regardless of
     * mode. Both tests want the microcode's own screen positions, so they
     * run here only when all three vertices took the RSP-exact transform
     * (the out-of-domain fallback keeps its emitters' own handling).
     * With the F3D screen model disabled (rsp_screen_model == 0, the
     * F3DDKR path) the exact-divide positions are the model of the
     * microcode's own, so the cull runs on those -- otherwise no face
     * cull would run at all and every backface leaks through. */
    if ((a.rsp_ok && b.rsp_ok && c.rsp_ok) || !vp->rsp_screen_model)
    {
        static const unsigned int magic[4] =
        {
            0xFFFF8000u,    /* cull neither: any value becomes negative */
            0x80000000u,    /* cull front:   inverts the sign */
            0x00000000u,    /* cull back:    no change */
            0x00008000u     /* cull both:    any value becomes positive */
        };
        int32_t x0 = a.x >> 14, y0 = a.y >> 14;
        int32_t x1 = b.x >> 14, y1 = b.y >> 14;
        int32_t x2 = c.x >> 14, y2 = c.y >> 14;
        int64_t cr = (int64_t)(x0 - x1) * (y0 - y2)
                   + (int64_t)(x0 - x2) * (y1 - y0);
        int32_t c6 = (cr > 32767) ? 32767 : (cr < -32768) ? -32768
                   : (int32_t)cr;
        if (!((magic[cull_mode & 3] + (unsigned int)c6) & 0x80000000u))
            return 0;
        if (c6 == 0)
            return 0;
    }
    else if (s_clip_degenerate_cull
             && v0->scr_valid && v1->scr_valid && v2->scr_valid)
    {
        /* Clip-generated vertices carry authoritative screen positions
         * even when their near-plane w falls outside the reciprocal's
         * exact domain (rsp_ok clear). The RSP still runs its zero-area
         * degenerate reject on the tri-setup positions, so a clipped
         * sliver that collapses onto one scanline is dropped. Apply just
         * that reject here (the signed face cull needs the exact cross
         * sign, which the fallback screen positions do not guarantee, so
         * it stays gated on rsp_ok above). */
        int32_t x0 = a.x >> 14, y0 = a.y >> 14;
        int32_t x1 = b.x >> 14, y1 = b.y >> 14;
        int32_t x2 = c.x >> 14, y2 = c.y >> 14;
        int64_t cr = (int64_t)(x0 - x1) * (y0 - y2)
                   + (int64_t)(x0 - x2) * (y1 - y0);
        int32_t c6 = (cr > 32767) ? 32767 : (cr < -32768) ? -32768
                   : (int32_t)cr;
        if (c6 == 0)
            return 0;
    }

    n = try_rsp_tri_write(cmd, &a, &b, &c, v0, v1, v2,
                          textured, z_buffered, shaded, smooth,
                          tile, max_level,
                          vp->tri_dx_scale ? vp->tri_dx_scale : 0x4000,
                          vp->tri_idy_scale ? vp->tri_idy_scale : 0x0008,
                          vp->tri_frac_mask ? vp->tri_frac_mask : (int32_t)0xffff,
                          vp->tri_vcr_bound ? vp->tri_vcr_bound : 0x1cc,
                          vp, cull_mode);
    if (n >= 0)
        return n;

    /* Normalise the inverse-w trio with one common power-of-two shift so the
     * largest value lands in [2^30, 2^31), matching the RSP's mantissa-
     * normalised reciprocal. One shared shift keeps the three vertices --
     * and therefore the interpolated plane and the S/T coefficients derived
     * from them -- in a consistent scale. */
    wmax = wa;
    if (wb > wmax) wmax = wb;
    if (wc > wmax) wmax = wc;
    if (wmax > 0)
    {
        while (wmax >= ((int64_t)1 << 31))
        {
            wmax >>= 1; wa >>= 1; wb >>= 1; wc >>= 1;
        }
        while (wmax < ((int64_t)1 << 30))
        {
            wmax <<= 1; wa <<= 1; wb <<= 1; wc <<= 1;
        }
    }
    a.w = (int32_t)wa;
    b.w = (int32_t)wb;
    c.w = (int32_t)wc;

    if (textured && z_buffered)
        n = emit_texshade_z_triangle(cmd, &a, &b, &c, tex_w, tex_h, tile, max_level);
    else if (textured)
        n = emit_texshade_triangle(cmd, &a, &b, &c, tex_w, tex_h, tile, max_level);
    else if (z_buffered)
        n = emit_shaded_z_triangle(cmd, &a, &b, &c, tile, max_level);
    else
        n = emit_shaded_triangle(cmd, &a, &b, &c, tile, max_level);

    id = (textured && z_buffered) ? 0x0f
       : (textured ? 0x0e : (z_buffered ? 0x0d : 0x0c));
    /* The microcodes form the opcode byte as 0xC8 | flags, so the two bits
     * above the six-bit command id are set on the bus. The RDP ignores
     * them when decoding, but a triangle without a z block latches its
     * header word into the z coefficients, so the byte has to be the one
     * the microcode would have written for the emitted triangle to carry
     * the same z as the LLE path. */
    cmd[0] = (int32_t)(((uint32_t)cmd[0] & 0x00ffffffu)
           | ((uint32_t)(0xc0u | (unsigned int)id) << 24));
    return n;
}

void rdp_emit_state_bridge(RdpEmitState *st)
{
    ST_WORDS(st, s_clip_degenerate_cull);
}
