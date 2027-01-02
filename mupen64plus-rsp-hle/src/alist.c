/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - alist.c                                         *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *   Copyright (C) 2009 Richard Goedeken                                   *
 *   Copyright (C) 2002 Hacktarux                                          *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <assert.h>
#include <boolean.h>
#include <stdint.h>
#include <string.h>

#include "alist.h"
#include "alist_simd.h"
#include "resample_hq.h"
#include "arithmetics.h"
#include "audio.h"
#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "hle_state.h"

struct ramp_t
{
    int64_t value;
    int64_t step;
    int64_t target;
};

/* local functions */
static void swap(int16_t **a, int16_t **b)
{
    int16_t* tmp = *b;
    *b = *a;
    *a = tmp;
}

static int16_t* sample(struct hle_t* hle, unsigned pos)
{
    return (int16_t*)hle->alist_buffer + ((pos ^ S) & 0x7ff);
}

/* DMEM address of the state staging buffer shared by the plain audio
 * (aspMain) microcode's stateful commands.  ADPCM bounces a partial
 * vector through its head, RESAMPLE stages its 0x20 byte state block
 * in bytes 0x00..0x1f, and ENVMIXER stages its 0x50 byte state image
 * in bytes 0x00..0x4f, so each command's state save can carry residue
 * of the previous occupant in the bytes it does not itself write. */
enum { ALIST_AUDIO_STATE_SLAB = 0xf90 };

static uint8_t* alist_u8(struct hle_t* hle, uint16_t dmem)
{
    return (uint8_t*)(hle->alist_buffer + ((dmem ^ S8) & 0xfff));
}

static int16_t* alist_s16(struct hle_t* hle, uint16_t dmem)
{
    return (int16_t*)(hle->alist_buffer + ((dmem ^ S16) & 0xfff));
}


static void sample_mix(int16_t* dst, int16_t src, int16_t gain)
{
    /* aspMain mixes as vmulf(dst, 0x7fff) followed by vmacf(src, gain) on the
     * same vector accumulator, i.e.
     *   clamp_s16((0x8000 + 2*dst*0x7fff + 2*src*gain) >> 16),
     * the same form already used by the cxd4-validated nead mixer
     * (alist_mix_nead) and FILTER. The previous dst + (src*gain)>>15 form
     * omitted the 0x7fff per-mix attenuation of the running mix: harmless on a
     * single quiet mix, but it costs an LSB once the mixed buffer is loud and
     * the error then persists in the accumulated buffer, drifting from LLE. */
    int64_t acc = 0x8000 + 2 * (int64_t)((int32_t)(*dst) * 0x7fff)
                         + 2 * (int64_t)((int32_t)src * (int32_t)gain);
    *dst = clamp_s16((int_fast32_t)(acc >> 16));
}

static void alist_envmix_mix(size_t n, int16_t** dst, const int16_t* gains, int16_t src)
{
    size_t i;

    for(i = 0; i < n; ++i)
        sample_mix(dst[i], src, gains[i]);
}

#ifdef ALIST_SIMD
/* Whether eight samples at each of these may be taken together: none of them
 * is among the seven after another's, where one that was just written would be
 * read again */
static bool envmix_apart(uint16_t dl, uint16_t dr, uint16_t wl, uint16_t wr, uint16_t in)
{
    const int at[5] = { dl, dr, wl, wr, in };
    int i, j;

    for (i = 1; i < 5; ++i)
        for (j = 0; j < i; ++j) {
            const int apart = at[i] - at[j];
            if (apart != 0 && apart > -16 && apart < 16)
                return false;
        }
    return true;
}
#endif

/* The naudio ENVMIXER routes the input samples through vmulf before the
 * accumulating mix: src' = vmulf(src, +-0x7fff), with the sign selected by
 * the LSB of the dry (resp. wet) gain. vmulf(x, 0x7fff) is not the
 * identity: it is off by one for |x| > 0x4000, so modelling it is required
 * for bit-exact output. */
static int16_t alist_envmix_premix(int16_t src, int16_t phase)
{
    return clamp_s16((int_fast32_t)((((int64_t)src * phase) * 2 + 0x8000) >> 16));
}

static int16_t ramp_step(struct ramp_t* ramp)
{
    bool target_reached;

    ramp->value += ramp->step;

    target_reached = (ramp->step <= 0)
        ? (ramp->value <= ramp->target)
        : (ramp->value >= ramp->target);

    if (target_reached)
    {
        ramp->value = ramp->target;
        ramp->step  = 0;
    }

    return (int16_t)(ramp->value >> 16);
}

/* global functions */
void alist_process(struct hle_t* hle, const acmd_callback_t abi[], unsigned int abi_size)
{
    uint32_t w1, w2;
    unsigned int acmd;

    const uint32_t *alist = dram_u32(hle, *dmem_u32(hle, TASK_DATA_PTR));
    const uint32_t *const alist_end = alist + (*dmem_u32(hle, TASK_DATA_SIZE) >> 2);

    while (alist_end - alist >= 2) {
        w1 = *(alist++);
        w2 = *(alist++);

        acmd = (w1 >> 24) & 0x7f;

        if (acmd < abi_size)
            (*abi[acmd])(hle, w1, w2);
        else
            HleWarnMessage(hle->user_defined, "Invalid ABI command %u", acmd);
    }
}

uint32_t alist_get_address(struct hle_t* hle, uint32_t so, const uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return offset;
    }

    return segments[segment] + offset;
}

void alist_set_address(struct hle_t* hle, uint32_t so, uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return;
    }

    segments[segment] = offset;
}

void alist_clear(struct hle_t* hle, uint16_t dmem, uint32_t count)
{
    while(count != 0) {
        const uint32_t at   = dmem & 0xfff;
        const uint32_t room = 0x1000 - at;
        uint32_t run        = 1;

        if ((at & 3) == 0 && count >= 4) {
            /* whole words, as far as DMEM goes */
            run = (count < room ? count : room) & ~3u;
            memset(hle->alist_buffer + at, 0, run);
        }
        else
            *alist_u8(hle, dmem) = 0;
        dmem  += run;
        count -= run;
    }
}

/* SP DMA alignment.
 *
 * The RSP's DMA engine transfers in 8-byte units and ignores the low three
 * bits of both addresses: cxd4 computes its offsets as
 *
 *     offC = (... + SP_MEM_ADDR + i) & 0x00001FF8
 *     offD = (... + SP_DRAM_ADDR + i) & 0x00FFFFF8
 *
 * i.e. ~7 on the DMEM side as well as the DRAM side.  This masked the DMEM
 * address to ~3, so a transfer whose DMEM address was 4-byte but not 8-byte
 * aligned landed four bytes - two samples - away from where the hardware
 * puts it, in every direction and for every microcode. */
/* The DMA engine advances its DMEM pointer one 8-byte unit at a time and
 * masks each one, so a transfer that runs off the end of the buffer wraps
 * rather than continuing into whatever follows:
 *
 *     offC = (count*length + SP_MEM_ADDR + i) & 0x00001FF8
 *
 * A straight memcpy of the whole span has no such bound.  alist_buffer is
 * 0x1000 bytes and struct hle_t places alist_audio - the in/out/count,
 * volumes, targets and rates - immediately after it, so a transfer whose
 * DMEM offset plus length passed 0x1000 wrote through the audio state of
 * the very commands driving it.  LOADBUFF and SAVEBUFF take both operands
 * from the alist (in/out via SETBUFF, count as w2's low half), and neither
 * was bounded, so reaching it needed nothing more than a buffer near the
 * top of DMEM.
 *
 * Masking per unit, the way the hardware does, both bounds the access and
 * reproduces the wrap. */
static void alist_dma(struct hle_t* hle, uint16_t dmem, uint32_t address,
                      uint16_t count, int to_dram)
{
    uint32_t i;

    /* enforce DMA alignment constraints */
    dmem    &= ~7;
    address &= ~7;
    count = align(count, 8);

    for (i = 0; i < count; i += 8) {
        uint8_t* const sp  = hle->alist_buffer + ((dmem + i) & 0xff8);
        uint8_t* const ram = hle->dram + address + i;

        if (to_dram)
            memcpy(ram, sp, 8);
        else
            memcpy(sp, ram, 8);
    }
}

void alist_load(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    alist_dma(hle, dmem, address, count, 0);
}

void alist_save(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    alist_dma(hle, dmem, address, count, 1);
}

void alist_move(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    while (count != 0) {
        *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);
        --count;
    }
}

void alist_copy_every_other_sample(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    /* eight output samples per iteration, counter tested after */
    count = (uint16_t)((count + 7) & ~7);
    while (count != 0) {
        *alist_s16(hle, dmemo) = *alist_s16(hle, dmemi);
        dmemo += 2;
        dmemi += 4;
        --count;
    }
}

void alist_repeat64(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint8_t count)
{
    uint16_t buffer[64];

    memcpy(buffer, hle->alist_buffer + dmemi, 128);

    while(count != 0) {
        memcpy(hle->alist_buffer + dmemo, buffer, 128);
        dmemo += 128;
        --count;
    }
}

void alist_copy_blocks(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t block_size, uint8_t count)
{
    int block_left = count;

    do
    {
        int bytes_left = block_size;

        do
        {
            memcpy(hle->alist_buffer + dmemo, hle->alist_buffer + dmemi, 0x20);
            bytes_left -= 0x20;

            dmemi += 0x20;
            dmemo += 0x20;

        } while(bytes_left > 0);

        --block_left;
    } while(block_left > 0);
}

/* Reads count bytes from each source and writes twice that, so it is the
 * command most able to run past the end of DMEM: it only takes an output
 * buffer in the upper half with a count to match.  The pointers were walked
 * unbounded, and alist_buffer is followed by alist_audio_t, so the tail of
 * an over-long interleave landed on the in/out/count and the volume state.
 * DMEM offsets wrap inside SP memory on hardware; wrap here too. */
#define ALIST_W(off) (*(uint16_t*)(hle->alist_buffer + (((off)) & 0xffe)))

void alist_interleave(struct hle_t* hle, uint16_t dmemo, uint16_t left, uint16_t right, uint16_t count)
{
    uint16_t o = dmemo, l = left, r = right;

    count >>= 2;

    while(count != 0) {
        uint16_t l1 = ALIST_W(l); l += 2;
        uint16_t l2 = ALIST_W(l); l += 2;
        uint16_t r1 = ALIST_W(r); r += 2;
        uint16_t r2 = ALIST_W(r); r += 2;

#ifdef MSB_FIRST
        ALIST_W(o) = l1; o += 2;
        ALIST_W(o) = r1; o += 2;
        ALIST_W(o) = l2; o += 2;
        ALIST_W(o) = r2; o += 2;
#else
        ALIST_W(o) = r2; o += 2;
        ALIST_W(o) = l2; o += 2;
        ALIST_W(o) = r1; o += 2;
        ALIST_W(o) = l1; o += 2;
#endif
        --count;
    }
}


/* ENVMIXER as the audio 1.0 aspMain microcode computes it: the state is
 * the raw 0x50-byte DMEM image of five vector quads -- the left volume
 * hi/lo pair, the right volume hi/lo pair, and a parameter vector of
 * [l_target, l_rate_hi, l_rate_lo, r_target, r_rate_hi, r_rate_lo, dry,
 * wet] -- and games seed that image from the CPU and start voices with
 * non-init commands, so the layout is a contract, not an internal
 * detail. Each 8-sample block multiplies the per-lane 32-bit volumes by
 * the Q16.16 rate through the vmudl/vmadm/vmadn/vmadh idiom (the RSP's
 * saturations included) and clamps the result to the target, and each
 * sample mixes as clamp((2*dst*0x7fff + 2*in*gain + 0x8000) >> 16) --
 * one vmulf/vmacf accumulator, not an integer add. */
/* -------------------------------------------------------------------------
 * Lane-exact model of the RSP vector unit, restricted to what aspMain's
 * cmd_ENVMIXER executes.  Every op below is transcribed from the cxd4
 * interpreter's scalar paths (CC0 public domain) and reduced to an int64
 * 48-bit accumulator per lane, which is arithmetically identical to the
 * L/M/H carry chains it uses.  alist_envmix_audio1 is then a straight
 * program-order transcription of cmd_ENVMIXER (Super Mario 64 aspMain
 * build, IMEM 0x1b38-0x1e24), delay slots included, verified bit-exact
 * against cxd4 running the ROM microcode.
 *
 * The accumulator, VCO (ne/co) and VCC (comp/clip) flags are real RSP
 * machine state: they persist across audio commands and across tasks
 * until an instruction overwrites them, and cmd_ENVMIXER's vge/vcl
 * consume the comp/clip bits its previous invocation left behind.  They
 * are therefore file-static, not per-call.  vce would only be set by
 * vch/vcr, which aspMain never executes, so it stays zero.
 * ---------------------------------------------------------------------- */

typedef int16_t ev_vr[8];

static int64_t ev_acc[8];
static uint8_t ev_ne[8], ev_co[8], ev_comp[8], ev_clip[8], ev_vce[8];

static int64_t ev_s48(int64_t a)
{
    return (int64_t)((uint64_t)a << 16) >> 16;
}

static int16_t ev_clamp_am(int64_t a) /* SIGNED_CLAMP_AM: acc[47:16] to s16 */
{
    int32_t m = (int32_t)(a >> 16);
    return (m > 32767) ? 32767 : (m < -32768) ? -32768 : (int16_t)m;
}

static int16_t ev_clamp_al(int64_t a) /* SIGNED_CLAMP_AL: saturate ACC_L */
{
    /* the whole of ACC[47:16] decides, not just its low half */
    int64_t upper = a >> 16;
    if (upper > 32767)
        return (int16_t)0xFFFF;
    if (upper < -32768)
        return 0;
    return (int16_t)(a & 0xFFFF);
}

/* vt operand: full vector when e < 0, else broadcast of lane e */
#define EV_VT(vt, e, i) ((vt)[((e) < 0) ? (i) : (e)])

static void ev_vmudl(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ((uint32_t)(uint16_t)vs[i] * (uint16_t)EV_VT(vt, e, i)) >> 16;
        vd[i] = (int16_t)(ev_acc[i] & 0xFFFF);
    }
}

static void ev_vmudm(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = (int64_t)vs[i] * (uint16_t)EV_VT(vt, e, i);
        vd[i] = (int16_t)((ev_acc[i] >> 16) & 0xFFFF);
    }
}

static void ev_vmadm(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ev_s48(ev_acc[i] + (int64_t)vs[i] * (uint16_t)EV_VT(vt, e, i));
        vd[i] = ev_clamp_am(ev_acc[i]);
    }
}

static void ev_vmadn(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ev_s48(ev_acc[i] + (int64_t)(uint16_t)vs[i] * EV_VT(vt, e, i));
        vd[i] = ev_clamp_al(ev_acc[i]);
    }
}

static void ev_vmadh(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ev_s48(ev_acc[i] + ((int64_t)vs[i] * EV_VT(vt, e, i) * 65536));
        vd[i] = ev_clamp_am(ev_acc[i]);
    }
}

static void ev_vmulf(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ev_s48(2 * (int64_t)vs[i] * EV_VT(vt, e, i) + 0x8000);
        vd[i] = ev_clamp_am(ev_acc[i]);
    }
}

static void ev_vmacf(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        ev_acc[i] = ev_s48(ev_acc[i] + 2 * (int64_t)vs[i] * EV_VT(vt, e, i));
        vd[i] = ev_clamp_am(ev_acc[i]);
    }
}

static void ev_vxor(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        vd[i] = vs[i] ^ EV_VT(vt, e, i);
        ev_acc[i] = (ev_acc[i] & ~(int64_t)0xFFFF) | (uint16_t)vd[i];
    }
}

static void ev_vsubc(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        int16_t t = EV_VT(vt, e, i);
        ev_ne[i] = (vs[i] != t);
        ev_co[i] = ((uint16_t)vs[i] < (uint16_t)t);
        vd[i] = (int16_t)(vs[i] - t);
        ev_acc[i] = (ev_acc[i] & ~(int64_t)0xFFFF) | (uint16_t)vd[i];
    }
}

static void ev_vsub(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        int32_t d = (int32_t)vs[i] - EV_VT(vt, e, i) - ev_co[i];
        ev_acc[i] = (ev_acc[i] & ~(int64_t)0xFFFF) | (uint16_t)(int16_t)d;
        vd[i] = (d > 32767) ? 32767 : (d < -32768) ? -32768 : (int16_t)d;
    }
    memset(ev_ne, 0, sizeof(ev_ne));
    memset(ev_co, 0, sizeof(ev_co));
}

static void ev_vge(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        int16_t t = EV_VT(vt, e, i);
        uint8_t eq = (vs[i] == t) & !(ev_ne[i] & ev_co[i]);
        uint8_t cond = (vs[i] > t) | eq;
        vd[i] = cond ? vs[i] : t;
        ev_acc[i] = (ev_acc[i] & ~(int64_t)0xFFFF) | (uint16_t)vd[i];
        ev_comp[i] = cond;
        ev_clip[i] = 0;
        ev_ne[i] = ev_co[i] = 0;
    }
}

static void ev_vcl(ev_vr vd, const ev_vr vs, const ev_vr vt, int e)
{
    /* transcribed from cxd4 do_cl */
    unsigned i;
    for (i = 0; i < 8; ++i) {
        uint16_t vb = (uint16_t)vs[i];
        uint16_t t16 = (uint16_t)EV_VT(vt, e, i);
        uint16_t vc = t16;
        uint8_t eq = ev_ne[i] ^ 1;
        uint8_t sn = ev_co[i];
        int16_t diff;
        uint8_t uz, lz, gen, len, le, ge, cmp;

        vc = (uint16_t)((vc ^ -(int16_t)sn) + sn); /* conditional negate */
        diff = (int16_t)(vb - vc);
        uz = (uint8_t)(((int32_t)vb + t16 - 65536) >> 31 & 1);
        lz = (diff == 0);
        gen = lz | uz;
        len = lz & uz;
        gen = gen & ev_vce[i];
        len = (uint8_t)(len & (ev_vce[i] ^ 1));
        len = len | gen;
        gen = (vb >= vc);

        cmp = eq & sn;
        le = cmp ? len : ev_comp[i];

        cmp = (uint8_t)(eq & (sn ^ 1));
        ge = cmp ? gen : ev_clip[i];

        cmp = sn ? le : ge;
        vd[i] = cmp ? (int16_t)vc : vs[i];
        ev_acc[i] = (ev_acc[i] & ~(int64_t)0xFFFF) | (uint16_t)vd[i];

        ev_clip[i] = ge;
        ev_comp[i] = le;
        ev_ne[i] = ev_co[i] = ev_vce[i] = 0;
    }
}

static void ev_lqv(struct hle_t* hle, ev_vr vr, uint16_t dmem)
{
    unsigned i;
    for (i = 0; i < 8; ++i)
        vr[i] = *alist_s16(hle, (uint16_t)((dmem + 2*i) & 0xffe));
}

static void ev_sqv(struct hle_t* hle, const ev_vr vr, uint16_t dmem)
{
    unsigned i;
    for (i = 0; i < 8; ++i)
        *alist_s16(hle, (uint16_t)((dmem + 2*i) & 0xffe)) = vr[i];
}

void alist_envmix_audio1(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    /* Program-order transcription of cmd_ENVMIXER, delay slots included.
     * Registers named after the microcode's:
     *   v20/v21 = left volume hi/lo,   v18/v19 = right volume hi/lo,
     *   v24 = params, v30 = ramp fraction table, v31 = all ones, v0 = 0,
     *   v17 = input, v29/v27 = dry-L / wet-L, v28/v26 = dry-R / wet-R. */
    static const ev_vr v30_frac = {
        0x2000, 0x4000, 0x6000, (int16_t)0x8000,
        (int16_t)0xa000, (int16_t)0xc000, (int16_t)0xe000, (int16_t)0xffff
    };
    static const ev_vr v31_ones = { 1, 1, 1, 1, 1, 1, 1, 1 };
    static const ev_vr v0_zero  = { 0, 0, 0, 0, 0, 0, 0, 0 };
    ev_vr v20, v21, v18, v19, v24, v22, v23;
    ev_vr v17, v29, v27, v28, v26, v16, v15;
    ev_vr sev; /* 0x7fff scalar as a register lane, v10[6] */
    int16_t rate_hi_l, rate_hi_r;
    int32_t remaining;
    uint16_t p_in = dmemi, p_dl = dmem_dl, p_dr = dmem_dr;
    uint16_t p_wl = dmem_wl, p_wr = dmem_wr;
    uint16_t wstep = aux ? 0x10 : 0;
    unsigned i;

    sev[6] = 32767;

    if (init) {
        /* lqv $v24, 0x10($24): params live in the audio struct as the
         * SETVOL commands wrote them */
        v24[0] = target[0];
        v24[1] = (int16_t)(rate[0] >> 16);
        v24[2] = (int16_t)(rate[0] & 0xffff);
        v24[3] = target[1];
        v24[4] = (int16_t)(rate[1] >> 16);
        v24[5] = (int16_t)(rate[1] & 0xffff);
        v24[6] = dry;
        v24[7] = wet;
    } else {
        /* state DMA lands in the DMEM slab, and the vectors load from it;
         * the slab image matters because RESAMPLE's state save carries
         * whatever the previous occupant left in bytes it does not write */
        for (i = 0; i < 0x50; i += 2)
            *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + i)) =
                (int16_t)*dram_u16(hle, address + i);
        for (i = 0; i < 8; ++i) {
            v20[i] = *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + i*2));
            v21[i] = *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + 0x10 + i*2));
            v18[i] = *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + 0x20 + i*2));
            v19[i] = *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + 0x30 + i*2));
            v24[i] = *alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + 0x40 + i*2));
        }
    }

    rate_hi_l = v24[1]; /* mfc2 $21, $v24[2] */
    rate_hi_r = v24[4]; /* mfc2 $20, $v24[8] */

    remaining = (int32_t)count; /* $14 */

    if (init) {
        /* ---- left seed (0x1bec..) ---- */
        ev_lqv(hle, v17, p_in);
        ev_lqv(hle, v29, p_dl);
        if (aux)
            ev_lqv(hle, v27, p_wl);
        else
            memset(v27, 0, sizeof(v27)); /* reads DMEM scratch; result discarded */
        ev_vxor(v21, v21, v21, -1);
        /* lsv $v20[14]: lane 7 only; other lanes keep prior register content,
         * which the [7]-selects below never consume */
        v20[7] = vol[0];
        ev_vmudm(v23, v20, v24, 2);
        ev_vmadh(v22, v20, v24, 1);
        ev_vmadn(v23, v31_ones, v0_zero, 0);
        ev_vsubc(v23, v23, v21, -1);
        ev_vsub(v22, v22, v20, -1);
        ev_vmudl(v23, v30_frac, v23, 7);
        ev_vmadn(v23, v30_frac, v22, 7);
        ev_vmadm(v22, v31_ones, v0_zero, 0);
        ev_vmadm(v21, v31_ones, v21, 7);
        ev_vmadh(v20, v31_ones, v20, 7);
        ev_vmadn(v21, v31_ones, v0_zero, 0); /* bgtz delay slot: both paths */
        if (rate_hi_l > 0)
            ev_vcl(v20, v20, v24, 0);
        else
            ev_vge(v20, v20, v24, 0);
        /* ---- first-block left mix (0x1c48..) ---- */
        ev_vmulf(v16, v20, v24, 6);
        ev_vmulf(v15, v20, v24, 7);
        ev_vmulf(v29, v29, sev, 6);
        ev_vmacf(v29, v17, v16, -1);
        ev_vmulf(v27, v27, sev, 6);
        ev_vmacf(v27, v17, v15, -1);
        ev_sqv(hle, v29, p_dl);
        if (aux)
            ev_sqv(hle, v27, p_wl);
        /* ---- right seed ---- */
        ev_lqv(hle, v28, p_dr);
        if (aux)
            ev_lqv(hle, v26, p_wr);
        else
            memset(v26, 0, sizeof(v26));
        ev_vxor(v19, v19, v19, -1);
        v18[7] = vol[1]; /* lsv $v18[14] */
        ev_vmudm(v23, v18, v24, 5);
        ev_vmadh(v22, v18, v24, 4);
        ev_vmadn(v23, v31_ones, v0_zero, 0);
        ev_vsubc(v23, v23, v19, -1);
        ev_vsub(v22, v22, v18, -1);
        ev_vmudl(v23, v30_frac, v23, 7);
        ev_vmadn(v23, v30_frac, v22, 7);
        ev_vmadm(v22, v31_ones, v0_zero, 0);
        ev_vmadm(v19, v31_ones, v19, 7);
        ev_vmadh(v18, v31_ones, v18, 7);
        ev_vmadn(v19, v31_ones, v0_zero, 0); /* bgtz delay slot */
        if (rate_hi_r > 0)
            ev_vcl(v18, v18, v24, 3);
        else
            ev_vge(v18, v18, v24, 3);
        /* ---- first-block right mix (0x1cb8..) ---- */
        ev_vmulf(v16, v18, v24, 6);
        ev_vmulf(v15, v18, v24, 7);
        ev_vmulf(v28, v28, sev, 6);
        ev_vmacf(v28, v17, v16, -1);
        ev_vmulf(v26, v26, sev, 6);
        ev_vmacf(v26, v17, v15, -1);
        ev_sqv(hle, v28, p_dr);
        if (aux)
            ev_sqv(hle, v26, p_wr);
        remaining -= 0x10;
        p_in += 0x10;
        p_dl += 0x10;
        p_dr += 0x10;
        p_wl += wstep;
        p_wr += wstep;
    }

    /* ---- 0x1cf0: left advance (entered by both paths) ---- */
    ev_vmudl(v23, v21, v24, 2);
    ev_vmadm(v23, v20, v24, 2);
    ev_vmadn(v23, v21, v24, 1);
    ev_vmadh(v20, v20, v24, 1);
    ev_vmadn(v21, v31_ones, v0_zero, 0);

    /* ---- 0x1d04: block loop; the body always runs at least once ---- */
    for (;;) {
        ev_lqv(hle, v17, p_in); /* bgtz delay slot */
        if (rate_hi_l > 0)
            ev_vcl(v20, v20, v24, 0);
        else
            ev_vge(v20, v20, v24, 0);
        /* right advance, interleaved with dry/wet-left loads */
        ev_vmudl(v23, v19, v24, 5);
        ev_vmadm(v23, v18, v24, 5);
        ev_vmadn(v23, v19, v24, 4);
        ev_lqv(hle, v29, p_dl);
        ev_vmadh(v18, v18, v24, 4);
        if (aux)
            ev_lqv(hle, v27, p_wl);
        else
            memset(v27, 0, sizeof(v27));
        ev_vmadn(v19, v31_ones, v0_zero, 0);
        /* left gains; lhi/llo staged to the state slab every iteration */
        ev_vmulf(v16, v20, v24, 6);
        ev_vmulf(v15, v20, v24, 7);
        /* left mix */
        ev_vmulf(v29, v29, sev, 6);
        ev_vmacf(v29, v17, v16, -1);
        ev_lqv(hle, v28, p_dr);
        ev_vmulf(v27, v27, sev, 6);
        if (aux)
            ev_lqv(hle, v26, p_wr);
        else
            memset(v26, 0, sizeof(v26));
        ev_vmacf(v27, v17, v15, -1);
        ev_sqv(hle, v29, p_dl); /* bgtz delay slot */
        /* sqv $v20/$v21: lhi/llo staged into the DMEM slab every block */
        ev_sqv(hle, v20, ALIST_AUDIO_STATE_SLAB);
        ev_sqv(hle, v21, ALIST_AUDIO_STATE_SLAB + 0x10);
        if (rate_hi_r > 0)
            ev_vcl(v18, v18, v24, 3);
        else
            ev_vge(v18, v18, v24, 3);
        /* next iteration's left advance, interleaved with wet-left store */
        ev_vmudl(v23, v21, v24, 2);
        if (aux)
            ev_sqv(hle, v27, p_wl);
        ev_vmadm(v23, v20, v24, 2);
        ev_vmadn(v23, v21, v24, 1);
        ev_vmadh(v20, v20, v24, 1);
        ev_vmadn(v21, v31_ones, v0_zero, 0);
        /* right gains and mix */
        ev_vmulf(v16, v18, v24, 6);
        remaining -= 0x10;
        ev_vmulf(v15, v18, v24, 7);
        p_dl += 0x10;
        ev_vmulf(v28, v28, sev, 6);
        p_wl += wstep;
        ev_vmacf(v28, v17, v16, -1);
        p_in += 0x10;
        ev_vmulf(v26, v26, sev, 6);
        ev_vmacf(v26, v17, v15, -1);
        ev_sqv(hle, v28, p_dr);
        p_dr += 0x10;
        if (remaining <= 0) {
            if (aux)
                ev_sqv(hle, v26, p_wr); /* blez delay slot */
            break;
        }
        if (aux)
            ev_sqv(hle, v26, p_wr);
        p_wr += wstep; /* j delay slot */
    }

    /* ---- 0x1dfc: rhi/rlo/params join lhi/llo in the slab, and the DMA
     * writes the whole 0x50-byte slab image out.  rhi is this block's
     * clamped value; rlo is this block's advanced low half. ---- */
    ev_sqv(hle, v18, ALIST_AUDIO_STATE_SLAB + 0x20);
    ev_sqv(hle, v19, ALIST_AUDIO_STATE_SLAB + 0x30);
    ev_sqv(hle, v24, ALIST_AUDIO_STATE_SLAB + 0x40);
    for (i = 0; i < 0x50; i += 2)
        *dram_u16(hle, address + i) =
            (uint16_t)*alist_s16(hle, (uint16_t)(ALIST_AUDIO_STATE_SLAB + i));
}

#undef EM_IN
#undef EM_DL
#undef EM_DR
#undef EM_WL
#undef EM_WR


void alist_envmix_exp(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    size_t n = (aux) ? 4 : 2;

    const int16_t* const in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t* const dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t* const dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t* const wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t* const wr = (int16_t*)(hle->alist_buffer + dmem_wr);

    struct ramp_t ramps[2];
    int32_t exp_seq[2];
    int32_t exp_rates[2];

    uint32_t ptr = 0;
    int x, y;
    short save_buffer[40];

    /* The microcode DMAs the state image into the shared staging slab
     * (skipped on init, which leaves the previous occupant's bytes in
     * place); keep the slab mirror in sync so later commands see the
     * same residue a real RSP would. */
    if (!init)
        memcpy(hle->alist_buffer + ALIST_AUDIO_STATE_SLAB,
               hle->dram + address, sizeof(save_buffer));

    memcpy((uint8_t *)save_buffer, (hle->dram + address), sizeof(save_buffer));
    if (init) {
        ramps[0].value  = vol[0] * 65536;
        ramps[1].value  = vol[1] * 65536;
        ramps[0].target = target[0] * 65536;
        ramps[1].target = target[1] * 65536;
        exp_rates[0]    = rate[0];
        exp_rates[1]    = rate[1];
        exp_seq[0]      = (vol[0] * rate[0]);
        exp_seq[1]      = (vol[1] * rate[1]);
    } else {
        wet             = *(int16_t *)(save_buffer +  0); /* 0-1 */
        dry             = *(int16_t *)(save_buffer +  2); /* 2-3 */
        ramps[0].target = *(int32_t *)(save_buffer +  4); /* 4-5 */
        ramps[1].target = *(int32_t *)(save_buffer +  6); /* 6-7 */
        exp_rates[0]    = *(int32_t *)(save_buffer +  8); /* 8-9 (save_buffer is a 16bit pointer) */
        exp_rates[1]    = *(int32_t *)(save_buffer + 10); /* 10-11 */
        exp_seq[0]      = *(int32_t *)(save_buffer + 12); /* 12-13 */
        exp_seq[1]      = *(int32_t *)(save_buffer + 14); /* 14-15 */
        ramps[0].value  = *(int32_t *)(save_buffer + 16); /* 12-13 */
        ramps[1].value  = *(int32_t *)(save_buffer + 18); /* 14-15 */
    }

    /* init which ensure ramp.step != 0 iff ramp.value == ramp.target */
    ramps[0].step = ramps[0].target - ramps[0].value;
    ramps[1].step = ramps[1].target - ramps[1].value;

    for (y = 0; y < count; y += 16) {

        if (ramps[0].step != 0)
        {
            exp_seq[0] = ((int64_t)exp_seq[0]*(int64_t)exp_rates[0]) >> 16;
            ramps[0].step = (exp_seq[0] - ramps[0].value) >> 3;
        }

        if (ramps[1].step != 0)
        {
            exp_seq[1] = ((int64_t)exp_seq[1]*(int64_t)exp_rates[1]) >> 16;
            ramps[1].step = (exp_seq[1] - ramps[1].value) >> 3;
        }

        for (x = 0; x < 8; ++x) {
            int16_t  gains[4];
            int16_t* buffers[4];
            int16_t l_vol = ramp_step(&ramps[0]);
            int16_t r_vol = ramp_step(&ramps[1]);

            buffers[0] = dl + (ptr^S);
            buffers[1] = dr + (ptr^S);
            buffers[2] = wl + (ptr^S);
            buffers[3] = wr + (ptr^S);

            gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
            gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
            gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
            gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

            alist_envmix_mix(n, buffers, gains, in[ptr^S]);
            ++ptr;
        }
    }

    *(int16_t *)(save_buffer +  0) = wet;               /* 0-1 */
    *(int16_t *)(save_buffer +  2) = dry;               /* 2-3 */
    *(int32_t *)(save_buffer +  4) = (int32_t)ramps[0].target;   /* 4-5 */
    *(int32_t *)(save_buffer +  6) = (int32_t)ramps[1].target;   /* 6-7 */
    *(int32_t *)(save_buffer +  8) = exp_rates[0];      /* 8-9 (save_buffer is a 16bit pointer) */
    *(int32_t *)(save_buffer + 10) = exp_rates[1];      /* 10-11 */
    *(int32_t *)(save_buffer + 12) = exp_seq[0];        /* 12-13 */
    *(int32_t *)(save_buffer + 14) = exp_seq[1];        /* 14-15 */
    *(int32_t *)(save_buffer + 16) = (int32_t)ramps[0].value;    /* 12-13 */
    *(int32_t *)(save_buffer + 18) = (int32_t)ramps[1].value;    /* 14-15 */
    memcpy(hle->dram + address, (uint8_t *)save_buffer, sizeof(save_buffer));

    /* The saved image is what the slab holds afterwards on hardware. */
    memcpy(hle->alist_buffer + ALIST_AUDIO_STATE_SLAB,
           (uint8_t *)save_buffer, sizeof(save_buffer));
}

/* the DMEM slab the aspMain state transfers stage through */
enum { AUDIO_STATE_SLAB = 0xf90 };

void alist_envmix_ge(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    unsigned k;
    size_t n = (aux) ? 4 : 2;

    const int16_t* const in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t* const dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t* const dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t* const wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t* const wr = (int16_t*)(hle->alist_buffer + dmem_wr);

    struct ramp_t ramps[2];
    short save_buffer[40];

    /* the microcode moves this block with lqv/sqv: big-endian halfwords
     * in DRAM.  A byte copy on the emulated-memory container lands each
     * value in the other half of its 32-bit word. */
    {
        unsigned h;
        for (h = 0; h < 40; ++h)
            save_buffer[h] = (short)*dram_u16(hle, address + 2*h);
    }
    if (init) {
        ramps[0].value  = vol[0] * 65536;
        ramps[1].value  = vol[1] * 65536;
        ramps[0].target = target[0] * 65536;
        ramps[1].target = target[1] * 65536;
        ramps[0].step   = rate[0] / 8;
        ramps[1].step   = rate[1] / 8;
    } else {
        wet             = *(int16_t *)(save_buffer +  0);   /* 0-1 */
        dry             = *(int16_t *)(save_buffer +  2);   /* 2-3 */
        ramps[0].target = *(int32_t *)(save_buffer +  4);   /* 4-5 */
        ramps[1].target = *(int32_t *)(save_buffer +  6);   /* 6-7 */
        ramps[0].step   = *(int32_t *)(save_buffer +  8);   /* 8-9 (save_buffer is a 16bit pointer) */
        ramps[1].step   = *(int32_t *)(save_buffer + 10);   /* 10-11 */
        /*                *(int32_t *)(save_buffer + 12);*/ /* 12-13 */
        /*                *(int32_t *)(save_buffer + 14);*/ /* 14-15 */
        ramps[0].value  = *(int32_t *)(save_buffer + 16);   /* 12-13 */
        ramps[1].value  = *(int32_t *)(save_buffer + 18);   /* 14-15 */
    }

    count >>= 1;
    for (k = 0; k < count; ++k) {
        int16_t  gains[4];
        int16_t* buffers[4];
        int16_t l_vol = ramp_step(&ramps[0]);
        int16_t r_vol = ramp_step(&ramps[1]);

        buffers[0] = dl + (k^S);
        buffers[1] = dr + (k^S);
        buffers[2] = wl + (k^S);
        buffers[3] = wr + (k^S);

        gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
        gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
        gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
        gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

        alist_envmix_mix(n, buffers, gains, in[k^S]);
    }

    *(int16_t *)(save_buffer +  0) = wet;               /* 0-1 */
    *(int16_t *)(save_buffer +  2) = dry;               /* 2-3 */
    *(int32_t *)(save_buffer +  4) = (int32_t)ramps[0].target;   /* 4-5 */
    *(int32_t *)(save_buffer +  6) = (int32_t)ramps[1].target;   /* 6-7 */
    *(int32_t *)(save_buffer +  8) = (int32_t)ramps[0].step;     /* 8-9 (save_buffer is a 16bit pointer) */
    *(int32_t *)(save_buffer + 10) = (int32_t)ramps[1].step;     /* 10-11 */
    /**(int32_t *)(save_buffer + 12);*/                 /* 12-13 */
    /**(int32_t *)(save_buffer + 14);*/                 /* 14-15 */
    *(int32_t *)(save_buffer + 16) = (int32_t)ramps[0].value;    /* 12-13 */
    *(int32_t *)(save_buffer + 18) = (int32_t)ramps[1].value;    /* 14-15 */
    {
        unsigned h;
        for (h = 0; h < 40; ++h)
            *dram_u16(hle, address + 2*h) = (uint16_t)save_buffer[h];
    }
    /* The handler stages this block through the shared DMEM slab and
     * it stays there once the command returns.  The resampler moves
     * 0x20 bytes out of the same slab while owning only part of it, so
     * a following resample writes back whatever this left; mirror the
     * block so the shadow carries it. */
    {
        unsigned h;
        for (h = 0; h < 40; ++h)
            *(int16_t*)(hle->alist_buffer +
                        (((AUDIO_STATE_SLAB + 2*h) ^ S16) & 0xfff)) = save_buffer[h];
    }
}
void alist_envmix_ge_lanes(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    /* The GoldenEye/Blast Corps envmixer keeps its envelope the way the
     * naudio one does: eight 32-bit lane accumulators per channel, held
     * as separate high and low vectors, followed by the parameter
     * vector.  The block is five vectors - forty halfwords - and the
     * microcode moves it with lqv/sqv.
     *
     * On an init call the lanes are seeded from the staged parameters,
     *   lane[j] = (vol << 16) + rate_hi * idx[j] + ((rate_lo * idx[j]) >> 16)
     * with idx[] holding j/8 in unsigned 0.16 (the last lane one LSB
     * short of 1.0).  The block loop then adds the whole 32-bit rate
     * once per eight samples with a vaddc/vadd pair, so the low halves
     * wrap with carry while the high halves saturate, and clamps only
     * the high halves against the target - a ramp sitting at its target
     * keeps stepping its low halves. */
    static const uint16_t ramp_idx[8] = {
        0x2000, 0x4000, 0x6000, 0x8000, 0xa000, 0xc000, 0xe000, 0xffff
    };

    size_t m, j;
    int32_t lane[2][8];
    int16_t tgt[2];
    int32_t rt[2];
    int16_t save_buffer[40];
    size_t blocks = (count >> 1) / 8;
    size_t n = (aux) ? 4 : 2;

    const int16_t* const in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t* const dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t* const dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t* const wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t* const wr = (int16_t*)(hle->alist_buffer + dmem_wr);

    for (j = 0; j < 40; ++j)
        save_buffer[j] = (int16_t)*dram_u16(hle, address + 2*j);

    if (init) {
        int c;
        tgt[0] = target[0];
        tgt[1] = target[1];
        rt[0]  = rate[0];
        rt[1]  = rate[1];
        for (c = 0; c < 2; ++c) {
            int16_t  hi = (int16_t)((uint32_t)rt[c] >> 16);
            uint16_t lo = (uint16_t)rt[c];
            for (j = 0; j < 8; ++j) {
                int64_t v = ((int64_t)vol[c] * 65536)
                    + (int64_t)hi * ramp_idx[j]
                    + (int64_t)(((uint32_t)lo * ramp_idx[j]) >> 16);
                if (v >  2147483647LL) v =  2147483647LL;
                if (v < -2147483648LL) v = -2147483648LL;
                lane[c][j] = (int32_t)v;
            }
        }
    }
    else {
        for (j = 0; j < 8; ++j) {
            lane[0][j] = ((int32_t)save_buffer[j] * 65536) | (uint16_t)save_buffer[j +  8];
            lane[1][j] = ((int32_t)save_buffer[j + 16] * 65536) | (uint16_t)save_buffer[j + 24];
        }
        tgt[0] = save_buffer[32];
        rt[0]  = ((int32_t)save_buffer[33] * 65536) | (uint16_t)save_buffer[34];
        tgt[1] = save_buffer[35];
        rt[1]  = ((int32_t)save_buffer[36] * 65536) | (uint16_t)save_buffer[37];
        dry    = save_buffer[38];
        wet    = save_buffer[39];
    }

    for (m = 0; m < blocks; ++m) {
        int c;
        int16_t l_vol[8], r_vol[8];

        for (c = 0; c < 2; ++c) {
            /* the direction test is strict: a zero rate ramps down, so
             * the lanes clamp against the target from above */
            bool ascend = ((int16_t)((uint32_t)rt[c] >> 16) > 0);
            for (j = 0; j < 8; ++j) {
                int16_t hi;
                if (!init || m != 0) {
                    uint32_t lo = ((uint32_t)lane[c][j] & 0xffff)
                                + ((uint32_t)rt[c] & 0xffff);
                    int32_t  h  = (lane[c][j] >> 16)
                                + (int16_t)((uint32_t)rt[c] >> 16)
                                + (int32_t)(lo >> 16);
                    if (h >  32767) h =  32767;
                    if (h < -32768) h = -32768;
                    lane[c][j] = (h * 65536) | (lo & 0xffff);
                }
                hi = (int16_t)((uint32_t)lane[c][j] >> 16);
                if (ascend) {
                    if (hi > tgt[c]) hi = tgt[c];
                } else {
                    if (hi < tgt[c]) hi = tgt[c];
                }
                lane[c][j] = ((int32_t)hi * 65536) | ((uint32_t)lane[c][j] & 0xffff);
                if (c == 0) l_vol[j] = hi; else r_vol[j] = hi;
            }
        }

        for (j = 0; j < 8; ++j) {
            size_t k = m * 8 + j;
            int16_t  gains[4];
            int16_t* buffers[4];

            buffers[0] = dl + (k^S);
            buffers[1] = dr + (k^S);
            buffers[2] = wl + (k^S);
            buffers[3] = wr + (k^S);

            gains[0] = clamp_s16((l_vol[j] * dry + 0x4000) >> 15);
            gains[1] = clamp_s16((r_vol[j] * dry + 0x4000) >> 15);
            gains[2] = clamp_s16((l_vol[j] * wet + 0x4000) >> 15);
            gains[3] = clamp_s16((r_vol[j] * wet + 0x4000) >> 15);

            alist_envmix_mix(n, buffers, gains, in[k^S]);
        }
    }

    for (j = 0; j < 8; ++j) {
        save_buffer[j]      = (int16_t)((uint32_t)lane[0][j] >> 16);
        save_buffer[j +  8] = (int16_t)((uint16_t)lane[0][j]);
        save_buffer[j + 16] = (int16_t)((uint32_t)lane[1][j] >> 16);
        save_buffer[j + 24] = (int16_t)((uint16_t)lane[1][j]);
    }
    save_buffer[32] = tgt[0];
    save_buffer[33] = (int16_t)((uint32_t)rt[0] >> 16);
    save_buffer[34] = (int16_t)((uint16_t)rt[0]);
    save_buffer[35] = tgt[1];
    save_buffer[36] = (int16_t)((uint32_t)rt[1] >> 16);
    save_buffer[37] = (int16_t)((uint16_t)rt[1]);
    save_buffer[38] = dry;
    save_buffer[39] = wet;

    for (j = 0; j < 40; ++j)
        *dram_u16(hle, address + 2*j) = (uint16_t)save_buffer[j];
    /* The handler stages this block through the shared DMEM slab and
     * it stays there once the command returns.  The resampler moves
     * 0x20 bytes out of the same slab while owning only part of it, so
     * a following resample writes back whatever this left; mirror the
     * block so the shadow carries it. */
    {
        unsigned h;
        for (h = 0; h < 40; ++h)
            *(int16_t*)(hle->alist_buffer +
                        (((AUDIO_STATE_SLAB + 2*h) ^ S16) & 0xfff)) = save_buffer[h];
    }
}

void alist_envmix_lin(
        struct hle_t* hle,
        bool init,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address,
        enum alist_envmix_input input_mode)
{
    /* Exact model of the naudio ENVMIXER inner loop.
     *
     * The microcode does not step the envelope once per sample. It keeps,
     * per channel, eight 32-bit lane accumulators seeded with
     *   lane[j] = (vol << 16) + rate_hi * idx[j] + ((rate_lo * idx[j]) >> 16)
     * where idx[] holds j/8 in unsigned 0.16 (the last lane being 0xffff,
     * one LSB short of 1.0), then adds the full 32-bit rate once per block
     * of eight samples and clamps only the high halves against the target.
     * The input path depends on the ucode revision (input_mode): the
     * original revision (plain naudio, Banjo-Kazooie) feeds the samples
     * to the mix unchanged and has no phase feature at all; the
     * naudio_mp3/naudio_dk revisions (Perfect Dark, Banjo-Tooie, Jet
     * Force Gemini, Mickey's Speedway, Donkey Kong 64) apply a
     * one's-complement (vxor) inversion; the Conker revision routes the
     * samples through vmulf(src, +-0x7fff). In both transforming
     * revisions the microcode inverts the input once with the mask/scale
     * derived from the DRY gain LSB, mixes the two LEFT outputs, then
     * re-derives the input with the WET gain LSB mask/scale and mixes
     * the two RIGHT outputs - so the selection is per stereo side, not
     * per dry/wet send.
     *
     * The saved state matches the microcode layout: four vector registers
     * (hi/lo lane pairs for both channels) followed by the parameter
     * vector [target_l, rate_l_hi, rate_l_lo, target_r, rate_r_hi,
     * rate_r_lo, dry, wet]. */
    static const uint16_t ramp_idx[8] = {
        0x2000, 0x4000, 0x6000, 0x8000, 0xa000, 0xc000, 0xe000, 0xffff
    };

    size_t m, j;
    int32_t lane[2][8];
    int16_t tgt[2];
    int32_t rt[2];
    int16_t save_buffer[40];
    size_t blocks = (count >> 1) / 8;

    const int16_t * const in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t* const dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t* const dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t* const wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t* const wr = (int16_t*)(hle->alist_buffer + dmem_wr);

    if (init) {
        int c;
        tgt[0] = target[0];
        tgt[1] = target[1];
        rt[0]  = rate[0];
        rt[1]  = rate[1];
        for (c = 0; c < 2; ++c) {
            int16_t  hi = (int16_t)((uint32_t)rt[c] >> 16);
            uint16_t lo = (uint16_t)rt[c];
            for (j = 0; j < 8; ++j) {
                /* The microcode accumulates this in the 48-bit multiply
                 * accumulator and extracts the result with vmadh/vmadn,
                 * which saturate the pair to a signed 32-bit value. */
                int64_t v = ((int64_t)vol[c] * 65536)
                    + (int64_t)hi * ramp_idx[j]
                    + (int64_t)(((uint32_t)lo * ramp_idx[j]) >> 16);
                if (v >  2147483647LL) v =  2147483647LL;
                if (v < -2147483648LL) v = -2147483648LL;
                lane[c][j] = (int32_t)v;
            }
        }
    }
    else {
        /* the ucode stores this state with sqv: BE halfwords in DRAM.
         * Read it halfword-correct so resume matches the RSP layout. */
        for (j = 0; j < 40; ++j)
            save_buffer[j] = (int16_t)*dram_u16(hle, address + 2*j);
        for (j = 0; j < 8; ++j) {
            lane[0][j] = ((int32_t)save_buffer[j] * 65536) | (uint16_t)save_buffer[j +  8];
            lane[1][j] = ((int32_t)save_buffer[j + 16] * 65536) | (uint16_t)save_buffer[j + 24];
        }
        tgt[0] = save_buffer[32];
        rt[0]  = ((int32_t)save_buffer[33] * 65536) | (uint16_t)save_buffer[34];
        tgt[1] = save_buffer[35];
        rt[1]  = ((int32_t)save_buffer[36] * 65536) | (uint16_t)save_buffer[37];
        dry    = save_buffer[38];
        wet    = save_buffer[39];
    }

    {
        /* ALIST_ENVMIX_IN_VMULF: the input scale differs on the first block of
         * every call, because the setup code computes it as
         * vmulf(0x7fff, phase) (0x7ffe / -0x7fff) while the block loop
         * regenerates it with vmudh as the exact phase value
         * (0x7fff / -0x8000). */
        int16_t dry_phase = (dry & 1) ? -0x8000 : 0x7fff;
        int16_t wet_phase = (wet & 1) ? -0x8000 : 0x7fff;
        int16_t dry_scale0 = alist_envmix_premix(0x7fff, dry_phase);
        int16_t wet_scale0 = alist_envmix_premix(0x7fff, wet_phase);
        int16_t dry_mask = (dry & 1) ? -1 : 0;
        int16_t wet_mask = (wet & 1) ? -1 : 0;

        m = 0;
#ifdef ALIST_SIMD
        if (!ALIST_SIMD_OFF && envmix_apart(dmem_dl, dmem_dr, dmem_wl, dmem_wr, dmemi)) {
            const v16 vdry = v16_set1(dry), vwet = v16_set1(wet);

            for (; m < blocks; ++m) {
                const int add = !init || m != 0;
                const v16 l = v16_swap(v16_ramp(lane[0], rt[0], tgt[0], add));
                const v16 r = v16_swap(v16_ramp(lane[1], rt[1], tgt[1], add));
                v16 in_left = v16_load(in + 8*m), in_right = in_left;

                switch (input_mode) {
                case ALIST_ENVMIX_IN_VMULF:
                    in_left  = v16_mulf(in_left,  v16_set1((m == 0) ? dry_scale0 : dry_phase));
                    in_right = v16_mulf(in_right, v16_set1((m == 0) ? wet_scale0 : wet_phase));
                    break;
                case ALIST_ENVMIX_IN_VXOR:
                    in_left  = v16_xor(in_left,  v16_set1(dry_mask));
                    in_right = v16_xor(in_right, v16_set1(wet_mask));
                    break;
                default:
                    break;
                }

                v16_store(dl + 8*m, v16_mix(v16_load(dl + 8*m), in_left,  v16_mulf(l, vdry)));
                v16_store(dr + 8*m, v16_mix(v16_load(dr + 8*m), in_right, v16_mulf(r, vdry)));
                v16_store(wl + 8*m, v16_mix(v16_load(wl + 8*m), in_left,  v16_mulf(l, vwet)));
                v16_store(wr + 8*m, v16_mix(v16_load(wr + 8*m), in_right, v16_mulf(r, vwet)));
            }
        }
#endif

        for (; m < blocks; ++m) {
            int c;
            int16_t l_vol[8], r_vol[8];

            for (c = 0; c < 2; ++c) {
                bool ascend = ((int16_t)((uint32_t)rt[c] >> 16) >= 0);
                for (j = 0; j < 8; ++j) {
                    int16_t hi;
                    if (!init || m != 0) {
                        /* vaddc/vadd pair: the low half wraps with carry
                         * out, the high half is a saturating signed add. */
                        uint32_t lo = ((uint32_t)lane[c][j] & 0xffff)
                                    + ((uint32_t)rt[c] & 0xffff);
                        int32_t  h  = (lane[c][j] >> 16)
                                    + (int16_t)((uint32_t)rt[c] >> 16)
                                    + (int32_t)(lo >> 16);
                        if (h >  32767) h =  32767;
                        if (h < -32768) h = -32768;
                        lane[c][j] = (h * 65536) | (lo & 0xffff);
                    }
                    hi = (int16_t)((uint32_t)lane[c][j] >> 16);
                    if (ascend) {
                        if (hi > tgt[c]) hi = tgt[c];
                    } else {
                        if (hi < tgt[c]) hi = tgt[c];
                    }
                    lane[c][j] = ((int32_t)hi * 65536) | ((uint32_t)lane[c][j] & 0xffff);
                    if (c == 0) l_vol[j] = hi; else r_vol[j] = hi;
                }
            }

            for (j = 0; j < 8; ++j) {
                size_t k = m * 8 + j;
                int16_t in_left;
                int16_t in_right;

                switch (input_mode) {
                case ALIST_ENVMIX_IN_VMULF:
                    in_left  = alist_envmix_premix(in[k^S], (m == 0) ? dry_scale0 : dry_phase);
                    in_right = alist_envmix_premix(in[k^S], (m == 0) ? wet_scale0 : wet_phase);
                    break;
                case ALIST_ENVMIX_IN_VXOR:
                    in_left  = in[k^S] ^ dry_mask;
                    in_right = in[k^S] ^ wet_mask;
                    break;
                default:
                    in_left  = in[k^S];
                    in_right = in[k^S];
                    break;
                }

                sample_mix(dl + (k^S), in_left,  clamp_s16((l_vol[j] * dry + 0x4000) >> 15));
                sample_mix(dr + (k^S), in_right, clamp_s16((r_vol[j] * dry + 0x4000) >> 15));
                sample_mix(wl + (k^S), in_left,  clamp_s16((l_vol[j] * wet + 0x4000) >> 15));
                sample_mix(wr + (k^S), in_right, clamp_s16((r_vol[j] * wet + 0x4000) >> 15));
            }
        }
    }

    for (j = 0; j < 8; ++j) {
        save_buffer[j]      = (int16_t)((uint32_t)lane[0][j] >> 16);
        save_buffer[j +  8] = (int16_t)((uint16_t)lane[0][j]);
        save_buffer[j + 16] = (int16_t)((uint32_t)lane[1][j] >> 16);
        save_buffer[j + 24] = (int16_t)((uint16_t)lane[1][j]);
    }
    save_buffer[32] = tgt[0];
    save_buffer[33] = (int16_t)((uint32_t)rt[0] >> 16);
    save_buffer[34] = (int16_t)((uint16_t)rt[0]);
    save_buffer[35] = tgt[1];
    save_buffer[36] = (int16_t)((uint32_t)rt[1] >> 16);
    save_buffer[37] = (int16_t)((uint16_t)rt[1]);
    save_buffer[38] = dry;
    save_buffer[39] = wet;
    {
        unsigned j2;
        for (j2 = 0; j2 < 40; ++j2) {
            *dram_u16(hle, address + 2*j2) = (uint16_t)save_buffer[j2];
            hle->alist_naudio.state_scratch[2*j2]     = (uint8_t)((uint16_t)save_buffer[j2] >> 8);
            hle->alist_naudio.state_scratch[2*j2 + 1] = (uint8_t)save_buffer[j2];
        }
    }
}

void alist_envmix_nead(
        struct hle_t* hle,
        bool swap_wet_LR,
        uint16_t dmem_dl,
        uint16_t dmem_dr,
        uint16_t dmem_wl,
        uint16_t dmem_wr,
        uint16_t dmemi,
        unsigned count,
        uint16_t *env_values,
        uint16_t *env_steps,
        const int16_t *xors,
        unsigned granule,
        bool wet_bypass)
{
    /* Transcribed from the sequenced-audio microcodes.  The 16-sample
     * builds keep envelope value pairs [v, v+step] per channel, use one
     * pair lane per 8-sample half and advance both lanes by 2*step with
     * a wrapping vaddc each iteration; the Mario Kart build works in
     * 8-sample granules with a single lane per channel and a
     * non-ramping wet envelope.  Dry products are xor-masked before the
     * saturating buffer adds; the wet products are the masked dry
     * products scaled by the wet envelope, xor-masked only on the
     * builds that have wet masks.  F-Zero X skips all wet writes when
     * the second wet lane is zero.  Every build tests its counter after
     * the iteration, so the extent rounds up to the granule. */
    int16_t *in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t *dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t *dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t *wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t *wr = (int16_t*)(hle->alist_buffer + dmem_wr);
    uint16_t v[6];
    unsigned i, half, halves;

    v[0] = env_values[0]; v[1] = (uint16_t)(env_values[0] + env_steps[0]);
    v[2] = env_values[1]; v[3] = (uint16_t)(env_values[1] + env_steps[1]);
    v[4] = env_values[2]; v[5] = (uint16_t)(env_values[2] + env_steps[2]);

    halves = granule / 8;
    count = (count + granule - 1) & ~(granule - 1);

    if (swap_wet_LR)
        swap(&wl, &wr);

    {
        /* F-Zero X commits at entry: with the second wet lane zero it
         * runs a dry-only loop */
        bool skip_wet = wet_bypass && (v[5] == 0);
#ifdef ALIST_SIMD
        const bool simd = !ALIST_SIMD_OFF && envmix_apart(dmem_dl, dmem_dr, dmem_wl, dmem_wr, dmemi);
#endif

    while (count != 0) {
        for (half = 0; half < halves; ++half) {
            unsigned lane = (halves == 2) ? half : 0;
            i = 0;
#ifdef ALIST_SIMD
            if (simd) {
                const v16 s = v16_load(in);
                const v16 e = v16_set1((int16_t)v[4 + lane]);
                const v16 l = v16_xor(v16_mulhu(s, v16_set1((int16_t)v[0 + lane])), v16_set1(xors[0]));
                const v16 r = v16_xor(v16_mulhu(s, v16_set1((int16_t)v[2 + lane])), v16_set1(xors[1]));

                v16_store(dl, v16_adds(v16_load(dl), l));
                v16_store(dr, v16_adds(v16_load(dr), r));
                if (!skip_wet) {
                    v16_store(wl, v16_adds(v16_load(wl), v16_xor(v16_mulhu(l, e), v16_set1(xors[2]))));
                    v16_store(wr, v16_adds(v16_load(wr), v16_xor(v16_mulhu(r, e), v16_set1(xors[3]))));
                }
                i = 8;
            }
#endif
            for (; i < 8; ++i) {
                int16_t s = in[i^S];
                int16_t l = (int16_t)(((int32_t)s * v[0 + lane]) >> 16) ^ xors[0];
                int16_t r = (int16_t)(((int32_t)s * v[2 + lane]) >> 16) ^ xors[1];
                int16_t l2 = (int16_t)((((int32_t)l * v[4 + lane]) >> 16) ^ xors[2]);
                int16_t r2 = (int16_t)((((int32_t)r * v[4 + lane]) >> 16) ^ xors[3]);

                dl[i^S] = clamp_s16(dl[i^S] + l);
                dr[i^S] = clamp_s16(dr[i^S] + r);
                if (!skip_wet) {
                    wl[i^S] = clamp_s16(wl[i^S] + l2);
                    wr[i^S] = clamp_s16(wr[i^S] + r2);
                }
            }
            dl += 8; dr += 8; wl += 8; wr += 8; in += 8;
        }

        if (halves == 2) {
            for (i = 0; i < 6; ++i)
                v[i] = (uint16_t)(v[i] + 2 * env_steps[i >> 1]);
        }
        else {
            v[0] = (uint16_t)(v[0] + env_steps[0]);
            v[2] = (uint16_t)(v[2] + env_steps[1]);
            v[4] = (uint16_t)(v[4] + env_steps[2]);
        }
        count -= granule;
    }
    }

    env_values[0] = v[0];
    env_values[1] = v[2];
    env_values[2] = v[4];
}


void alist_mix(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    /* Offsets, not pointers: MIXER's caller aligns the count up to 32, and
     * both offsets come from the alist, so the walk can leave the buffer.
     * DMEM wraps inside SP memory. */
    uint16_t o = dmemo, i = dmemi;

    count >>= 1;

#ifdef ALIST_SIMD
    /* (a source just behind has what is written on the way) */
    const unsigned behind = ((o & 0xffe) - (i & 0xffe)) & 0xffe;

    if (!ALIST_SIMD_OFF && (behind == 0 || behind >= 16)) {
        const v16 g = v16_set1(gain);

        for (; count >= 8 && (o & 0xffe) <= 0xff0 && (i & 0xffe) <= 0xff0; count -= 8, o += 16, i += 16) {
            uint8_t* const to = hle->alist_buffer + (o & 0xffe);
            v16_store(to, v16_mix(v16_load(to), v16_load(hle->alist_buffer + (i & 0xffe)), g));
        }
    }
#endif

    while(count != 0) {
        sample_mix((int16_t*)(hle->alist_buffer + (o & 0xffe)),
                   *(const int16_t*)(hle->alist_buffer + (i & 0xffe)),
                   gain);

        o += 2;
        i += 2;
        --count;
    }
}


/* ABI1 (aspMain) block forms of MIXER / DMEMMOVE / INTERLEAVE.  The
 * microcode works on whole 16-byte vectors with explicit LQV lookahead,
 * so when the source and destination ranges overlap, every load it has
 * already issued sees the old bytes even though a sample-at-a-time walk
 * would have read back its own output.  Delay lines and in-place echo
 * mixes depend on that order. */
static void mix8(int16_t* r, const int16_t* d, const int16_t* s, int16_t gain)
{
    unsigned i;
    for (i = 0; i < 8; ++i) {
        r[i] = d[i];
        sample_mix(&r[i], s[i], gain);
    }
}

static void load8(struct hle_t* hle, int16_t* v, uint16_t dmem)
{
    unsigned i;
    for (i = 0; i < 8; ++i)
        v[i] = *alist_s16(hle, (uint16_t)(dmem + 2*i));
}

static void store8(struct hle_t* hle, uint16_t dmem, const int16_t* v)
{
    unsigned i;
    for (i = 0; i < 8; ++i)
        *alist_s16(hle, (uint16_t)(dmem + 2*i)) = v[i];
}

void alist_move_audio(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    unsigned remaining = count;

    while (remaining != 0) {
        uint8_t block[16];
        unsigned i, n = remaining < 16 ? remaining : 16;
        for (i = 0; i < n; ++i)
            block[i] = *alist_u8(hle, (uint16_t)(dmemi + i));
        for (i = 0; i < n; ++i)
            *alist_u8(hle, (uint16_t)(dmemo + i)) = block[i];
        dmemi = (uint16_t)(dmemi + n);
        dmemo = (uint16_t)(dmemo + n);
        remaining -= n;
    }
}

void alist_interleave_audio(struct hle_t* hle, uint16_t dmemo, uint16_t left, uint16_t right, uint16_t count)
{
    unsigned remaining = count;

    if ((left | right) & 15) {
        alist_interleave(hle, dmemo, left, right, count);
        return;
    }

    while (remaining >= 2) {
        int16_t l[8], r[8];
        unsigned i, n = remaining < 16 ? remaining / 2 : 8;
        for (i = 0; i < n; ++i) {
            l[i] = *alist_s16(hle, (uint16_t)(left + 2*i));
            r[i] = *alist_s16(hle, (uint16_t)(right + 2*i));
        }
        for (i = 0; i < n; ++i) {
            *alist_s16(hle, (uint16_t)(dmemo + 4*i)) = l[i];
            *alist_s16(hle, (uint16_t)(dmemo + 4*i + 2)) = r[i];
        }
        left = (uint16_t)(left + 2*n);
        right = (uint16_t)(right + 2*n);
        dmemo = (uint16_t)(dmemo + 4*n);
        remaining -= 2*n;
    }
}

/* Two vectors in flight: both destination and source pairs are loaded,
 * the first result is stored before the next source pair is loaded, and
 * the next destination pair is loaded only after both stores. */
void alist_mix_audio(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    int16_t d0[8], d1[8], s0[8], s1[8], r0[8], r1[8];
    int remaining = count;

    if ((dmemo | dmemi) & 15) {
        alist_mix(hle, dmemo, dmemi, count, gain);
        return;
    }
    if (remaining == 0)
        return;

    load8(hle, d0, dmemo);
    load8(hle, d1, (uint16_t)(dmemo + 16));
    load8(hle, s0, dmemi);
    load8(hle, s1, (uint16_t)(dmemi + 16));
    do {
        mix8(r0, d0, s0, gain);
        mix8(r1, d1, s1, gain);
        remaining -= 32;
        dmemi = (uint16_t)(dmemi + 32);
        store8(hle, dmemo, r0);
        load8(hle, s0, dmemi);
        load8(hle, s1, (uint16_t)(dmemi + 16));
        store8(hle, (uint16_t)(dmemo + 16), r1);
        dmemo = (uint16_t)(dmemo + 32);
        load8(hle, d0, dmemo);
        load8(hle, d1, (uint16_t)(dmemo + 16));
    } while (remaining > 0);
}

/* Blast Corps / Diddy Kong Racing unroll the mixer with four vectors of
 * lookahead: each SQV is followed by the LQVs of the vector four ahead,
 * so an overlapping delay mix sees a different set of old samples than
 * the standard two-vector loop above. */
void alist_mix_audio_bc(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    int16_t dst[4][8], src[4][8], result[8];
    unsigned block, blocks = (count + 15u) / 16u;

    if ((dmemo | dmemi) & 15) {
        alist_mix(hle, dmemo, dmemi, count, gain);
        return;
    }

    for (block = 0; block < 4; ++block) {
        load8(hle, dst[block], (uint16_t)(dmemo + 16*block));
        load8(hle, src[block], (uint16_t)(dmemi + 16*block));
    }
    for (block = 0; block < blocks; ++block) {
        unsigned slot = block & 3;
        mix8(result, dst[slot], src[slot], gain);
        store8(hle, (uint16_t)(dmemo + 16*block), result);
        load8(hle, src[slot], (uint16_t)(dmemi + 16*(block + 4)));
        load8(hle, dst[slot], (uint16_t)(dmemo + 16*(block + 4)));
    }
}
void alist_multQ44(struct hle_t* hle, uint16_t dmem, uint16_t count, uint8_t gain)
{
    /* The microcode splits the gain byte into unsigned nibbles: the
     * integer part goes through vmadh, the fraction (low nibble <<12)
     * through vmudm, i.e. out = clamp(x * gain / 16) with the gain
     * unsigned 0..255 - not a signed Q4.4.  The loop processes 16
     * samples per iteration and tests the counter after, so the extent
     * rounds up to 0x20 bytes. */
    int16_t *dst = (int16_t*)(hle->alist_buffer + dmem);

    count = (uint16_t)((count + 0x1f) & ~0x1f);
    count >>= 1;

    while(count != 0) {
        *dst = clamp_s16((int_fast32_t)*dst * gain >> 4);

        ++dst;
        --count;
    }
}

/* nead ADDMIXER (opcode 0x04). One known, deliberate inexactness: the
 * microcode handler opens with vaddc $v31,$v31,$v31 before its vadd
 * loop, so the first eight output samples pick up VCO carry bits
 * derived from doubling whatever the previous command left in $v31
 * (commonly the DMEM constant vector [0,1,2,0xffff,...], i.e. a +1 on
 * lane 3; data-dependent after FILTER). Reproducing it would require a
 * per-command shadow of $v31. No nead title in the validation corpus
 * (Majora's Mask, ~20k tasks) issues ADDMIXER at all, and the
 * divergence is at most +1 LSB on at most 8 samples, so the plain
 * saturating add below is kept. Verified against cxd4 with synthetic
 * probe alists; revisit with $v31 tracking if a real consumer shows
 * up in A/B testing. */
void alist_add(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    int16_t       *dst = (int16_t*)(hle->alist_buffer + dmemo);
    const int16_t *src = (int16_t*)(hle->alist_buffer + dmemi);

    count >>= 1;

    while(count != 0) {
        *dst = clamp_s16(*dst + *src);

        ++dst;
        ++src;
        --count;
    }
}

static void alist_resample_reset(struct hle_t* hle, uint16_t pos, uint32_t* pitch_accu)
{
    unsigned k;

    for(k = 0; k < 4; ++k)
        *sample(hle, pos + k) = 0;

    *pitch_accu = 0;
}

static void alist_resample_load(struct hle_t* hle, uint32_t address, uint16_t pos, uint32_t* pitch_accu)
{
    *sample(hle, pos + 0) = *dram_u16(hle, address + 0);
    *sample(hle, pos + 1) = *dram_u16(hle, address + 2);
    *sample(hle, pos + 2) = *dram_u16(hle, address + 4);
    *sample(hle, pos + 3) = *dram_u16(hle, address + 6);

    *pitch_accu = *dram_u16(hle, address + 8);
}

static void alist_resample_save(struct hle_t* hle, uint32_t address, uint16_t pos, uint32_t pitch_accu)
{
    *dram_u16(hle, address + 0) = *sample(hle, pos + 0);
    *dram_u16(hle, address + 2) = *sample(hle, pos + 1);
    *dram_u16(hle, address + 4) = *sample(hle, pos + 2);
    *dram_u16(hle, address + 6) = *sample(hle, pos + 3);

    *dram_u16(hle, address + 8) = pitch_accu;
}

/* Opt-in enhanced voice interpolation (see resample_hq.c).  Fills *out and
 * returns non-zero when the enhancement is on; returns zero to leave the
 * exact microcode path in place.  Same input stream, same accumulator and
 * the same number of outputs, so nothing the command list computed has to
 * change - only the interpolated value differs.  Not bit-exact against the
 * interpreter by construction. */
static int resample_hq_sample(struct hle_t* hle, unsigned ipos,
                              uint32_t pitch, uint32_t pitch_accu,
                              int16_t* out)
{
    const int16_t* k = resample_hq_taps(pitch, pitch_accu);
    int64_t        acc = 0;
    int            taps;
    int            t;

    if (k == NULL)
        return 0;

    taps = resample_hq_taps_count();

    /* Centre the window on the pair the microcode interpolates between.
     * Its four taps weight x[0..3], but the result sits between x[1] and
     * x[2]: fed a ramp the four-tap returns position 1 + phase.  Centring
     * a sample earlier reconstructs from the wrong pair, which on
     * material with energy near Nyquist rings audibly.  64 taps of
     * 16-bit input against Q15 coefficients reach 2^36, so the
     * accumulator has to be 64-bit. */
    for (t = 0; t < taps; ++t)
        acc += (int64_t)*sample(hle, ipos + t - (taps / 2 - 2)) * k[t];

    /* round half-up: keeps the error zero-mean instead of biasing every
     * sample toward zero */
    *out = clamp_s16((int32_t)((acc + 0x4000) >> 15));
    return 1;
}

void alist_resample(
        struct hle_t* hle,
        bool init,
        bool flag2,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    uint32_t pitch_accu;

    uint16_t ipos = dmemi >> 1;
    uint16_t opos = dmemo >> 1;
    count >>= 1;
    ipos -= 4;

    if (flag2)
        HleWarnMessage(hle->user_defined, "alist_resample: flag2 is not implemented");

    if (init)
        alist_resample_reset(hle, ipos, &pitch_accu);
    else
        alist_resample_load(hle, address, ipos, &pitch_accu);

    while (count != 0) {
        const int16_t* lut = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);

        /* The microcode computes each tap with vmulf (independently
         * rounded and clamped Q15 product: (2*a*b + 0x8000) >> 16) and
         * combines them with a tree of saturating vadds:
         * sat(sat(q0+q1) + sat(q2+q3)). Summing raw products and
         * shifting once is up to a few LSBs off, which is audible as a
         * DC bias on near-silent material and breaks bit-exactness
         * against LLE. */
        int16_t hq_out;

        if (resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {
            *sample(hle, opos++) = hq_out;
            pitch_accu += pitch;
            ipos       += (pitch_accu >> 16);
            pitch_accu &= 0xffff;
            --count;
            continue;
        }

        int32_t q0 = (int32_t)(((int64_t)2 * *sample(hle, ipos    ) * lut[0] + 0x8000) >> 16);
        int32_t q1 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 1) * lut[1] + 0x8000) >> 16);
        int32_t q2 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 2) * lut[2] + 0x8000) >> 16);
        int32_t q3 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 3) * lut[3] + 0x8000) >> 16);

        q0 = clamp_s16(q0);
        q1 = clamp_s16(q1);
        q2 = clamp_s16(q2);
        q3 = clamp_s16(q3);

        *sample(hle, opos++) = clamp_s16(clamp_s16(q0 + q1) + clamp_s16(q2 + q3));

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }

    alist_resample_save(hle, address, ipos, pitch_accu);
}

#ifdef ALIST_SIMD
/* Eight samples of RESAMPLE, all of them read before any is written: each from
 * four, every product clamped and then every sum */
static void resample_eight(struct hle_t* hle, uint16_t* ipos, uint32_t* pitch_accu,
        uint32_t pitch, uint16_t opos)
{
    uint64_t win[8], taps[8];
    uint16_t pos = *ipos;
    uint32_t accu = *pitch_accu;
    v16 q[4], out;
    unsigned k;

    for (k = 0; k < 8; ++k) {
        const unsigned at = pos & 0x7ff;

        /* the last of the four lowest, as the words have them */
        if (at < 0x7fa) {
            const uint8_t* const from = hle->alist_buffer + ((at & ~1u) << 1);
            uint32_t w[3];
            memcpy(w, from, sizeof(w));
            win[k] = (uint64_t)w[0] << 32 | w[1];
            if (at & 1)
                win[k] = win[k] << 16 | w[2] >> 16;
        }
        else {
            unsigned i;
            win[k] = 0;
            for (i = 0; i < 4; ++i)
                win[k] = win[k] << 16 | (uint16_t)*sample(hle, pos + i);
        }
        memcpy(&taps[k], RESAMPLE_LUT + ((accu & 0xfc00) >> 8), sizeof(taps[k]));
        accu += pitch;
        pos  += accu >> 16;
        accu &= 0xffff;
    }
    *ipos       = pos;
    *pitch_accu = accu;

    for (k = 0; k < 4; ++k)
        q[k] = v16_mulf(v16_load(win + 2*k), v16_reverse(v16_load(taps + 2*k)));
    out = v16_pairs(v16_pairs(q[0], q[1]), v16_pairs(q[2], q[3]));

    opos &= 0x7ff;
    if (!(opos & 1) && opos <= 0x7f8)
        v16_store(hle->alist_buffer + 2*opos, v16_swap(out));
    else {
        int16_t one[8];
        v16_store(one, out);
        for (k = 0; k < 8; ++k)
            *sample(hle, opos + k) = one[k];
    }
}
#endif

void alist_resample_audio(
        struct hle_t* hle,
        uint16_t slab,
        bool init,
        bool flag2,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    /* The plain audio (aspMain) microcode's RESAMPLE, modelled after
     * its disassembly.  It stages a 0x20 byte state block in the
     * shared slab: bytes 0x00..0x07 hold the four-sample
     * interpolation window at the final input position, 0x08..0x09
     * the pitch accumulator, 0x0a..0x0b the distance from the final
     * window back to the last 16-byte-aligned input address, and
     * 0x10..0x1f the 16 input bytes at that aligned address.  Bytes
     * 0x0c..0x0f are not written, so the save carries whatever the
     * previous slab occupant (normally ENVMIXER's state image) left
     * there -- Dark Rift reads the saved block back every frame and
     * drives the fight scenes' palette lighting from it, so the whole
     * block has to match the microcode byte for byte. */
    uint32_t pitch_accu;
    uint16_t in = dmemi;
    uint16_t ipos;
    uint16_t opos = dmemo >> 1;
    uint16_t residue;
    uint16_t aligned;
    unsigned i;
#ifdef ALIST_SIMD
    const bool simd = !ALIST_SIMD_OFF && !resample_hq_enabled();
#endif

    /* The microcode tests its remaining count after the first SQV, so a
     * zero count still produces one 16-byte block. */
    if (count == 0)
        count = 16;

    count >>= 1;

    if (init) {
        /* The init path only clears the samples and the pitch
         * accumulator; the rest of the slab keeps its residue. */
        for (i = 0; i < 5; ++i)
            *alist_s16(hle, (uint16_t)(slab + 2*i)) = 0;
    }
    else {
        /* the state DMA lands in the slab lane by lane; a byte memcpy
         * only agrees with it at addresses where the host byte-order
         * XOR cancels, which the final input position does not honour */
        for (i = 0; i < 0x10; ++i)
            *alist_s16(hle, (uint16_t)(slab + 2*i)) =
                (int16_t)*dram_u16(hle, address + 2*i);
    }

    if (flag2) {
        /* Restore the 16 input bytes saved at the last aligned
         * address to just before the input buffer, then back the
         * input pointer up to the position inside them where the
         * previous run's window ended. */
        uint16_t back = (uint16_t)*alist_s16(hle, slab + 0xa);
        for (i = 0; i < 8; ++i)
            *alist_s16(hle, (uint16_t)((dmemi - 16 + 2*i) & 0xffe)) =
                *alist_s16(hle, (uint16_t)(slab + 0x10 + 2*i));
        in -= back;
    }

    in -= 8;
    for (i = 0; i < 4; ++i)
        *alist_s16(hle, (uint16_t)((in + 2*i) & 0xffe)) =
            *alist_s16(hle, (uint16_t)(slab + 2*i));
    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);
    ipos = in >> 1;

    while (count != 0) {
        /* The microcode computes all taps of an eight-lane block before
         * the SQV that stores it, so an in-place slow-pitch resample must
         * not let a stored lane feed a later lane of the same block. */
        int16_t block[8];
        unsigned lane, batch = count < 8 ? count : 8;

#ifdef ALIST_SIMD
        if (simd && batch == 8) {
            resample_eight(hle, &ipos, &pitch_accu, pitch, opos);
            opos  += 8;
            count -= 8;
            continue;
        }
#endif

        for (lane = 0; lane < batch; ++lane) {
            const int16_t* lut = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);
            int16_t hq_out;
            int32_t q0, q1, q2, q3;

            if (resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {
                block[lane] = hq_out;
            }
            else {
                /* Identical arithmetic to alist_resample: per-tap vmulf
                 * with a tree of saturating vadds. */
                q0 = (int32_t)(((int64_t)2 * *sample(hle, ipos    ) * lut[0] + 0x8000) >> 16);
                q1 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 1) * lut[1] + 0x8000) >> 16);
                q2 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 2) * lut[2] + 0x8000) >> 16);
                q3 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 3) * lut[3] + 0x8000) >> 16);

                q0 = clamp_s16(q0);
                q1 = clamp_s16(q1);
                q2 = clamp_s16(q2);
                q3 = clamp_s16(q3);

                block[lane] = clamp_s16(clamp_s16(q0 + q1) + clamp_s16(q2 + q3));
            }

            pitch_accu += pitch;
            ipos += (pitch_accu >> 16);
            pitch_accu &= 0xffff;
            --count;
        }
        for (lane = 0; lane < batch; ++lane)
            *sample(hle, opos++) = block[lane];
    }

    for (i = 0; i < 4; ++i)
        *alist_s16(hle, (uint16_t)(slab + 2*i)) =
            *sample(hle, (uint16_t)(ipos + i));
    *alist_s16(hle, slab + 0x8) = (int16_t)pitch_accu;

    aligned = (ipos << 1) + 8;
    residue = (aligned - dmemi) & 0xf;
    aligned -= residue;
    *alist_s16(hle, slab + 0xa) =
        (residue != 0) ? (int16_t)(16 - residue) : 0;
    for (i = 0; i < 8; ++i)
        *alist_s16(hle, (uint16_t)(slab + 0x10 + 2*i)) =
            *alist_s16(hle, (uint16_t)((aligned + 2*i) & 0xffe));

    for (i = 0; i < 0x10; ++i)
        *dram_u16(hle, address + 2*i) =
            (uint16_t)*alist_s16(hle, (uint16_t)(slab + 2*i));
}


void alist_resample_nead(
        struct hle_t* hle,
        uint16_t slab,
        unsigned flags,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    /* The sequenced-audio (nead) microcodes carry the same resample as
     * aspMain with the state slab at 0xfb0 and one extra restore mode:
     * flag bit 2 restores the previous window as duplicated sample
     * pairs eight bytes further back (the resample-with-doubling
     * continuation).  The whole 0x20-byte slab image round-trips
     * through RDRAM like the aspMain one, lane by lane. */
    uint32_t pitch_accu;
    uint16_t in = dmemi;
    uint16_t ipos;
    uint16_t opos = dmemo >> 1;
    unsigned i;

    count >>= 1;

    if (flags & 0x1) {
        for (i = 0; i < 5; ++i)
            *alist_s16(hle, (uint16_t)(slab + 2*i)) = 0;
    }
    else {
        for (i = 0; i < 0x10; ++i)
            *alist_s16(hle, (uint16_t)(slab + 2*i)) =
                (int16_t)*dram_u16(hle, address + 2*i);
    }

    if (flags & 0x2) {
        in -= 4;
        *alist_s16(hle, (uint16_t)(in & 0xffe)) =
            *alist_s16(hle, slab);
        *alist_s16(hle, (uint16_t)((in + 2) & 0xffe)) =
            *alist_s16(hle, slab + 4);
        ipos = in >> 1;
        goto resample;
    }
    if (flags & 0x4) {
        in -= 16;
        for (i = 0; i < 4; ++i) {
            *alist_s16(hle, (uint16_t)((in + 4*i) & 0xffe)) =
                *alist_s16(hle, (uint16_t)(slab + 2*i));
            *alist_s16(hle, (uint16_t)((in + 4*i + 2) & 0xffe)) =
                *alist_s16(hle, (uint16_t)(slab + 2*i));
        }
    }
    else {
        in -= 8;
        for (i = 0; i < 4; ++i)
            *alist_s16(hle, (uint16_t)((in + 2*i) & 0xffe)) =
                *alist_s16(hle, (uint16_t)(slab + 2*i));
    }
    ipos = in >> 1;

resample:
    pitch_accu = (uint16_t)*alist_s16(hle, slab + 0x8);

    while (count != 0) {
        const int16_t* lut = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);
        int16_t hq_out;

        if (resample_hq_sample(hle, ipos, pitch, pitch_accu, &hq_out)) {
            *sample(hle, opos++) = hq_out;
            pitch_accu += pitch;
            ipos       += (pitch_accu >> 16);
            pitch_accu &= 0xffff;
            --count;
            continue;
        }

        int32_t q0 = (int32_t)(((int64_t)2 * *sample(hle, ipos    ) * lut[0] + 0x8000) >> 16);
        int32_t q1 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 1) * lut[1] + 0x8000) >> 16);
        int32_t q2 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 2) * lut[2] + 0x8000) >> 16);
        int32_t q3 = (int32_t)(((int64_t)2 * *sample(hle, ipos + 3) * lut[3] + 0x8000) >> 16);

        q0 = clamp_s16(q0);
        q1 = clamp_s16(q1);
        q2 = clamp_s16(q2);
        q3 = clamp_s16(q3);

        *sample(hle, opos++) = clamp_s16(clamp_s16(q0 + q1) + clamp_s16(q2 + q3));

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }

    /* the save updates only the window and the pitch accumulator in
     * the slab; the DMA still writes 0x20 bytes, so 0x0a..0x1f carry
     * whatever the previous slab occupant left there */
    for (i = 0; i < 4; ++i)
        *alist_s16(hle, (uint16_t)(slab + 2*i)) =
            *sample(hle, (uint16_t)(ipos + i));
    *alist_s16(hle, slab + 0x8) = (int16_t)pitch_accu;

    for (i = 0; i < 0x10; ++i)
        *dram_u16(hle, address + 2*i) =
            (uint16_t)*alist_s16(hle, (uint16_t)(slab + 2*i));
}

void alist_resample_naudio(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    /* The naudio resample is transposition-vectorized: each iteration
     * gathers the four-tap windows for eight outputs, computes the
     * per-tap vmulf products and the saturating pair-tree, and only
     * then stores the eight samples.  With the output overlapping the
     * input (which the fixed-buffer layout makes routine), the batch
     * granularity is observable: every window read within a batch sees
     * the buffer as it was before the batch's stores.  State is the
     * ten-byte window+accumulator block; the four-sample window is
     * restored to the eight bytes below the input buffer. */
    /* the state DMA moves 0x10 bytes both ways: the ten-byte
     * window+accumulator block plus six bytes of the argument latch,
     * which only these transfers touch */
    uint8_t* scratch = hle->alist_naudio.state_scratch;
    uint32_t pitch_accu;
    uint16_t ipos;
    uint16_t opos = dmemo >> 1;
    unsigned i, b;
#ifdef ALIST_SIMD
    const bool simd = !ALIST_SIMD_OFF && !resample_hq_enabled();
#endif

    ipos = (dmemi >> 1) - 4;

    if (init)
        alist_resample_reset(hle, ipos, &pitch_accu);
    else {
        alist_resample_load(hle, address, ipos, &pitch_accu);
        /* the state DMA lands in the shared scratch: mirror all 0x10
         * bytes so later transfers spill what a real RSP would */
        for (i = 0; i < 0x10; ++i)
            scratch[i] = hle->dram[(address + i) ^ S8];
    }

    count >>= 1;

    while (count != 0) {
        int16_t win[8][4];
        uint16_t p[8];
        uint32_t accu[8];
        uint16_t ipos_b[8];
        uint32_t accu_snap = pitch_accu;
        uint16_t ipos_snap = ipos;
        unsigned n = (count < 8) ? count : 8;

#ifdef ALIST_SIMD
        if (simd && n == 8) {
            resample_eight(hle, &ipos, &pitch_accu, pitch, opos);
            opos  += 8;
            count -= 8;
            continue;
        }
#endif

        for (b = 0; b < n; ++b) {
            p[b]      = (uint16_t)((pitch_accu & 0xfc00) >> 8);
            accu[b]   = pitch_accu;
            ipos_b[b] = ipos;
            for (i = 0; i < 4; ++i)
                win[b][i] = *sample(hle, (uint16_t)(ipos + i));
            pitch_accu += pitch;
            ipos += (pitch_accu >> 16);
            pitch_accu &= 0xffff;
        }
        (void)accu_snap; (void)ipos_snap;

        for (b = 0; b < n; ++b) {
            const int16_t* lut = RESAMPLE_LUT + p[b];
            int16_t hq_out;
            int32_t q0;

            /* The batch gathers before it stores, so a wide window has to
             * be read here too - reading it in this loop would see the
             * stores this batch has already made. */
            if (resample_hq_sample(hle, ipos_b[b], pitch, accu[b], &hq_out)) {
                *sample(hle, opos++) = hq_out;
                continue;
            }

            q0 = (int32_t)(((int64_t)2 * win[b][0] * lut[0] + 0x8000) >> 16);
            int32_t q1 = (int32_t)(((int64_t)2 * win[b][1] * lut[1] + 0x8000) >> 16);
            int32_t q2 = (int32_t)(((int64_t)2 * win[b][2] * lut[2] + 0x8000) >> 16);
            int32_t q3 = (int32_t)(((int64_t)2 * win[b][3] * lut[3] + 0x8000) >> 16);

            q0 = clamp_s16(q0);
            q1 = clamp_s16(q1);
            q2 = clamp_s16(q2);
            q3 = clamp_s16(q3);

            *sample(hle, opos++) = clamp_s16(clamp_s16(q0 + q1) + clamp_s16(q2 + q3));
        }
        count -= n;
    }

    alist_resample_save(hle, address, ipos, pitch_accu);
    /* the six bytes past the ten-byte state are the scratch residue */
    for (i = 0; i < 6; ++i)
        hle->dram[(address + 0xa + i) ^ S8] = scratch[0xa + i];
    /* and the outgoing transfer restages the whole block */
    for (i = 0; i < 0xa; ++i)
        scratch[i] = hle->dram[(address + i) ^ S8];
}

void alist_resample_zoh(
        struct hle_t* hle,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,
        uint32_t pitch_accu)
{
    /* The microcode walks a byte-address 16.16 accumulator seeded
     * (dmemi << 16) | accu, stepping by pitch (the command's w1 << 2)
     * per output sample and even-masking each fetch address; the loop
     * emits four samples per iteration and tests its byte counter
     * after, so the extent rounds up to 8. */
    uint32_t pos = ((uint32_t)dmemi << 16) | (pitch_accu & 0xffff);
    uint16_t opos = dmemo >> 1;

    count = (uint16_t)((count + 7) & ~7);
    count >>= 1;

    while(count != 0) {
        int16_t hq_out;

        /* pos is a 16.16 byte address, so pos >> 1 is the same fixed point
         * in samples: the whole part indexes the sample and the low half
         * is the phase between it and the next. */
        if (resample_hq_sample(hle, (unsigned)(pos >> 17), pitch >> 1,
                               (pos >> 1) & 0xffff, &hq_out))
            *sample(hle, opos++) = hq_out;
        else
            *sample(hle, opos++) =
                *(int16_t*)(hle->alist_buffer + ((((pos >> 16) & 0xffe) ^ S16) & 0xfff));

        pos += pitch;
        --count;
    }
}

typedef unsigned int (*adpcm_predict_frame_t)(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale);

static unsigned int adpcm_predict_frame_4bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int i;
    unsigned int rshift = (scale < 12) ? 12 - scale : 0;

    for(i = 0; i < 8; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);
    }

    return 8;
}

static unsigned int adpcm_predict_frame_2bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int i;
    unsigned int rshift = (scale < 14) ? 14 - scale : 0;

    for(i = 0; i < 4; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xc0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x30, 10, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0c, 12, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x03, 14, rshift);
    }

    return 4;
}

void alist_adpcm(
        struct hle_t* hle,
        bool init,
        bool loop,
        bool two_bit_per_sample,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        const int16_t* codebook,
        uint32_t loop_address,
        uint32_t last_frame_address)
{
    int16_t last_frame[16];
    size_t i;

    adpcm_predict_frame_t predict_frame = (two_bit_per_sample)
        ? adpcm_predict_frame_2bits
        : adpcm_predict_frame_4bits;

    assert((count & 0x1f) == 0);

    if (init)
        memset(last_frame, 0, 16*sizeof(last_frame[0]));
    else
        dram_load_u16(hle, (uint16_t*)last_frame, (loop) ? loop_address : last_frame_address, 16);

    for(i = 0; i < 16; ++i, dmemo += 2)
        *alist_s16(hle, dmemo) = last_frame[i];

    while (count != 0) {
        int16_t frame[16];
        uint8_t code = *alist_u8(hle, dmemi++);
        unsigned char scale = (code & 0xf0) >> 4;
        const int16_t* const cb_entry = codebook + ((code & 0xf) << 4);

        dmemi += predict_frame(hle, frame, dmemi, scale);

        adpcm_compute_residuals(last_frame    , frame    , cb_entry, last_frame + 14, 8);
        adpcm_compute_residuals(last_frame + 8, frame + 8, cb_entry, last_frame + 6 , 8);

        for(i = 0; i < 16; ++i, dmemo += 2)
            *alist_s16(hle, dmemo) = last_frame[i];

        count -= 32;
    }

    dram_store_u16(hle, (uint16_t*)last_frame, last_frame_address, 16);
}


/* Bit-exact implementation of the aspMain S8DEC command (opcode 0x17,
 * A_S8DEC, issued by the OoT/MM-era audio driver for CODEC_S8
 * samples), derived from the Zelda MM aspMain disassembly and
 * validated against cxd4 with synthetic probe alists. The command
 * takes its in/out/count from the previous SETBUFF and decodes 8-bit
 * samples to 16-bit (s8 << 8, no rounding or gain). The first 32
 * bytes of the output buffer act as a state header, mirroring ADPCM:
 * zeroed when flags bit 0 (init) is set, otherwise DMAed in from the
 * state address (or from the SETLOOP address when flags bit 1 is
 * set). Decoding starts after the header, processing ceil(count/0x20)
 * output blocks, and the last 32 output bytes (the header itself when
 * count is zero) are stored back to the state address. */
void alist_s8dec(struct hle_t* hle, bool init, bool loop, uint16_t dmemi, uint16_t dmemo, uint16_t count, uint32_t loop_address, uint32_t address)
{
    unsigned int i;
    int32_t remaining;

    for (i = 0; i < 0x20; i += 2)
        *alist_s16(hle, dmemo + (uint16_t)i) = 0;

    if (!init) {
        uint32_t src = loop ? loop_address : address;
        for (i = 0; i < 0x20; i += 2)
            *alist_s16(hle, dmemo + (uint16_t)i) = *dram_u16(hle, src + i);
    }

    dmemo += 0x20;

    remaining = (int32_t)count;
    if (remaining != 0) {
        do {
            for (i = 0; i < 0x10; ++i) {
                int8_t b = (int8_t)*alist_u8(hle, dmemi + (uint16_t)i);
                *alist_s16(hle, dmemo + (uint16_t)(i << 1)) = (int16_t)(b * 256);
            }
            dmemi += 0x10;
            dmemo += 0x20;
            remaining -= 0x20;
        } while (remaining > 0);
    }

    for (i = 0; i < 0x20; i += 2)
        *dram_u16(hle, address + i) = (uint16_t)*alist_s16(hle, dmemo - 0x20 + (uint16_t)i);
}

/* Bit-exact reimplementation of the aspMain MIXER command (opcode 0x0c),
 * validated against cxd4. Each lane computes
 *   out = clamp_s16((0x8000 + 2*dst*0x7fff + 2*src*gain) >> 16)
 * (vmulf dst by the 0x7fff constant, vmacf src by gain), i.e. the
 * destination term decays by 1/32768 and the result is rounded, unlike
 * the legacy dst + ((src*gain) >> 15). Processing follows the ucode's
 * software-pipelined 0x20-byte block schedule: the next source block is
 * fetched before the current results are stored and the next
 * destination block is fetched between the two result stores. This
 * ordering is observable when source and destination overlap, which
 * games rely on for delay-style mixes. At least one block is always
 * processed and trailing prefetches can read past the surface; both
 * match the microcode. */
void alist_mix_nead(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    int16_t d0[8], d1[8], s0[8], s1[8], r0[8], r1[8];
    int32_t remaining = (int32_t)count;
    unsigned int i;

    for (i = 0; i < 8; ++i) {
        d0[i] = *alist_s16(hle, dmemo + (uint16_t)(i << 1));
        s0[i] = *alist_s16(hle, dmemi + (uint16_t)(i << 1));
        d1[i] = *alist_s16(hle, dmemo + 0x10 + (uint16_t)(i << 1));
        s1[i] = *alist_s16(hle, dmemi + 0x10 + (uint16_t)(i << 1));
    }

    do {
        for (i = 0; i < 8; ++i) {
            int64_t acc;
            acc = 0x8000 + 2 * (int64_t)((int32_t)d0[i] * 0x7fff)
                         + 2 * (int64_t)((int32_t)s0[i] * (int32_t)gain);
            r0[i] = clamp_s16((int_fast32_t)(acc >> 16));
            acc = 0x8000 + 2 * (int64_t)((int32_t)d1[i] * 0x7fff)
                         + 2 * (int64_t)((int32_t)s1[i] * (int32_t)gain);
            r1[i] = clamp_s16((int_fast32_t)(acc >> 16));
        }

        remaining -= 0x20;
        dmemi += 0x20;

        for (i = 0; i < 8; ++i)
            s0[i] = *alist_s16(hle, dmemi + (uint16_t)(i << 1));
        for (i = 0; i < 8; ++i)
            *alist_s16(hle, dmemo + (uint16_t)(i << 1)) = r0[i];
        for (i = 0; i < 8; ++i)
            d0[i] = *alist_s16(hle, dmemo + 0x20 + (uint16_t)(i << 1));
        for (i = 0; i < 8; ++i)
            *alist_s16(hle, dmemo + 0x10 + (uint16_t)(i << 1)) = r1[i];
        for (i = 0; i < 8; ++i)
            s1[i] = *alist_s16(hle, dmemi + 0x10 + (uint16_t)(i << 1));

        dmemo += 0x20;

        for (i = 0; i < 8; ++i)
            d1[i] = *alist_s16(hle, dmemo + 0x10 + (uint16_t)(i << 1));
    } while (remaining > 0);
}

/* Bit-exact reimplementation of the aspMain FILTER command (opcode 0x07),
 * derived from the F3DZEX-era audio microcode (Zelda MM aspMain) and
 * validated word-for-word against cxd4. The previous implementation
 * descended from ancient plugin folklore and had five behavioral
 * divergences, including a write-back that corrupted the caller's
 * coefficient table in RDRAM. See FILTER() in alist_nead.c for the
 * setup/run command split.
 *
 * Semantics (run, flags 0/1):
 *   state in DRAM at `address`: 8 previous input samples (+0x00) and the
 *   previous working table (+0x10). flags==1 (init) uses zeros instead of
 *   loading the state. The working table is the rounded average of the
 *   16-byte table snapshot taken at setup time and the previous working
 *   table (vmacf with a 0x4000 scalar: acc = 0x8000 + (a + b) << 15).
 *   Each output is an 8-tap FIR over the window of the last 15 samples:
 *     out[n] = clamp_s16((0x8000 + 2 * sum_k t[k] * s[n + 7 - k]) >> 16)
 *   with s = [prev[1..7], cur[0..7]], processed in-place on the DMEM
 *   buffer in 16-byte blocks (at least one block, count rounded up).
 *   Afterwards the last raw input block and the working table are stored
 *   back to DRAM at `address` (32 bytes). The setup-address table is
 *   never written. */
void alist_filter(
        struct hle_t* hle,
        bool init,
        uint16_t dmem,
        uint16_t count,
        uint32_t address,
        const int16_t* table,
        bool average,
        uint16_t slab)
{
    int16_t state_samples[8];
    int16_t state_table[8];
    int16_t t[8];
    int16_t win[15];
    int16_t cur[8];
    int16_t out[8];
    unsigned int i;
    int32_t remaining;

    if (init) {
        memset(state_samples, 0, sizeof(state_samples));
        memset(state_table,   0, sizeof(state_table));
    }
    else {
        dram_load_u16(hle, (uint16_t*)state_samples, address,        8);
        dram_load_u16(hle, (uint16_t*)state_table,   address + 0x10, 8);
    }

    for (i = 0; i < 8; ++i)
        t[i] = average
            ? (int16_t)(((int32_t)table[i] + (int32_t)state_table[i] + 1) >> 1)
            : table[i];

    for (i = 0; i < 7; ++i)
        win[i] = state_samples[i + 1];

    remaining = (int32_t)count;
    do {
        for (i = 0; i < 8; ++i) {
            cur[i] = *alist_s16(hle, dmem + (uint16_t)(i << 1));
            win[7 + i] = cur[i];
        }

        for (i = 0; i < 8; ++i) {
            int64_t acc = 0x8000;
            unsigned int k;
            for (k = 0; k < 8; ++k)
                acc += 2 * (int64_t)((int32_t)t[k] * (int32_t)win[i + 7 - k]);
            acc >>= 16;
            if (acc >  32767) acc =  32767;
            if (acc < -32768) acc = -32768;
            out[i] = (int16_t)acc;
        }

        for (i = 0; i < 8; ++i)
            *alist_s16(hle, dmem + (uint16_t)(i << 1)) = out[i];
        dmem += 16;
        remaining -= 16;

        for (i = 0; i < 7; ++i)
            win[i] = cur[i + 1];
    } while (remaining > 0);

    dram_store_u16(hle, (uint16_t*)cur, address,        8);
    if (average)
        dram_store_u16(hle, (uint16_t*)t,   address + 0x10, 8);

    /* The handler stages this 32-byte state block through the shared
     * DMEM slab, so it stays there after the command returns.  The
     * resampler's state transfer moves 0x20 bytes out of the same slab
     * but owns only the first ten, so an init resample - which clears
     * just those ten - spills the tail of whatever this command left.
     * Mirror the block so the slab shadow carries it. */
    if (slab != 0) {
        unsigned k;
        for (k = 0; k < 8; ++k)
            *alist_s16(hle, (uint16_t)(slab + 2*k)) = cur[k];
        for (k = 0; k < 8; ++k)
            *alist_s16(hle, (uint16_t)(slab + 0x10 + 2*k)) =
                average ? t[k] : state_table[k];
    }
}

void alist_polef(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint16_t gain,
        int16_t* table,
        uint32_t address)
{
    /* dmemo is an alist-supplied offset and the walk advances 16 bytes a
     * block, so it can leave the buffer; index through a wrapping accessor
     * as DMEM does. */
    uint16_t dofs = dmemo;
#define PF(i) (*(int16_t*)(hle->alist_buffer + ((dofs + 2*(i)) & 0xffe)))

    const int16_t* const h1 = table;
          int16_t* const h2 = table + 8;

    unsigned i;
    int16_t l1, l2;
    /* Opt-in: the same two state samples carried at the accumulator's
     * own precision instead of the 16 bits the output is narrowed to.
     * hq_w[] holds the pre-clamp value of each of a block's eight
     * outputs so the two the next block feeds back can be taken from
     * there. */
    const int hq   = resample_hq_enabled();
    int64_t   hq_l1 = 0, hq_l2 = 0;
    int64_t   hq_w[8];
    int16_t h2_before[8];

    count = align(count, 16);

    if (init) {
        l1 = 0;
        l2 = 0;
    }
    else {
        l1 = *dram_u16(hle, address + 4);
        l2 = *dram_u16(hle, address + 6);
        /* only the narrowed state survives in DRAM, so a resumed filter
         * starts from it and regains the extra bits as it runs */
        hq_l1 = (int64_t)l1 * 16384;
        hq_l2 = (int64_t)l2 * 16384;
    }

    for(i = 0; i < 8; ++i) {
        /* the microcode moves gain << 2 into a vector lane with mtc2,
         * which keeps only the low 16 bits, and rescales h2 with vmudm
         * against that as an unsigned multiplier: for gain >= 0x4000
         * the multiplier wraps, and the write-back is the raw
         * accumulator mid, truncated - not a widened product */
        uint16_t mult = (uint16_t)(gain << 2);
        h2_before[i] = h2[i];
        h2[i] = (int16_t)(((int64_t)h2[i] * mult) >> 16);
    }

    do
    {
        int16_t frame[8];

        for(i = 0; i < 8; ++i, dmemi += 2)
            frame[i] = *alist_s16(hle, dmemi);

        for(i = 0; i < 8; ++i) {
            /* The microcode accumulates every term -- the gained input,
             * the two recursive taps and the staircase dot product --
             * in the RSP's 48-bit accumulator and only saturates the
             * final >> 14 read-out. Up to eleven full-scale 32-bit
             * products go in, which overflows a 32-bit sum: the first
             * loud passage through the filter wraps instead of
             * saturating and the output picks up broadband error
             * against the LLE RSP. */
            unsigned j;
            /* vmadh multiplies the input by the gain lane as a signed
             * 16-bit value: gains at or above 0x8000 are negative */
            int64_t accu = (int64_t)frame[i] * (int16_t)gain;
            int32_t narrowed;
            if (hq)
            {
                /* the carried state is already scaled by 1<<14, so the
                 * products come back down by the same amount */
                accu += ((int64_t)h1[i] * hq_l1 + (int64_t)h2_before[i] * hq_l2) >> 14;
            }
            else
                accu += (int64_t)h1[i] * l1 + (int64_t)h2_before[i] * l2;
            for(j = 0; j < i; ++j)
                accu += (int64_t)h2[j] * frame[i - 1 - j];
            /* the vmadh chain holds the sum at bit 16 of the 48-bit
             * accumulator, so the vsar pair recovers it reduced modulo
             * 2^32 before the saturating *4 read-out - the same
             * reduction the ADPCM read-out was given */
            narrowed = (int32_t)(uint32_t)((uint64_t)accu & 0xffffffffu);
            hq_w[i] = accu;
            PF(i^S) = clamp_s16(narrowed >> 14);
        }

        l1 = PF(6^S);
        l2 = PF(7^S);

        /* Feeding the clamped output back is what the microcode does and
         * what the hardware's registers hold, but it costs the recursion
         * the bits below the output's LSB every block - and if a loud
         * passage ever saturates, the state the filter carries forward is
         * the saturated value rather than the one the filter computed.
         * Carry the pre-clamp value instead. */
        hq_l1 = hq_w[6];
        hq_l2 = hq_w[7];

        dofs += 16;
        count -= 16;
    } while (count != 0);

    {   /* the last four samples written, i.e. eight bytes back from the
         * cursor, through the same wrap */
        uint16_t back = (uint16_t)(dofs - 8);
        uint32_t tail[2];
        tail[0] = *(uint32_t*)(hle->alist_buffer + ((back    ) & 0xffc));
        tail[1] = *(uint32_t*)(hle->alist_buffer + ((back + 4) & 0xffc));
        dram_store_u32(hle, tail, address, 2);
    }
#undef PF
}

void alist_iirf(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        int16_t* table,
        uint32_t address)
{
    int16_t *dst = (int16_t*)(hle->alist_buffer + dmemo);
    int32_t i, prev;
    int16_t frame[8];
    int16_t ibuf[4];
    uint16_t index = 7;


    count = align(count, 16);

    if(init)
    {
        for(i = 0; i < 8; ++i)
            frame[i] = 0;
        ibuf[1] = 0;
        ibuf[2] = 0;
    }
    else
    {
        frame[6] = *dram_u16(hle, address + 4);
        frame[7] = *dram_u16(hle, address + 6);
        ibuf[1] = (int16_t)*dram_u16(hle, address + 8);
        ibuf[2] = (int16_t)*dram_u16(hle, address + 10);
    }

    prev = vmulf(table[9], frame[6]) * 2;
    do
    {
        for(i = 0; i < 8; ++i)
        {
            int32_t accu;
            ibuf[index&3] = *alist_s16(hle, dmemi);

            accu = prev + vmulf(table[0], ibuf[index&3]) + vmulf(table[1], ibuf[(index-1)&3]) + vmulf(table[0], ibuf[(index-2)&3]);
            accu += vmulf(table[8], frame[index]) * 2;
            prev = vmulf(table[9], frame[index]) * 2;
            dst[i^S] = frame[i] = accu;

            index=(index+1)&7;
            dmemi += 2;
        }
        dst += 8;
        count -= 0x10;
    } while (count > 0);

    dram_store_u16(hle, (uint16_t*)&frame[6], address + 4, 2);
    dram_store_u16(hle, (uint16_t*)&ibuf[(index-2)&3], address+8, 1);
    dram_store_u16(hle, (uint16_t*)&ibuf[(index-1)&3], address+10, 1);
}

/* Perform a clamped gain, then attenuate it back by an amount */
void alist_overload(struct hle_t* hle, uint16_t dmem, int16_t count, int16_t gain, uint16_t attenuation)
{
    int16_t accu;
    int16_t * sample = (int16_t*)(hle->alist_buffer + dmem);

    /* count arrives in bytes */
    count >>= 1;

    while (count != 0)
    {
        accu = clamp_s16(*sample * gain);
        *sample = (accu * attenuation) >> 16;
        sample++;
        count --;
    }
}

/* OoT aspMain command 0x03 ("AudioSynth_UnkCmd3" in the OoT
 * decompilation, emitted after the final resample for samples with
 * bookOffset == 2). Processes 32-byte chunks: within each chunk the
 * first 8 samples A (signed) and the next 8 samples B (reinterpreted
 * unsigned) are multiplied pairwise by a vmudn/vmadn pair, giving
 * out[0..7]  = sat(acc = 2*B*A)  (RSP unsigned-low clamp on the 48-bit
 *                                 accumulator: hi > 0x7fff -> 0xffff,
 *                                 hi < -0x8000 -> 0x0000, else acc lo)
 * out[8..15] = lo16(B*A)         (single mul: hi is always within
 *                                 [-0x8000,0x7fff], so never clamped).
 * The ucode loop is do-while on (count -= 0x20) > 0, so count <= 0x20
 * (including 0) still processes exactly one chunk. */
void alist_unkcmd3(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    int32_t n = (int32_t)count;

    do
    {
        unsigned i;
        int32_t  a[8];
        uint32_t b[8];

        for (i = 0; i < 8; ++i)
        {
            a[i] = *alist_s16(hle, (uint16_t)(dmemi + (i << 1)));
            b[i] = (uint16_t)*alist_s16(hle, (uint16_t)(dmemi + 0x10 + (i << 1)));
        }

        for (i = 0; i < 8; ++i)
        {
            int64_t acc = (int64_t)b[i] * (int64_t)a[i];
            int32_t hi;

            *alist_s16(hle, (uint16_t)(dmemo + 0x10 + (i << 1))) = (int16_t)(acc & 0xffff);

            acc += (int64_t)b[i] * (int64_t)a[i];
            hi = (int32_t)(acc >> 16);
            *alist_s16(hle, (uint16_t)(dmemo + (i << 1))) =
                (hi > 32767) ? (int16_t)0xffff :
                (hi < -32768) ? (int16_t)0x0000 : (int16_t)(acc & 0xffff);
        }
        dmemi += 0x20;
        dmemo += 0x20;
        n -= 0x20;
    } while (n > 0);
}

/* ---- NEAD commands recovered from the cartridge microcode ------------- */

static uint8_t nead_get8(struct hle_t* hle, uint32_t at)
{
    return *alist_u8(hle, (uint16_t)(at & 0xfff));
}

static void nead_put8(struct hle_t* hle, uint32_t at, uint8_t value)
{
    *alist_u8(hle, (uint16_t)(at & 0xfff)) = value;
}

static int16_t nead_get16(struct hle_t* hle, uint32_t at)
{
    return (int16_t)(((uint16_t)nead_get8(hle, at) << 8) | nead_get8(hle, at + 1));
}

static void nead_put16(struct hle_t* hle, uint32_t at, uint16_t value)
{
    nead_put8(hle, at, (uint8_t)(value >> 8));
    nead_put8(hle, at + 1, (uint8_t)value);
}

/* Star Fox 64 opcode 0x19, Majora's Mask and Pokemon Stadium 2 opcode
 * 0x00: the 32 coefficients are latched once, then every 64-byte block
 * takes four vectors of signed products, each saturated (vmudh). All
 * four input vectors are read before any result is stored. */
void alist_nead_multiply(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    uint32_t at = w2 >> 16;
    uint32_t table = (w2 & 0xffff) + ((w1 >> 16) & 0xff);
    int32_t count = (int32_t)(w1 & 0xffff);
    int16_t coef[32], smp[32];
    unsigned i;

    for (i = 0; i < 32; ++i)
        coef[i] = nead_get16(hle, table + 2 * i);
    do
    {
        for (i = 0; i < 32; ++i)
            smp[i] = nead_get16(hle, at + 2 * i);
        for (i = 0; i < 32; ++i)
        {
            int32_t p = (int32_t)smp[i] * coef[i];
            nead_put16(hle, at + 2 * i,
                       (uint16_t)(p > 32767 ? 32767 : p < -32768 ? -32768 : p));
        }
        at += 64;
        count -= 64;
    } while (count > 0);
}

/* Animal Forest's index reduction subtracts while the value stays
 * strictly positive, so an exact multiple keeps the divisor. */
static uint32_t nead_indexed_address(struct hle_t* hle, uint32_t *indices,
                                     uint32_t base, uint32_t period)
{
    uint32_t value = (uint16_t)nead_get16(hle, *indices) & 0x7fff;
    unsigned bit;
    *indices += 2;
    for (bit = 0; bit < 8; ++bit)
    {
        if (period && value)
            value = ((value - 1) % period) + 1;
        period >>= 1;
    }
    return base + value * 2;
}

/* Animal Forest opcode 0x00: adds indexed sample pairs in place with
 * 16-bit wrap, then exchanges paired 8-byte windows. The index list
 * shares the sample buffer, so each pair resolves against the buffer as
 * it stands. */
void alist_nead_indexed(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    uint32_t base = w2 & 0xffff, indices = base;
    uint32_t period = (w1 >> 16) & 0xff, count = w1 & 0xffff;
    uint32_t swaps = w2 >> 16;

    while (count--)
    {
        uint32_t first = nead_indexed_address(hle, &indices, base, period << 7);
        uint32_t second = nead_indexed_address(hle, &indices, base, period << 7);
        uint16_t sum = (uint16_t)((uint16_t)nead_get16(hle, first)
                                  + (uint16_t)nead_get16(hle, second));
        nead_put16(hle, first, sum);
        nead_put16(hle, second, sum);
    }
    period -= 8;
    while (swaps--)
    {
        uint32_t first = nead_indexed_address(hle, &indices, base, period << 7);
        uint32_t second = nead_indexed_address(hle, &indices, base, period << 7);
        uint8_t a[8], b[8];
        unsigned i;
        for (i = 0; i < 8; ++i)
        {
            a[i] = nead_get8(hle, first + i);
            b[i] = nead_get8(hle, second + i);
        }
        for (i = 0; i < 8; ++i)
            nead_put8(hle, second + i, a[i]);
        for (i = 0; i < 8; ++i)
            nead_put8(hle, first + i, b[i]);
    }
}

/* n source bytes as signed 8-bit samples in the high byte of each lane */
static void nead_s8_load(struct hle_t* hle, uint32_t at, uint8_t *lanes, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; ++i)
    {
        lanes[2 * i] = nead_get8(hle, at + i);
        lanes[2 * i + 1] = 0;
    }
}

/* SQV: an unaligned store fills only the rest of its 16-byte row */
static void nead_s8_store(struct hle_t* hle, uint32_t at, const uint8_t *row)
{
    unsigned i, bytes = 16 - (at & 15);
    for (i = 0; i < bytes; ++i)
        nead_put8(hle, at + i, row[i]);
}

static void nead_s8_dma(struct hle_t* hle, uint32_t dmem, uint32_t address, int write)
{
    uint32_t da = dmem & 0xff8, ra = address & 0xfffff8;
    unsigned i;
    for (i = 0; i < 32; ++i)
    {
        uint8_t *d = alist_u8(hle, (uint16_t)((da + i) & 0xfff));
        uint8_t *r = dram_u8(hle, ra + i);
        if (write)
            *r = *d;
        else
            *d = *r;
    }
}

/* The NEAD signed 8-bit decoder of the builds alist_s8dec does not
 * cover: the 32-byte state row is cleared, loaded unless w1 bit 16 says
 * the stream starts fresh (from the loop address when bit 17 is set),
 * the samples are expanded behind it and the last row is saved. The
 * pipelined builds prefetch the next sixteen source bytes before each
 * store, which shows when input and output overlap. */
void alist_nead_s8(struct hle_t* hle, uint32_t w1, uint32_t w2,
                   uint16_t input_dmem, uint16_t output_dmem, uint16_t count,
                   uint32_t loop, int pipelined)
{
    uint32_t input = input_dmem, output = output_dmem;
    uint32_t address = w2 & 0xffffff;
    int32_t remaining = count;
    uint8_t cur[32], next[32];

    memset(cur, 0, sizeof(cur));
    nead_s8_store(hle, output, cur);
    nead_s8_store(hle, output + 16, cur + 16);
    if (!(w1 & 0x10000))
        nead_s8_dma(hle, output, (w1 & 0x20000) ? loop : address, 0);
    output += 32;
    if (remaining && !pipelined)
    {
        do
        {
            nead_s8_load(hle, input, cur, 16);
            nead_s8_store(hle, output, cur);
            nead_s8_store(hle, output + 16, cur + 16);
            input += 16;
            output += 32;
            remaining -= 32;
        } while (remaining > 0);
    }
    else if (remaining)
    {
        nead_s8_load(hle, input, cur, 16);
        input += 16;
        for (;;)
        {
            remaining -= 32;
            nead_s8_load(hle, input, next, 8);
            nead_s8_store(hle, output, cur);
            nead_s8_load(hle, input + 8, next + 16, 8);
            nead_s8_store(hle, output + 16, cur + 16);
            output += 32;
            if (remaining <= 0)
                break;
            remaining -= 32;
            nead_s8_load(hle, input + 16, cur, 8);
            nead_s8_store(hle, output, next);
            nead_s8_load(hle, input + 24, cur + 16, 8);
            nead_s8_store(hle, output + 16, next + 16);
            output += 32;
            input += 32;
            if (remaining <= 0)
                break;
        }
    }
    nead_s8_dma(hle, output - 32, address, 1);
}

/* The envelope mixer's accumulator and flags */
void alist_state(RdpEmitState* st)
{
    ST_LONG(st, ev_acc);
    ST_BYTES(st, ev_ne);
    ST_BYTES(st, ev_co);
    ST_BYTES(st, ev_comp);
    ST_BYTES(st, ev_clip);
    ST_BYTES(st, ev_vce);
}
