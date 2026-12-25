/******************************************************************************\
* Project:  MSP Simulation Layer for Vector Unit Computational Test Selects    *
* Authors:  Iconoclast                                                         *
* Release:  2018.11.26                                                         *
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

#include "select.h"

#ifndef ARCH_MIN_SSE2
/*
 * vector select merge (`VMRG`) formula
 *
 * This is really just a vectorizer for ternary conditional storage.
 * I've named it so because it directly maps to the VMRG op-code.
 * -- example --
 * for (i = 0; i < N; i++)
 *     if (c_pass)
 *         dest = element_a;
 *     else
 *         dest = element_b;
 */
static void merge(pi16 VD, pi16 cmp, pi16 pass, pi16 fail)
{
    register int i;
#if (0 != 0)
/* Do not use this version yet, as it still does not vectorize to SSE2. */
    for (i = 0; i < N; i++)
        VD[i] = (cmp[i] != 0) ? pass[i] : fail[i];
#else
    i16 diff[N];

    for (i = 0; i < N; i++)
        diff[i] = pass[i] - fail[i];
    for (i = 0; i < N; i++)
        VD[i] = fail[i] + (cmp[i] != 0)*diff[i];
#endif
    return;
}

INLINE static void do_lt(pi16 VD, pi16 VS, pi16 VT)
{
    i16 cn[N];
    i16 eq[N];
    register int i;

    for (i = 0; i < N; i++)
        eq[i] = (VS[i] == VT[i]);
    for (i = 0; i < N; i++)
        cn[i] = cf_ne[i] & cf_co[i];
    for (i = 0; i < N; i++)
        eq[i] = eq[i] & cn[i];
    for (i = 0; i < N; i++)
        cf_comp[i] = (VS[i] < VT[i]); /* less than */
    for (i = 0; i < N; i++)
        cf_comp[i] = cf_comp[i] | eq[i]; /* ... or equal (uncommonly) */

    merge(VACC_L, cf_comp, VS, VT);
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_wipe(cf_clip);
    return;
}

INLINE static void do_eq(pi16 VD, pi16 VS, pi16 VT)
{
    register int i;

    for (i = 0; i < N; i++)
        cf_comp[i] = (VS[i] == VT[i]);
    for (i = 0; i < N; i++)
        cf_comp[i] = cf_comp[i] & (cf_ne[i] ^ 1);
#if (0)
    merge(VACC_L, cf_comp, VS, VT); /* correct but redundant */
#else
    vector_copy(VACC_L, VT);
#endif
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_wipe(cf_clip);
    return;
}

INLINE static void do_ne(pi16 VD, pi16 VS, pi16 VT)
{
    register int i;

    for (i = 0; i < N; i++)
        cf_comp[i] = (VS[i] != VT[i]);
    for (i = 0; i < N; i++)
        cf_comp[i] = cf_comp[i] | cf_ne[i];
#if (0)
    merge(VACC_L, cf_comp, VS, VT); /* correct but redundant */
#else
    vector_copy(VACC_L, VS);
#endif
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_wipe(cf_clip);
    return;
}

INLINE static void do_ge(pi16 VD, pi16 VS, pi16 VT)
{
    i16 ce[N];
    i16 eq[N];
    register int i;

    for (i = 0; i < N; i++)
        eq[i] = (VS[i] == VT[i]);
    for (i = 0; i < N; i++)
        ce[i] = (cf_ne[i] & cf_co[i]) ^ 1;
    for (i = 0; i < N; i++)
        eq[i] = eq[i] & ce[i];
    for (i = 0; i < N; i++)
        cf_comp[i] = (VS[i] > VT[i]); /* greater than */
    for (i = 0; i < N; i++)
        cf_comp[i] = cf_comp[i] | eq[i]; /* ... or equal (commonly) */

    merge(VACC_L, cf_comp, VS, VT);
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_wipe(cf_clip);
    return;
}

INLINE static void do_cl(pi16 VD, pi16 VS, pi16 VT)
{
    ALIGNED u16 VB[N], VC[N];
    ALIGNED i16 eq[N], ge[N], le[N];
    ALIGNED i16 gen[N], len[N], lz[N], uz[N], sn[N];
    i16 diff[N];
    i16 cmp[N];
    register int i;

    vector_copy((pi16)VB, VS);
    vector_copy((pi16)VC, VT);

/*
    for (i = 0; i < N; i++)
        ge[i] = cf_clip[i];
    for (i = 0; i < N; i++)
        le[i] = cf_comp[i];
*/
    for (i = 0; i < N; i++)
        eq[i] = cf_ne[i] ^ 1;
    vector_copy(sn, cf_co);

/*
 * Now that we have extracted all the flags, we will essentially be masking
 * them back in where they came from redundantly, unless the corresponding
 * NOTEQUAL bit from VCO upper was not set....
 */
    for (i = 0; i < N; i++)
        VC[i] = VC[i] ^ -sn[i];
    for (i = 0; i < N; i++)
        VC[i] = VC[i] + sn[i]; /* conditional negation, if sn */
    for (i = 0; i < N; i++)
        diff[i] = VB[i] - VC[i];
    for (i = 0; i < N; i++)
        uz[i] = (VB[i] + (u16)VT[i] - 65536) >> 31;
    for (i = 0; i < N; i++)
        lz[i] = (diff[i] == 0x0000);
    for (i = 0; i < N; i++)
        gen[i] = lz[i] | uz[i];
    for (i = 0; i < N; i++)
        len[i] = lz[i] & uz[i];
    for (i = 0; i < N; i++)
        gen[i] = gen[i] & cf_vce[i];
    for (i = 0; i < N; i++)
        len[i] = len[i] & (cf_vce[i] ^ 1);
    for (i = 0; i < N; i++)
        len[i] = len[i] | gen[i];
    for (i = 0; i < N; i++)
        gen[i] = (VB[i] >= VC[i]);

    for (i = 0; i < N; i++)
        cmp[i] = eq[i] & sn[i];
    merge(le, cmp, len, cf_comp);

    for (i = 0; i < N; i++)
        cmp[i] = eq[i] & (sn[i] ^ 1);
    merge(ge, cmp, gen, cf_clip);

    merge(cmp, sn, le, ge);
    merge(VACC_L, cmp, (pi16)VC, VS);
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_copy(cf_clip, ge);
    vector_copy(cf_comp, le);

 /* CTC2    $0, $vce # zeroing RSP flags VCF[2] */
    vector_wipe(cf_vce);
    return;
}

INLINE static void do_ch(pi16 VD, pi16 VS, pi16 VT)
{
    ALIGNED i16 VC[N];
    ALIGNED i16 sn[N], ge[N], le[N], ne[N], ce[N];
    i16 diff[N], cmp[N], neg[N];
    register int i;

    for (i = 0; i < N; i++)
        sn[i] = VS[i] ^ VT[i];
    for (i = 0; i < N; i++)
        sn[i] = (sn[i] < 0);
    for (i = 0; i < N; i++)
        VC[i] = VT[i] ^ -sn[i];
    for (i = 0; i < N; i++)
        VC[i] = VC[i] + sn[i];
    for (i = 0; i < N; i++) /* VS - VT or VS + VT:  neither can overflow */
        diff[i] = VS[i] - VC[i];
    for (i = 0; i < N; i++)
        ce[i] = (diff[i] == -1);
    for (i = 0; i < N; i++)
        ce[i] = ce[i] & sn[i];
    for (i = 0; i < N; i++)
        ne[i] = (diff[i] != 0);
    for (i = 0; i < N; i++)
        ne[i] = ne[i] & (ce[i] ^ 1);
    for (i = 0; i < N; i++)
        neg[i] = (VT[i] < 0);
    for (i = 0; i < N; i++)
        cmp[i] = (diff[i] <= 0);
    merge(le, sn, cmp, neg);
    for (i = 0; i < N; i++)
        cmp[i] = (diff[i] >= 0);
    merge(ge, sn, neg, cmp);
    merge(cmp, sn, le, ge);
    merge(VACC_L, cmp, VC, VS);
    vector_copy(VD, VACC_L);

    vector_copy(cf_clip, ge);
    vector_copy(cf_comp, le);
    vector_copy(cf_ne, ne);
    vector_copy(cf_co, sn);
    vector_copy(cf_vce, ce);
    return;
}

INLINE static void do_cr(pi16 VD, pi16 VS, pi16 VT)
{
    ALIGNED i16 ge[N], le[N], sn[N];
    ALIGNED i16 VC[N];
    i16 cmp[N];
    register int i;

    vector_copy(VC, VT);
    for (i = 0; i < N; i++)
        sn[i] = VS[i] ^ VT[i];
    for (i = 0; i < N; i++)
        sn[i] = (sn[i] < 0) ? ~0 : 0;
#ifdef _DEBUG
    for (i = 0; i < N; i++)
        le[i] = sn[i] ? (VT[i] <= ~VS[i]) : (VT[i] <= ~0x0000);
    for (i = 0; i < N; i++)
        ge[i] = sn[i] ? (~0x0000 >= VT[i]) : (VS[i] >= VT[i]);
#else
    for (i = 0; i < N; i++)
        cmp[i] = ~(VS[i] & sn[i]);
    for (i = 0; i < N; i++)
        le[i] = (VT[i] <= cmp[i]);
    for (i = 0; i < N; i++)
        cmp[i] =  (VS[i] | sn[i]);
    for (i = 0; i < N; i++)
        ge[i] = (cmp[i] >= VT[i]);
#endif
    for (i = 0; i < N; i++)
        VC[i] ^= sn[i]; /* if (sn == ~0) {VT = ~VT;} else {VT =  VT;} */
    merge(cmp, sn, le, ge);
    merge(VACC_L, cmp, VC, VS);
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);

    vector_copy(cf_clip, ge);
    vector_copy(cf_comp, le);

 /* CTC2    $0, $vce # zeroing RSP flags VCF[2] */
    vector_wipe(cf_vce);
    return;
}

INLINE static void do_mrg(pi16 VD, pi16 VS, pi16 VT)
{
    merge(VACC_L, cf_comp, VS, VT);
    vector_copy(VD, VACC_L);

 /* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
    vector_wipe(cf_ne);
    vector_wipe(cf_co);
    return;
}
#else
/* CTC2    $0, $vco # zeroing RSP flags VCF[0] */
#define wipe_vco() { \
    *(v16 *)cf_ne = _mm_setzero_si128(); \
    *(v16 *)cf_co = _mm_setzero_si128(); }
#endif

VECTOR_OPERATION VLT(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    v16 pass;

    pass = _mm_and_si128(*(v16 *)cf_ne, *(v16 *)cf_co);
    pass = _mm_and_si128(vector_mask(&pass), _mm_cmpeq_epi16(vs, vt));
    pass = _mm_or_si128(pass, _mm_cmplt_epi16(vs, vt)); /* or equal, uncommonly */
    *(v16 *)cf_comp = vector_flags(pass);
    *(v16 *)cf_clip = _mm_setzero_si128();
    wipe_vco();
    vs = vector_select(pass, vs, vt);
    *(v16 *)VACC_L = vs;
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_lt(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VEQ(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    vs = vector_flags(_mm_cmpeq_epi16(vs, vt));
    *(v16 *)cf_comp = _mm_andnot_si128(*(v16 *)cf_ne, vs);
    *(v16 *)cf_clip = _mm_setzero_si128();
    wipe_vco();
    *(v16 *)VACC_L = vt; /* the same as VS where they are equal */
    return (vt);
#else
    ALIGNED i16 VD[N];

    do_eq(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VNE(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    vt = _mm_andnot_si128(_mm_cmpeq_epi16(vs, vt), _mm_set1_epi16(1));
    *(v16 *)cf_comp = _mm_or_si128(*(v16 *)cf_ne, vt);
    *(v16 *)cf_clip = _mm_setzero_si128();
    wipe_vco();
    *(v16 *)VACC_L = vs; /* the same as VT where they are equal */
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_ne(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VGE(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    v16 pass;

    pass = _mm_and_si128(*(v16 *)cf_ne, *(v16 *)cf_co);
    pass = _mm_andnot_si128(vector_mask(&pass), _mm_cmpeq_epi16(vs, vt));
    pass = _mm_or_si128(pass, _mm_cmpgt_epi16(vs, vt)); /* or equal, commonly */
    *(v16 *)cf_comp = vector_flags(pass);
    *(v16 *)cf_clip = _mm_setzero_si128();
    wipe_vco();
    vs = vector_select(pass, vs, vt);
    *(v16 *)VACC_L = vs;
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_ge(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VCL(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 zero = _mm_setzero_si128();
    const v16 ne = vector_mask(cf_ne), sn = vector_mask(cf_co);
    const v16 ce = vector_mask(cf_vce);
    v16 le, ge, vc, small, equal;

/* no carry out of VS + VT, and VS against VT or, if (sn), -VT */
    small = _mm_cmpeq_epi16(_mm_adds_epu16(vs, vt), _mm_add_epi16(vs, vt));
    vc    = _mm_sub_epi16(_mm_xor_si128(vt, sn), sn);
    equal = _mm_cmpeq_epi16(vs, vc);
    le = vector_select(ce, _mm_or_si128(equal, small),
                           _mm_and_si128(equal, small));
    ge = _mm_cmpeq_epi16(_mm_subs_epu16(vc, vs), zero);

/* Each of the two tests is done where it applies and VCH left it open. */
    equal = _mm_andnot_si128(ne, sn);
    le = vector_select(equal, le, vector_mask(cf_comp));
    equal = _mm_or_si128(ne, sn);
    ge = vector_select(equal, vector_mask(cf_clip), ge);

    vs = vector_select(vector_select(sn, le, ge), vc, vs);
    *(v16 *)VACC_L = vs;
    *(v16 *)cf_clip = vector_flags(ge);
    *(v16 *)cf_comp = vector_flags(le);
    *(v16 *)cf_vce = zero;
    wipe_vco();
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_cl(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VCH(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 zero = _mm_setzero_si128(), one = _mm_set1_epi16(1);
    const v16 sn = _mm_srai_epi16(_mm_xor_si128(vs, vt), 15);
    const v16 negative = _mm_srai_epi16(vt, 15);
    v16 le, ge, vc, diff, open;

/* VS - VT, or VS + VT where the signs differ:  neither can overflow. */
    vc   = _mm_sub_epi16(_mm_xor_si128(vt, sn), sn);
    diff = _mm_sub_epi16(vs, vc);
    le = _mm_cmpgt_epi16(diff, zero);
    le = vector_select(sn, _mm_xor_si128(le, _mm_cmpeq_epi16(vt, vt)), negative);
    ge = _mm_cmplt_epi16(diff, zero);
    ge = vector_select(sn, negative, _mm_xor_si128(ge, _mm_cmpeq_epi16(vt, vt)));

    vs = vector_select(vector_select(sn, le, ge), vc, vs);
    *(v16 *)VACC_L = vs;
    *(v16 *)cf_clip = vector_flags(ge);
    *(v16 *)cf_comp = vector_flags(le);
    *(v16 *)cf_co = vector_flags(sn);

    vt   = _mm_and_si128(sn, _mm_cmpeq_epi16(diff, sn)); /* VS + VT == -1 */
    open = _mm_or_si128(vt, _mm_cmpeq_epi16(diff, zero));
    *(v16 *)cf_vce = vector_flags(vt);
    *(v16 *)cf_ne = _mm_andnot_si128(open, one);
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_ch(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VCR(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    const v16 sn = _mm_srai_epi16(_mm_xor_si128(vs, vt), 15);
    const v16 negative = _mm_srai_epi16(vt, 15);
    const v16 ones = _mm_cmpeq_epi16(vs, vs);
    const v16 vc = _mm_xor_si128(vt, sn); /* ~VT where the signs differ */
    v16 le, ge;

    le = _mm_cmpgt_epi16(vs, vc);
    le = vector_select(sn, _mm_xor_si128(le, ones), negative);
    ge = _mm_cmplt_epi16(vs, vt);
    ge = vector_select(sn, negative, _mm_xor_si128(ge, ones));

    vs = vector_select(vector_select(sn, le, ge), vc, vs);
    *(v16 *)VACC_L = vs;
    *(v16 *)cf_clip = vector_flags(ge);
    *(v16 *)cf_comp = vector_flags(le);
    *(v16 *)cf_vce = _mm_setzero_si128();
    wipe_vco();
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_cr(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}

VECTOR_OPERATION VMRG(v16 vs, v16 vt)
{
#ifdef ARCH_MIN_SSE2
    vs = vector_select(vector_mask(cf_comp), vs, vt);
    *(v16 *)VACC_L = vs;
    wipe_vco();
    return (vs);
#else
    ALIGNED i16 VD[N];

    do_mrg(VD, vs, vt);
    vector_copy(V_result, VD);
    return;
#endif
}
