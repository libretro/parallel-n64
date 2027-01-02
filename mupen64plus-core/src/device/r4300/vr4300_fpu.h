/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - vr4300_fpu.h                                            *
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

/* The VR4300's FPU, for the interpreters: results, the condition, and the
 * cause and flag bits of FCR31.
 *
 * - A subnormal operand, or a NaN with the top bit of its fraction clear, is
 *   an unimplemented operation. That traps whatever is enabled.
 * - A NaN with that bit set is an invalid operation, and gives the one NaN
 *   there is, 7fbfffff.
 * - A result too small is an unimplemented operation too, unless FS is set
 *   and neither underflow nor inexact are enabled: then it is zero, or the
 *   smallest number when rounding goes that way.
 * - A trap leaves the destination and the flags alone.
 *
 * Operands are the bits of a register, and a result is all 64 of one: 32 bits
 * have zeroes above. Every function returns 0 for a trap. */

#ifndef M64P_DEVICE_R4300_VR4300_FPU_H
#define M64P_DEVICE_R4300_VR4300_FPU_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "fpu.h"
#include "osal/preproc.h"

#define FCR31_ALL_CAUSE_BITS UINT32_C(0x03F000)
#define FCR31_FLUSH_BIT      UINT32_C(0x1000000)

#define FPU_NAN_S UINT32_C(0x7fbfffff)
#define FPU_NAN_D UINT64_C(0x7ff7ffffffffffff)

/* The host's control word: the frontend's, and the game's while that runs, which
 * has the rounding mode of @fcr31 and flushes results too small if it says so.
 * Compiled code goes by it; the interpreters set what they need below. */
#if defined(OSAL_SSE)
#include "cp1.h"
#define fpu_host_control() _mm_getcsr()
#define fpu_host_set_control(x) _mm_setcsr(x)
#define fpu_host_game_control(host, fcr31) cp1_mxcsr(fcr31)
#elif defined(__GNUC__) && (defined(__aarch64__) || (defined(__arm__) && defined(__VFP_FP__) && !defined(__SOFTFP__)))
#if defined(__aarch64__)
#define FPU_GET_CONTROL(x) __asm__ __volatile__("mrs %0, fpcr" : "=r"(x))
#define FPU_SET_CONTROL(x) __asm__ __volatile__("msr fpcr, %0" : : "r"(x))
#else
#define FPU_GET_CONTROL(x) __asm__ __volatile__("vmrs %0, fpscr" : "=r"(x))
#define FPU_SET_CONTROL(x) __asm__ __volatile__("vmsr fpscr, %0" : : "r"(x))
#endif
M64P_FPU_INLINE uint32_t fpu_host_control(void)
{
    unsigned long control;
    FPU_GET_CONTROL(control);
    return (uint32_t)control;
}
M64P_FPU_INLINE void fpu_host_set_control(uint32_t x)
{
    unsigned long control = x;
    FPU_SET_CONTROL(control);
}
M64P_FPU_INLINE uint32_t fpu_host_game_control(uint32_t host, uint32_t fcr31)
{
    static const uint32_t modes[4] = { 0, UINT32_C(0xc00000), UINT32_C(0x400000), UINT32_C(0x800000) };
    /* (FS has the place of FZ) */
    return (host & ~UINT32_C(0x3c00000)) | modes[fcr31 & 3] | (fcr31 & FCR31_FLUSH_BIT);
}
#elif !defined(VITA)
#define fpu_host_control() ((uint32_t)fegetround())
#define fpu_host_set_control(x) fesetround((int)(x))
#define fpu_host_game_control(host, fcr31) (host)
#else
#define fpu_host_control() 0
#define fpu_host_set_control(x) ((void)(x))
#define fpu_host_game_control(host, fcr31) (host)
#endif

/* The host's rounding mode, before an operation, and its exceptions, around
 * one. The operands and the result are volatile where these are used, which
 * keeps the operation where it is. fpu_host_end() returns cause bits, and is
 * the slow one: it waits for the operation. */
#if defined(OSAL_SSE) && (defined(__SSE2_MATH__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
M64P_FPU_INLINE void fpu_host_begin(uint32_t fcr31)
{
    /* no traps, results too small flushed (which reports them) */
    static const uint16_t mxcsr[4] = { 0x9f80, 0xff80, 0xdf80, 0xbf80 };
    _mm_setcsr(mxcsr[fcr31 & 3]);
}

#define fpu_host_round(fcr31) fpu_host_begin(fcr31)

M64P_FPU_INLINE uint32_t fpu_host_end(void)
{
    uint32_t csr = _mm_getcsr();
    uint32_t cause = (csr & 0x20) << 7;
    if (csr & 0x1d)
        cause |= ((csr & 0x10) << 9) | ((csr & 0x08) << 11) | ((csr & 0x04) << 13) | ((csr & 0x01) << 16);
    return cause;
}
#elif defined(__GNUC__) && (defined(__aarch64__) || (defined(__arm__) && defined(__VFP_FP__) && !defined(__SOFTFP__)))
#if defined(__aarch64__)
#define FPU_GET_STATUS(x)  __asm__ __volatile__("mrs %0, fpsr" : "=r"(x))
#define FPU_SET_STATUS(x)  __asm__ __volatile__("msr fpsr, %0" : : "r"(x))
#else
#define FPU_GET_STATUS(x)  FPU_GET_CONTROL(x)
#endif
M64P_FPU_INLINE void fpu_host_round(uint32_t fcr31)
{
    static const uint32_t modes[4] = { 0, UINT32_C(0xc00000), UINT32_C(0x400000), UINT32_C(0x800000) };
    unsigned long old, control;
    FPU_GET_CONTROL(old);
    /* the rounding mode, no flushing, no default NaN */
    control = (old & ~0x3c00000ul) | modes[fcr31 & 3];
    if (control != old)
        FPU_SET_CONTROL(control);
}

M64P_FPU_INLINE void fpu_host_begin(uint32_t fcr31)
{
    fpu_host_round(fcr31);
#if defined(__aarch64__)
    FPU_SET_STATUS(0ul);
#else
    {
        unsigned long control;
        FPU_GET_CONTROL(control);
        FPU_SET_CONTROL(control & ~0x9ful);
    }
#endif
}

M64P_FPU_INLINE uint32_t fpu_host_end(void)
{
    unsigned long status;
    uint32_t cause;
    FPU_GET_STATUS(status);
    cause = (uint32_t)(status & 0x10) << 8;
    if (status & 0x0f)
        cause |= (uint32_t)(((status & 0x08) << 10) | ((status & 0x04) << 12) | ((status & 0x02) << 14)
            | ((status & 0x01) << 16));
    return cause;
}
#else
#define fpu_host_round(fcr31) set_rounding(fcr31)

M64P_FPU_INLINE void fpu_host_begin(uint32_t fcr31)
{
    set_rounding(fcr31);
#ifdef FE_INEXACT
    feclearexcept(FE_ALL_EXCEPT);
#endif
}

M64P_FPU_INLINE uint32_t fpu_host_end(void)
{
    uint32_t cause = 0;
#ifdef FE_INEXACT
    int raised = fetestexcept(FE_ALL_EXCEPT);
    if (raised & FE_INEXACT)   cause |= FCR31_CAUSE_INEXACT_BIT;
    if (raised & FE_UNDERFLOW) cause |= FCR31_CAUSE_UNDERFLOW_BIT;
    if (raised & FE_OVERFLOW)  cause |= FCR31_CAUSE_OVERFLOW_BIT;
    if (raised & FE_DIVBYZERO) cause |= FCR31_CAUSE_DIVBYZERO_BIT;
    if (raised & FE_INVALID)   cause |= FCR31_CAUSE_INVALIDOP_BIT;
#endif
    return cause;
}
#endif

/* a subnormal number or a NaN */
M64P_FPU_INLINE int fpu_odd_s(uint32_t bits)
{
    bits &= UINT32_C(0x7fffffff);
    return (bits - 1 < UINT32_C(0x007fffff)) | (bits > UINT32_C(0x7f800000));
}

M64P_FPU_INLINE int fpu_odd_d(uint64_t bits)
{
    bits &= UINT64_C(0x7fffffffffffffff);
    return (bits - 1 < UINT64_C(0x000fffffffffffff)) | (bits > UINT64_C(0x7ff0000000000000));
}

/* a NaN that is an invalid operation */
#define fpu_nan_s(bits) (((bits) & UINT32_C(0x7fc00000)) == UINT32_C(0x7fc00000))
#define fpu_nan_d(bits) (((bits) & UINT64_C(0x7ff8000000000000)) == UINT64_C(0x7ff8000000000000))

/* Ends an operation: sets the cause, and the flags unless it traps */
M64P_FPU_INLINE int fpu_end(uint32_t* fcr31, uint32_t cause)
{
    uint32_t fcr = (*fcr31 & ~FCR31_ALL_CAUSE_BITS) | cause;

    /* (a cause is five bits above its enable, and ten above its flag) */
    if (((cause >> 5) & fcr) | (cause & FCR31_CAUSE_UNIMPLOP_BIT))
    {
        *fcr31 = fcr;
        return 0;
    }

    *fcr31 = fcr | (cause >> 10);
    return 1;
}

M64P_FPU_INLINE int fpu_unimplemented(uint32_t* fcr31)
{
    return fpu_end(fcr31, FCR31_CAUSE_UNIMPLOP_BIT);
}

/* With an odd operand: @invalid if there is nothing worse than a NaN */
M64P_FPU_INLINE int fpu_odd_operand(uint32_t* fcr31, int invalid, uint64_t nan, int64_t* target)
{
    if (!fpu_end(fcr31, invalid ? FCR31_CAUSE_INVALIDOP_BIT : FCR31_CAUSE_UNIMPLOP_BIT))
        return 0;
    *target = (int64_t)nan;
    return 1;
}

#define FPU_INVALID(fmt, bits) (!fpu_odd_##fmt(bits) || fpu_nan_##fmt(bits))

/* What becomes of a result too small: 0 if it cannot be, 1 for zero, 2 for the
 * smallest number */
static int fpu_flush(uint32_t fcr31, int negative)
{
    if (!(fcr31 & FCR31_FLUSH_BIT) || (fcr31 & (FCR31_ENABLE_UNDERFLOW_BIT | FCR31_ENABLE_INEXACT_BIT)))
        return 0;
    return (fcr31 & 3) == (negative ? 3u : 2u) ? 2 : 1;
}

/* Results of more than an exact or inexact operation: of an error, too large
 * or too small */
#define FPU_ODD_RESULT(name, fmt, type, nan, sign, smallest) \
static int name(uint32_t* fcr31, uint32_t cause, type bits, int64_t* target) \
{ \
    if (cause & FCR31_CAUSE_INVALIDOP_BIT) \
        bits = nan; \
    else if ((cause & FCR31_CAUSE_UNDERFLOW_BIT) || fpu_odd_##fmt(bits)) \
    { \
        int flushed = fpu_flush(*fcr31, (bits & sign) != 0); \
        if (!flushed) \
            return fpu_unimplemented(fcr31); \
        bits = (bits & sign) | (flushed == 2 ? smallest : 0); \
        cause = FCR31_CAUSE_UNDERFLOW_BIT | FCR31_CAUSE_INEXACT_BIT; \
    } \
    if (!fpu_end(fcr31, cause)) \
        return 0; \
    *target = (int64_t)(uint64_t)bits; \
    return 1; \
}

FPU_ODD_RESULT(fpu_odd_result_s, s, uint32_t, FPU_NAN_S, UINT32_C(0x80000000), UINT32_C(0x00800000))
FPU_ODD_RESULT(fpu_odd_result_d, d, uint64_t, FPU_NAN_D, UINT64_C(0x8000000000000000), UINT64_C(0x0010000000000000))

M64P_FPU_INLINE float fpu_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

M64P_FPU_INLINE double fpu_double(uint64_t bits)
{
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

M64P_FPU_INLINE uint32_t fpu_bits_s(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

M64P_FPU_INLINE uint64_t fpu_bits_d(double value)
{
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

#define fpu_size_s(bits) ((bits) & UINT32_C(0x7fffffff))
#define fpu_size_d(bits) ((bits) & UINT64_C(0x7fffffffffffffff))

/* A number well inside the range: nothing overflowed or underflowed, and only
 * whether it is exact is left to tell */
#define fpu_plain_s(bits) (fpu_size_s(bits) - UINT32_C(0x01000000) < UINT32_C(0x7e000000))
#define fpu_plain_d(bits) (fpu_size_d(bits) - UINT64_C(0x0020000000000000) < UINT64_C(0x7fc0000000000000))

/* Whether @sum, rounded in any way, is @a + @b: then taking either away leaves
 * the other. (Taking the larger one away is exact in any case.) */
M64P_FPU_INLINE int fpu_is_sum(double sum, double a, double b)
{
    volatile double without_a = sum - a, without_b = sum - b;
    return (without_a == b) & (without_b == a);
}

/* Whether @product is @a * @b, given that it is within a unit of it. The low
 * bits of the product of the fractions are enough to see that. */
M64P_FPU_INLINE int fpu_is_product_s(uint32_t product, uint32_t a, uint32_t b)
{
    const uint32_t one = UINT32_C(0x00800000);
    int shift = 23 + 127 + (int)(fpu_size_s(product) >> 23) - (int)(fpu_size_s(a) >> 23) - (int)(fpu_size_s(b) >> 23);
    return (uint64_t)((a & (one - 1)) | one) * ((b & (one - 1)) | one)
        == (uint64_t)((product & (one - 1)) | one) << (shift & 63);
}

M64P_FPU_INLINE int fpu_is_product_d(uint64_t product, uint64_t a, uint64_t b)
{
    const uint64_t one = UINT64_C(0x0010000000000000);
    int shift = 52 + 1023 + (int)(fpu_size_d(product) >> 52) - (int)(fpu_size_d(a) >> 52) - (int)(fpu_size_d(b) >> 52);
    return ((a & (one - 1)) | one) * ((b & (one - 1)) | one) == ((product & (one - 1)) | one) << (shift & 63);
}

/* An operation of the host's on @a and maybe @b, of which @r are the bits.
 * Asking the host for its exceptions takes longer than the operation, so that
 * is left to results near the ends of the range. @exact is whether one well
 * inside it is exact, @zero whether a zero is. */
#define FPU_HOST_OPERATION(fmt, bits_type, to, expression, exact, zero) \
    volatile to result; \
    bits_type r; \
    uint32_t cause; \
    fpu_host_round(*fcr31); \
    result = expression; \
    r = fpu_bits_##fmt(result); \
    if (fpu_plain_##fmt(r)) \
        cause = (exact) ? 0 : FCR31_CAUSE_INEXACT_BIT; \
    else if (!fpu_size_##fmt(r) && (zero)) \
        cause = 0; \
    else \
    { \
        fpu_host_begin(*fcr31); \
        result = expression; \
        cause = fpu_host_end(); \
        r = fpu_bits_##fmt(result); \
        if ((cause & ~FCR31_CAUSE_INEXACT_BIT) | fpu_odd_##fmt(r)) \
            return fpu_odd_result_##fmt(fcr31, cause, r, target); \
    } \
    if (!fpu_end(fcr31, cause)) \
        return 0; \
    *target = (int64_t)(uint64_t)r; \
    return 1;

/* ADD, SUB, MUL and DIV */
#define FPU_ARITHMETIC(name, fmt, bits_type, type, load, nan, op, exact, zero) \
M64P_FPU_INLINE int name(uint32_t* fcr31, bits_type source1, bits_type source2, int64_t* target) \
{ \
    volatile type a = load(source1), b = load(source2); \
    if (fpu_odd_##fmt(source1) | fpu_odd_##fmt(source2)) \
        return fpu_odd_operand(fcr31, FPU_INVALID(fmt, source1) && FPU_INVALID(fmt, source2), nan, target); \
    { FPU_HOST_OPERATION(fmt, bits_type, type, a op b, exact, zero) } \
}

#define FPU_ARITHMETIC_S(name, op, exact, zero) \
    FPU_ARITHMETIC(name, s, uint32_t, float, fpu_float, FPU_NAN_S, op, exact, zero)
#define FPU_ARITHMETIC_D(name, op, exact, zero) \
    FPU_ARITHMETIC(name, d, uint64_t, double, fpu_double, FPU_NAN_D, op, exact, zero)

FPU_ARITHMETIC_S(fpu_add_s, +, fpu_is_sum(fpu_float(r), fpu_float(source1), fpu_float(source2)),
    fpu_size_s(source1) == fpu_size_s(source2))
FPU_ARITHMETIC_S(fpu_sub_s, -, fpu_is_sum(fpu_float(r), fpu_float(source1), -fpu_float(source2)),
    fpu_size_s(source1) == fpu_size_s(source2))
FPU_ARITHMETIC_S(fpu_mul_s, *, fpu_is_product_s(r, source1, source2), !fpu_size_s(source1) || !fpu_size_s(source2))
FPU_ARITHMETIC_S(fpu_div_s, /, fpu_is_product_s(source1, r, source2), !fpu_size_s(source1))
FPU_ARITHMETIC_D(fpu_add_d, +, fpu_is_sum(fpu_double(r), fpu_double(source1), fpu_double(source2)),
    fpu_size_d(source1) == fpu_size_d(source2))
FPU_ARITHMETIC_D(fpu_sub_d, -, fpu_is_sum(fpu_double(r), fpu_double(source1), -fpu_double(source2)),
    fpu_size_d(source1) == fpu_size_d(source2))
FPU_ARITHMETIC_D(fpu_mul_d, *, fpu_is_product_d(r, source1, source2), !fpu_size_d(source1) || !fpu_size_d(source2))
FPU_ARITHMETIC_D(fpu_div_d, /, fpu_is_product_d(source1, r, source2), !fpu_size_d(source1))

/* SQRT and CVT.S.D */
M64P_FPU_INLINE int fpu_sqrt_s(uint32_t* fcr31, uint32_t source, int64_t* target)
{
    volatile float a = fpu_float(source);
    if (fpu_odd_s(source))
        return fpu_odd_operand(fcr31, fpu_nan_s(source), FPU_NAN_S, target);
    { FPU_HOST_OPERATION(s, uint32_t, float, sqrtf(a), fpu_is_product_s(source, r, r), 1) }
}

M64P_FPU_INLINE int fpu_sqrt_d(uint32_t* fcr31, uint64_t source, int64_t* target)
{
    volatile double a = fpu_double(source);
    if (fpu_odd_d(source))
        return fpu_odd_operand(fcr31, fpu_nan_d(source), FPU_NAN_D, target);
    { FPU_HOST_OPERATION(d, uint64_t, double, sqrt(a), fpu_is_product_d(source, r, r), 1) }
}

M64P_FPU_INLINE int fpu_cvt_s_d(uint32_t* fcr31, uint64_t source, int64_t* target)
{
    volatile double a = fpu_double(source);
    if (fpu_odd_d(source))
        return fpu_odd_operand(fcr31, fpu_nan_d(source), FPU_NAN_S, target);
    { FPU_HOST_OPERATION(s, uint32_t, float, (float)a, fpu_bits_d((double)fpu_float(r)) == source,
        !fpu_size_d(source)) }
}

/* 64-bit integers of up to 56 bits to floating point, rounded as the host is set
 * to. Hosts of 32 bits have no instruction for it, and their compilers' own
 * functions need not mind the rounding mode. */
#if UINTPTR_MAX > UINT32_C(0xffffffff)
#define fpu_long_to_s(value) ((float)(value))
#define fpu_long_to_d(value) ((double)(value))
#else
M64P_FPU_INLINE double fpu_long_to_d(int64_t value)
{
    /* (rounding down, a zero that is a sum is negative) */
    return value ? (double)(int32_t)(value >> 32) * 4294967296.0 + (double)(uint32_t)value : 0.0;
}

M64P_FPU_INLINE float fpu_long_to_s(int64_t value)
{
    /* what a double has no room for only matters in being there */
    if ((uint64_t)value + (UINT64_C(1) << 53) > (UINT64_C(1) << 54))
        value = (value & ~INT64_C(3)) | ((value & 3) ? 4 : 0);
    return (float)fpu_long_to_d(value);
}
#endif

/* CVT from an integer: not from one of more than 56 bits */
M64P_FPU_INLINE int fpu_cvt_s_w(uint32_t* fcr31, uint32_t source, int64_t* target)
{
    volatile int32_t a = (int32_t)source;
    FPU_HOST_OPERATION(s, uint32_t, float, (float)a, (int64_t)fpu_float(r) == (int32_t)source, 1)
}

M64P_FPU_INLINE int fpu_cvt_s_l(uint32_t* fcr31, uint64_t source, int64_t* target)
{
    volatile int64_t a = (int64_t)source;
    if (source + (UINT64_C(1) << 55) >= (UINT64_C(1) << 56))
        return fpu_unimplemented(fcr31);
    { FPU_HOST_OPERATION(s, uint32_t, float, fpu_long_to_s(a), (int64_t)fpu_float(r) == (int64_t)source, 1) }
}

M64P_FPU_INLINE int fpu_cvt_d_l(uint32_t* fcr31, uint64_t source, int64_t* target)
{
    volatile int64_t a = (int64_t)source;
    if (source + (UINT64_C(1) << 55) >= (UINT64_C(1) << 56))
        return fpu_unimplemented(fcr31);
    { FPU_HOST_OPERATION(d, uint64_t, double, fpu_long_to_d(a), (int64_t)fpu_double(r) == (int64_t)source, 1) }
}

/* (these are always exact) */
M64P_FPU_INLINE int fpu_cvt_d_w(uint32_t* fcr31, uint32_t source, int64_t* target)
{
    double value = (double)(int32_t)source;
    memcpy(target, &value, sizeof(value));
    return fpu_end(fcr31, 0);
}

M64P_FPU_INLINE int fpu_cvt_d_s(uint32_t* fcr31, uint32_t source, int64_t* target)
{
    double value;
    if (fpu_odd_s(source))
        return fpu_odd_operand(fcr31, fpu_nan_s(source), FPU_NAN_D, target);
    value = (double)fpu_float(source);
    memcpy(target, &value, sizeof(value));
    return fpu_end(fcr31, 0);
}

/* ABS and NEG are arithmetic: they clear the cause, and mind their operand */
#define FPU_SIGN(name, fmt, type, nan, expression) \
M64P_FPU_INLINE int name(uint32_t* fcr31, type source, int64_t* target) \
{ \
    if (fpu_odd_##fmt(source)) \
        return fpu_odd_operand(fcr31, fpu_nan_##fmt(source), nan, target); \
    *target = (int64_t)(uint64_t)(expression); \
    return fpu_end(fcr31, 0); \
}

FPU_SIGN(fpu_abs_s, s, uint32_t, FPU_NAN_S, source & UINT32_C(0x7fffffff))
FPU_SIGN(fpu_neg_s, s, uint32_t, FPU_NAN_S, source ^ UINT32_C(0x80000000))
FPU_SIGN(fpu_abs_d, d, uint64_t, FPU_NAN_D, source & UINT64_C(0x7fffffffffffffff))
FPU_SIGN(fpu_neg_d, d, uint64_t, FPU_NAN_D, source ^ UINT64_C(0x8000000000000000))

/* MOV is not, and moves all 64 bits whatever the format */
M64P_FPU_INLINE int fpu_mov(uint64_t source, int64_t* target)
{
    *target = (int64_t)source;
    return 1;
}

/* To an integer: -1, 0 or 1 to add to the truncated value, given what was cut
 * off and whether the value is odd. No rounding of the host's is involved. */
M64P_FPU_INLINE int fpu_round_step(double rest, int odd, uint32_t mode)
{
    switch (mode)
    {
    case 0:
        if (rest > 0.5 || (rest == 0.5 && odd)) return 1;
        if (rest < -0.5 || (rest == -0.5 && odd)) return -1;
        return 0;
    case 2:  return rest > 0.0;
    case 3:  return -(rest < 0.0);
    default: return 0;
    }
}

M64P_FPU_INLINE int fpu_to_w(uint32_t* fcr31, double value, uint32_t mode, int64_t* target)
{
    double rest;
    int64_t whole;

    if (!(value < 2147483648.0 && value > -2147483649.0))
        return fpu_unimplemented(fcr31);
    whole = (int64_t)value;
    rest = value - (double)whole;
    whole += fpu_round_step(rest, (int)(whole & 1), mode);
    if (whole != (int32_t)whole)
        return fpu_unimplemented(fcr31);
    if (!fpu_end(fcr31, rest != 0.0 ? FCR31_CAUSE_INEXACT_BIT : 0))
        return 0;
    *target = (int64_t)(uint64_t)(uint32_t)whole;
    return 1;
}

M64P_FPU_INLINE int fpu_to_l(uint32_t* fcr31, double value, uint32_t mode, int64_t* target)
{
    double rest;
    int64_t whole;

    if (!(value < 9007199254740992.0 && value > -9007199254740992.0))
        return fpu_unimplemented(fcr31);
    whole = (int64_t)value;
    rest = value - (double)whole;
    if (!fpu_end(fcr31, rest != 0.0 ? FCR31_CAUSE_INEXACT_BIT : 0))
        return 0;
    *target = whole + fpu_round_step(rest, (int)(whole & 1), mode);
    return 1;
}

#define FPU_TO_INTEGER(name, fmt, bits_type, load, convert) \
M64P_FPU_INLINE int name(uint32_t* fcr31, uint32_t mode, bits_type source, int64_t* target) \
{ \
    return fpu_odd_##fmt(source) \
        ? fpu_unimplemented(fcr31) \
        : convert(fcr31, (double)load(source), mode & 3, target); \
}

FPU_TO_INTEGER(fpu_to_w_s, s, uint32_t, fpu_float, fpu_to_w)
FPU_TO_INTEGER(fpu_to_w_d, d, uint64_t, fpu_double, fpu_to_w)
FPU_TO_INTEGER(fpu_to_l_s, s, uint32_t, fpu_float, fpu_to_l)
FPU_TO_INTEGER(fpu_to_l_d, d, uint64_t, fpu_double, fpu_to_l)

/* C.cond, @cond being the low bits of the instruction: 1 for unordered, 2 for
 * equal, 4 for less than, 8 for any NaN to be invalid. Subnormal numbers are
 * compared like others. A trap leaves the condition alone too. */
M64P_FPU_INLINE int fpu_condition(uint32_t* fcr31, int holds)
{
    *fcr31 = (*fcr31 & ~(FCR31_ALL_CAUSE_BITS | FCR31_CMP_BIT)) | (holds ? FCR31_CMP_BIT : 0);
    return 1;
}

M64P_FPU_INLINE int fpu_unordered(uint32_t* fcr31, uint32_t cond, int invalid)
{
    if (!fpu_end(fcr31, invalid ? FCR31_CAUSE_INVALIDOP_BIT : 0))
        return 0;
    *fcr31 = (*fcr31 & ~FCR31_CMP_BIT) | ((cond & 1) ? FCR31_CMP_BIT : 0);
    return 1;
}

M64P_FPU_INLINE int fpu_compare_s(uint32_t* fcr31, uint32_t cond, uint32_t source1, uint32_t source2)
{
    int32_t a = (int32_t)(source1 & UINT32_C(0x7fffffff)), b = (int32_t)(source2 & UINT32_C(0x7fffffff));

    if (a > INT32_C(0x7f800000) || b > INT32_C(0x7f800000))
        return fpu_unordered(fcr31, cond, (cond & 8) || fpu_nan_s(source1) || fpu_nan_s(source2));

    if (source1 >> 31) a = -a;
    if (source2 >> 31) b = -b;
    return fpu_condition(fcr31, ((cond & 4) && a < b) || ((cond & 2) && a == b));
}

M64P_FPU_INLINE int fpu_compare_d(uint32_t* fcr31, uint32_t cond, uint64_t source1, uint64_t source2)
{
    int64_t a = (int64_t)(source1 & UINT64_C(0x7fffffffffffffff));
    int64_t b = (int64_t)(source2 & UINT64_C(0x7fffffffffffffff));

    if (a > INT64_C(0x7ff0000000000000) || b > INT64_C(0x7ff0000000000000))
        return fpu_unordered(fcr31, cond, (cond & 8) || fpu_nan_d(source1) || fpu_nan_d(source2));

    if (source1 >> 63) a = -a;
    if (source2 >> 63) b = -b;
    return fpu_condition(fcr31, ((cond & 4) && a < b) || ((cond & 2) && a == b));
}

#endif /* M64P_DEVICE_R4300_VR4300_FPU_H */
