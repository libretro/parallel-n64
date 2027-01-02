/* Eight samples of the audio lists' arithmetic at a time, as the RSP does
 * them: each of these gives to the bit what its formula does. C89. */
#ifndef ALIST_SIMD_H
#define ALIST_SIMD_H

#include <stdint.h>
#include <string.h>

#include <retro_inline.h>

#if !defined(MSB_FIRST) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define ALIST_SIMD 1
#include <emmintrin.h>

typedef __m128i v16;

#define v16_load(p)     _mm_loadu_si128((const __m128i*)(p))
#define v16_store(p, v) _mm_storeu_si128((__m128i*)(p), v)
#define v16_set1(x)     _mm_set1_epi16(x)
#define v16_xor(a, b)   _mm_xor_si128(a, b)
#define v16_adds(a, b)  _mm_adds_epi16(a, b)

/* the two samples of each word the other way round */
#define v16_swap(a)     _mm_shufflehi_epi16(_mm_shufflelo_epi16(a, 0xb1), 0xb1)
/* the four of each half the other way round */
#define v16_reverse(a)  _mm_shufflehi_epi16(_mm_shufflelo_epi16(a, 0x1b), 0x1b)

/* clamp((a * b + c * d + 0x4000) >> 15), the sum within 32 bits */
static INLINE v16 v16_round2(v16 a, v16 b, v16 c, v16 d)
{
   const __m128i round = _mm_set1_epi32(0x4000);
   const __m128i lo = _mm_madd_epi16(_mm_unpacklo_epi16(a, c), _mm_unpacklo_epi16(b, d));
   const __m128i hi = _mm_madd_epi16(_mm_unpackhi_epi16(a, c), _mm_unpackhi_epi16(b, d));
   return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(lo, round), 15),
         _mm_srai_epi32(_mm_add_epi32(hi, round), 15));
}

/* clamp((2 * a * b + 0x8000) >> 16) */
static INLINE v16 v16_mulf(v16 a, v16 b)
{
   return v16_round2(a, b, _mm_setzero_si128(), _mm_setzero_si128());
}

/* clamp((2 * d * 0x7fff + 2 * s * g + 0x8000) >> 16) */
static INLINE v16 v16_mix(v16 d, v16 s, v16 g)
{
   return v16_round2(d, _mm_set1_epi16(0x7fff), s, g);
}

/* (a * b) >> 16, b unsigned */
static INLINE v16 v16_mulhu(v16 a, v16 b)
{
   return _mm_add_epi16(_mm_mulhi_epi16(a, b), _mm_and_si128(a, _mm_srai_epi16(b, 15)));
}

/* clamp(a[2i] + a[2i+1]), then those of @b */
static INLINE v16 v16_pairs(v16 a, v16 b)
{
   const __m128i one = _mm_set1_epi16(1);
   return _mm_packs_epi32(_mm_madd_epi16(a, one), _mm_madd_epi16(b, one));
}

/* Eight volumes of 32 bits with @rate added, the upper half saturated on its
 * own, where @add; then that half no further than @target. Returns it. */
static INLINE v16 v16_ramp(int32_t* lane, int32_t rate, int16_t target, int add)
{
   __m128i a = _mm_loadu_si128((const __m128i*)lane);
   __m128i b = _mm_loadu_si128((const __m128i*)(lane + 4));
   __m128i lo, hi;
   const __m128i to = _mm_set1_epi16(target);

   if (add)
   {
      const __m128i r  = _mm_set1_epi32(rate);
      const __m128i as = _mm_add_epi32(a, r);
      const __m128i bs = _mm_add_epi32(b, r);
      const __m128i over = _mm_packs_epi32(
            _mm_srai_epi32(_mm_andnot_si128(_mm_xor_si128(a, r), _mm_xor_si128(a, as)), 31),
            _mm_srai_epi32(_mm_andnot_si128(_mm_xor_si128(b, r), _mm_xor_si128(b, bs)), 31));
      const __m128i most = _mm_xor_si128(_mm_packs_epi32(_mm_srai_epi32(a, 31), _mm_srai_epi32(b, 31)),
            _mm_set1_epi16(0x7fff));
      a  = as;
      b  = bs;
      hi = _mm_packs_epi32(_mm_srai_epi32(a, 16), _mm_srai_epi32(b, 16));
      hi = _mm_or_si128(_mm_and_si128(over, most), _mm_andnot_si128(over, hi));
   }
   else
      hi = _mm_packs_epi32(_mm_srai_epi32(a, 16), _mm_srai_epi32(b, 16));
   lo = _mm_packs_epi32(_mm_srai_epi32(_mm_slli_epi32(a, 16), 16), _mm_srai_epi32(_mm_slli_epi32(b, 16), 16));
   hi = rate >= 0 ? _mm_min_epi16(hi, to) : _mm_max_epi16(hi, to);
   _mm_storeu_si128((__m128i*)lane, _mm_unpacklo_epi16(lo, hi));
   _mm_storeu_si128((__m128i*)(lane + 4), _mm_unpackhi_epi16(lo, hi));
   return hi;
}

#elif !defined(MSB_FIRST) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64))
#define ALIST_SIMD 1
#include <arm_neon.h>

typedef int16x8_t v16;

#define v16_load(p)     vld1q_s16((const int16_t*)(p))
#define v16_store(p, v) vst1q_s16((int16_t*)(p), v)
#define v16_set1(x)     vdupq_n_s16(x)
#define v16_xor(a, b)   veorq_s16(a, b)
#define v16_adds(a, b)  vqaddq_s16(a, b)
#define v16_swap(a)     vrev32q_s16(a)
#define v16_reverse(a)  vrev64q_s16(a)
#define v16_mulf(a, b)  vqrdmulhq_s16(a, b)

static INLINE v16 v16_mix(v16 d, v16 s, v16 g)
{
   const int16x4_t most = vdup_n_s16(0x7fff);
   const int32x4_t lo = vmlal_s16(vmull_s16(vget_low_s16(d), most), vget_low_s16(s), vget_low_s16(g));
   const int32x4_t hi = vmlal_s16(vmull_s16(vget_high_s16(d), most), vget_high_s16(s), vget_high_s16(g));
   return vcombine_s16(vqrshrn_n_s32(lo, 15), vqrshrn_n_s32(hi, 15));
}

static INLINE v16 v16_mulhu(v16 a, v16 b)
{
   const int16x4_t lo = vshrn_n_s32(vmull_s16(vget_low_s16(a), vget_low_s16(b)), 16);
   const int16x4_t hi = vshrn_n_s32(vmull_s16(vget_high_s16(a), vget_high_s16(b)), 16);
   return vaddq_s16(vcombine_s16(lo, hi), vandq_s16(a, vshrq_n_s16(b, 15)));
}

static INLINE v16 v16_pairs(v16 a, v16 b)
{
   return vcombine_s16(vqmovn_s32(vpaddlq_s16(a)), vqmovn_s32(vpaddlq_s16(b)));
}

static INLINE v16 v16_ramp(int32_t* lane, int32_t rate, int16_t target, int add)
{
   int32x4_t a = vld1q_s32(lane);
   int32x4_t b = vld1q_s32(lane + 4);
   const int16x8_t to = vdupq_n_s16(target);
   int16x8_t lo, hi;
   int16x8x2_t both;

   if (add)
   {
      const int32x4_t r  = vdupq_n_s32(rate);
      const int32x4_t as = vreinterpretq_s32_u32(vaddq_u32(vreinterpretq_u32_s32(a), vreinterpretq_u32_s32(r)));
      const int32x4_t bs = vreinterpretq_s32_u32(vaddq_u32(vreinterpretq_u32_s32(b), vreinterpretq_u32_s32(r)));
      const int16x8_t over = vcombine_s16(
            vmovn_s32(vshrq_n_s32(vbicq_s32(veorq_s32(a, as), veorq_s32(a, r)), 31)),
            vmovn_s32(vshrq_n_s32(vbicq_s32(veorq_s32(b, bs), veorq_s32(b, r)), 31)));
      const int16x8_t most = veorq_s16(vcombine_s16(vmovn_s32(vshrq_n_s32(a, 31)), vmovn_s32(vshrq_n_s32(b, 31))),
            vdupq_n_s16(0x7fff));
      a  = as;
      b  = bs;
      hi = vcombine_s16(vshrn_n_s32(a, 16), vshrn_n_s32(b, 16));
      hi = vbslq_s16(vreinterpretq_u16_s16(over), most, hi);
   }
   else
      hi = vcombine_s16(vshrn_n_s32(a, 16), vshrn_n_s32(b, 16));
   lo = vcombine_s16(vmovn_s32(a), vmovn_s32(b));
   hi = rate >= 0 ? vminq_s16(hi, to) : vmaxq_s16(hi, to);
   both = vzipq_s16(lo, hi);
   vst1q_s32(lane, vreinterpretq_s32_s16(both.val[0]));
   vst1q_s32(lane + 4, vreinterpretq_s32_s16(both.val[1]));
   return hi;
}
#endif

/* a test has the sample by sample forms run by this */
#ifndef ALIST_SIMD_OFF
#define ALIST_SIMD_OFF 0
#endif

#endif
