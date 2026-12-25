/******************************************************************************\
* Project:  MSP Simulation Layer for Vector Unit Computational Adds            *
* Authors:  Iconoclast                                                         *
* Release:  2016.03.23                                                         *
* License:  CC0 Public Domain Dedication                                       *
*                                                                              *
* To the extent possible under law, the author(s) have dedicated all copyright *
* and related and neighboring rights to this software to the public domain     *
* worldwide. This software is distributed without any warranty.                *
*                                                                              *
* You should have received a copy of the CC0 Public Domain Dedication along    *
* with this software.                                                          *
* If not, see <http://creativecommons.org/publicdomain/zero/1.0/>.             *
\******************************************************************************/

#include "add.h"

#ifndef ARCH_MIN_SSE2
static INLINE void SIGNED_CLAMP_ADD(pi16 VD, pi16 VS, pi16 VT)
{
    i32 sum[N];
    i16 hi[N], lo[N];
    register int i;

    for (i = 0; i < N; i++)
        sum[i] = VS[i] + VT[i] + cf_co[i];
    for (i = 0; i < N; i++)
        lo[i] = (sum[i] + 0x8000) >> 31;
    for (i = 0; i < N; i++)
        hi[i] = (0x7FFF - sum[i]) >> 31;
    vector_copy(VD, VACC_L);
    for (i = 0; i < N; i++)
        VD[i] &= ~lo[i];
    for (i = 0; i < N; i++)
        VD[i] |=  hi[i];
    for (i = 0; i < N; i++)
        VD[i] ^= 0x8000 & (hi[i] | lo[i]);
    return;
}
static INLINE void SIGNED_CLAMP_SUB(pi16 VD, pi16 VS, pi16 VT)
{
    i32 dif[N];
    i16 hi[N], lo[N];
    register int i;

    for (i = 0; i < N; i++)
        dif[i] = VS[i] - VT[i] - cf_co[i];
    for (i = 0; i < N; i++)
        lo[i] = (dif[i] + 0x8000) >> 31;
    for (i = 0; i < N; i++)
        hi[i] = (0x7FFF - dif[i]) >> 31;
    vector_copy(VD, VACC_L);
    for (i = 0; i < N; i++)
        VD[i] &= ~lo[i];
    for (i = 0; i < N; i++)
        VD[i] |=  hi[i];
    for (i = 0; i < N; i++)
        VD[i] ^= 0x8000 & (hi[i] | lo[i]);
    return;
}

INLINE static void clr_ci(pi16 VD, pi16 VS, pi16 VT)
{ /* clear CARRY and carry in to accumulators */
    register int i;

    for (i = 0; i < N; i++)
        VACC_L[i] = VS[i] + VT[i] + cf_co[i];
    SIGNED_CLAMP_ADD(VD, VS, VT);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);
    return;
}

INLINE static void clr_bi(pi16 VD, pi16 VS, pi16 VT)
{ /* clear CARRY and borrow in to accumulators */
    register int i;

    for (i = 0; i < N; i++)
        VACC_L[i] = VS[i] - VT[i] - cf_co[i];
    SIGNED_CLAMP_SUB(VD, VS, VT);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);
    return;
}

INLINE static void do_abs(pi16 VD, pi16 VS, pi16 VT)
{ /* VT with the sign of VS; the accumulator does not saturate -(-32768) */
    i16 res[N], neg[N], nez[N], max[N];
    register int i;

    for (i = 0; i < N; i++)
        neg[i] = -(VS[i] < 0);
    for (i = 0; i < N; i++)
        nez[i] = -(VS[i] != 0);
    for (i = 0; i < N; i++)
        max[i] = -(VT[i] == -32768);
    for (i = 0; i < N; i++)
        res[i] = (VT[i] ^ neg[i]) - neg[i];
    for (i = 0; i < N; i++)
        res[i] &= nez[i];
    for (i = 0; i < N; i++)
        VACC_L[i] = res[i];
    for (i = 0; i < N; i++)
        VD[i] = res[i] + (max[i] & neg[i]);
    return;
}

INLINE static void set_co(pi16 VD, pi16 VS, pi16 VT)
{ /* set CARRY and carry out from sum */
    i32 sum[N];
    register int i;

    for (i = 0; i < N; i++)
        sum[i] = (u16)(VS[i]) + (u16)(VT[i]);
    for (i = 0; i < N; i++)
        VACC_L[i] = VS[i] + VT[i];
    vector_copy(VD, VACC_L);

    vector_wipe(cf_ne);
    for (i = 0; i < N; i++)
        cf_co[i] = sum[i] >> 16; /* native:  (sum[i] > +65535) */
    return;
}

INLINE static void set_bo(pi16 VD, pi16 VS, pi16 VT)
{ /* set CARRY and borrow out from difference */
    i32 dif[N];
    register int i;

    for (i = 0; i < N; i++)
        dif[i] = (u16)(VS[i]) - (u16)(VT[i]);
    for (i = 0; i < N; i++)
        VACC_L[i] = VS[i] - VT[i];
    for (i = 0; i < N; i++)
        cf_ne[i] = (VS[i] != VT[i]);
    for (i = 0; i < N; i++)
        cf_co[i] = (dif[i] < 0);
    vector_copy(VD, VACC_L);
    return;
}
#endif

VECTOR_OPERATION VADD(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 vco = *(v16 *)cf_co;
    v16 max, min;

/*
 * Due to premature clamping in between adds, sometimes we need to add the
 * LESSER of two integers, either VS or VT, to the carry-in flag matching the
 * current vector register slice, BEFORE finally adding the greater integer.
 */
    max = _mm_max_epi16(vs, vt);
    min = _mm_adds_epi16(_mm_min_epi16(vs, vt), vco);
    *(v16 *)VACC_L = _mm_add_epi16(_mm_add_epi16(vs, vt), vco);
    *(v16 *)cf_ne = _mm_setzero_si128();
    *(v16 *)cf_co = _mm_setzero_si128();
    return _mm_adds_epi16(max, min);
#else
    ALIGNED i16 VD[N];

    clr_ci(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VSUB(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 vco = *(v16 *)cf_co;
    v16 clamped;

    clamped = _mm_adds_epi16(vt, vco);
    vt      = _mm_add_epi16(vt, vco);
    *(v16 *)VACC_L = _mm_sub_epi16(vs, vt);
    *(v16 *)cf_ne = _mm_setzero_si128();
    *(v16 *)cf_co = _mm_setzero_si128();

/* where VT + borrow is +32768, subtract the 1 it lost to the clamp */
    vt = _mm_cmpgt_epi16(clamped, vt);
    return _mm_adds_epi16(_mm_subs_epi16(vs, clamped), vt);
#else
    ALIGNED i16 VD[N];

    clr_bi(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VABS(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 zero = _mm_cmpeq_epi16(vs, _mm_setzero_si128());

    vs = _mm_srai_epi16(vs, 15);
    vt = _mm_xor_si128(vt, vs);
    *(v16 *)VACC_L = _mm_andnot_si128(zero, _mm_sub_epi16(vt, vs));
    return _mm_andnot_si128(zero, _mm_subs_epi16(vt, vs)); /* -(-32768) */
#else
    ALIGNED i16 VD[N];

    do_abs(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VADDC(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 sum = _mm_add_epi16(vs, vt);

    vt = _mm_cmpeq_epi16(_mm_adds_epu16(vs, vt), sum); /* no carry */
    *(v16 *)cf_ne = _mm_setzero_si128();
    *(v16 *)cf_co = _mm_andnot_si128(vt, _mm_set1_epi16(1));
    *(v16 *)VACC_L = sum;
    return (sum);
#else
    ALIGNED i16 VD[N];

    set_co(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VSUBC(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 one = _mm_set1_epi16(1);
    v16 below;

    below = _mm_subs_epu16(vt, vs); /* zero where there is no borrow */
    below = _mm_cmpeq_epi16(below, _mm_setzero_si128());
    *(v16 *)cf_co = _mm_andnot_si128(below, one);
    *(v16 *)cf_ne = _mm_andnot_si128(_mm_cmpeq_epi16(vs, vt), one);
    vs = _mm_sub_epi16(vs, vt);
    *(v16 *)VACC_L = vs;
    return (vs);
#else
    ALIGNED i16 VD[N];

    set_bo(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VSAW(v16 vs, v16 vt)
{
    unsigned int element;

    element  = 0xF & (inst_word >> 21);
    element ^= 0x8; /* Convert scalar whole elements 8:F to 0:7. */

    if (element > 0x2) {
        message("VSAW\nIllegal mask.");
#ifdef ARCH_MIN_SSE2
        vector_wipe(vs);
#else
        vector_wipe(V_result);
#endif
    } else {
#ifdef ARCH_MIN_SSE2
        vs = *(v16 *)VACC[element];
#else
        vector_copy(V_result, VACC[element]);
#endif
    }
#ifdef ARCH_MIN_SSE2
    return (vt = vs);
#else
    if (vt == vs)
        return; /* -Wunused-but-set-parameter */
    return;
#endif
}
