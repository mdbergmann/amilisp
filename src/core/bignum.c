/*
 * bignum.c — Arbitrary-precision integer arithmetic
 *
 * 16-bit limbs, little-endian order.
 * Multiplication inner loop uses only uint32_t intermediates.
 * All results normalized: demoted to fixnum when they fit.
 */

#include "bignum.h"
#include "ratio.h"
#include "float.h"
#include "mem.h"
#include "symbol.h"
#include "package.h"
#include "error.h"
#include "vm.h"
#include "../platform/platform.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

/* ================================================================
 * Internal helpers on raw limb arrays
 * ================================================================ */

/* Compare magnitudes: returns -1, 0, +1 */
static int bignum_compare_mag(const uint16_t *a, uint32_t a_len,
                               const uint16_t *b, uint32_t b_len)
{
    uint32_t i;
    if (a_len != b_len)
        return a_len > b_len ? 1 : -1;
    for (i = a_len; i > 0; i--) {
        if (a[i-1] != b[i-1])
            return a[i-1] > b[i-1] ? 1 : -1;
    }
    return 0;
}

/* Unsigned addition: result must have space for max(a_len, b_len) + 1 limbs.
 * Returns number of result limbs. */
static uint32_t bignum_add_mag(const uint16_t *a, uint32_t a_len,
                                const uint16_t *b, uint32_t b_len,
                                uint16_t *result)
{
    uint32_t i, max_len;
    uint32_t carry = 0;

    /* Ensure a is longer */
    if (a_len < b_len) {
        const uint16_t *tmp = a; a = b; b = tmp;
        { uint32_t t = a_len; a_len = b_len; b_len = t; }
    }
    max_len = a_len;

    for (i = 0; i < b_len; i++) {
        uint32_t sum = (uint32_t)a[i] + (uint32_t)b[i] + carry;
        result[i] = (uint16_t)(sum & 0xFFFF);
        carry = sum >> 16;
    }
    for (; i < a_len; i++) {
        uint32_t sum = (uint32_t)a[i] + carry;
        result[i] = (uint16_t)(sum & 0xFFFF);
        carry = sum >> 16;
    }
    if (carry) {
        result[max_len] = (uint16_t)carry;
        return max_len + 1;
    }
    return max_len;
}

/* Unsigned subtraction: a >= b required. Returns number of result limbs. */
static uint32_t bignum_sub_mag(const uint16_t *a, uint32_t a_len,
                                const uint16_t *b, uint32_t b_len,
                                uint16_t *result)
{
    uint32_t i;
    uint32_t borrow = 0;

    for (i = 0; i < b_len; i++) {
        uint32_t diff = (uint32_t)a[i] - (uint32_t)b[i] - borrow;
        result[i] = (uint16_t)(diff & 0xFFFF);
        borrow = (diff >> 16) & 1;
    }
    for (; i < a_len; i++) {
        uint32_t diff = (uint32_t)a[i] - borrow;
        result[i] = (uint16_t)(diff & 0xFFFF);
        borrow = (diff >> 16) & 1;
    }
    /* Strip leading zeros */
    while (a_len > 1 && result[a_len - 1] == 0)
        a_len--;
    return a_len;
}

/* Schoolbook multiplication: result must have space for a_len + b_len limbs.
 * Returns number of result limbs (normalized). */
static uint32_t bignum_mul_mag(const uint16_t *a, uint32_t a_len,
                                const uint16_t *b, uint32_t b_len,
                                uint16_t *result)
{
    uint32_t i, j;
    uint32_t r_len = a_len + b_len;

    memset(result, 0, r_len * sizeof(uint16_t));

    for (i = 0; i < a_len; i++) {
        uint32_t carry = 0;
        for (j = 0; j < b_len; j++) {
            uint32_t prod = (uint32_t)a[i] * (uint32_t)b[j]
                          + (uint32_t)result[i + j] + carry;
            result[i + j] = (uint16_t)(prod & 0xFFFF);
            carry = prod >> 16;
        }
        result[i + b_len] += (uint16_t)carry;
    }

    /* Strip leading zeros */
    while (r_len > 1 && result[r_len - 1] == 0)
        r_len--;
    return r_len;
}

/* Limbs of a fixnum's magnitude. */
#ifdef CL_OBJ64
#define FIX_LIMBS 4
#else
#define FIX_LIMBS 2
#endif

/* Multiply a magnitude by a single small multiplier m (a fixnum's
 * magnitude: 1 <= m <= 2^30, 2^62 under CL_OBJ64) in ONE pass, straight into result[0..r_len).
 * r_len must cover the product: the caller sizes it from the operands'
 * bit lengths, so the final carry always fits.  This is the shape of
 * (* bignum fixnum) -- factorial, digit accumulation in the reader and
 * printer -- where the general N x M path would pack, zero, multiply,
 * unpack and copy. */
#ifdef __SIZEOF_INT128__
__extension__ typedef unsigned __int128 cl_uint128;
#elif defined(CL_OBJ64)
#error "CL_OBJ64 needs a compiler with a 128-bit integer type"
#endif

/* Holds (2^32-1) * m + carry. */
#ifdef CL_OBJ64
typedef cl_uint128 cl_mulprod;
#else
typedef uint64_t cl_mulprod;
#endif

static void bignum_mul_small(const uint16_t *a, uint32_t a_len, CL_UFix m,
                             uint16_t *result, uint32_t r_len)
{
    uint32_t i = 0;
#if defined(PLATFORM_POSIX) || defined(PLATFORM_WIN32)
    /* 64-bit hosts: several limbs per step (2^32 * 2^30 + carry fits a
     * uint64_t, 2^64 * 2^30 + carry a 128-bit product). */
    uint64_t carry = 0;
#ifdef __SIZEOF_INT128__
    /* Four limbs per step where the compiler has a 128-bit product: the
     * loop is one carry chain, so halving the steps halves the time. */
    for (; i + 3 < a_len; i += 4) {
        uint64_t x = (uint64_t)a[i] | ((uint64_t)a[i + 1] << 16)
                   | ((uint64_t)a[i + 2] << 32) | ((uint64_t)a[i + 3] << 48);
        cl_uint128 prod = (cl_uint128)x * m + carry;
        uint64_t lo = (uint64_t)prod;
        result[i]     = (uint16_t)(lo & 0xFFFF);
        result[i + 1] = (uint16_t)((lo >> 16) & 0xFFFF);
        result[i + 2] = (uint16_t)((lo >> 32) & 0xFFFF);
        result[i + 3] = (uint16_t)(lo >> 48);
        carry = (uint64_t)(prod >> 64);
    }
#endif
    for (; i + 1 < a_len; i += 2) {
        cl_mulprod prod = (cl_mulprod)((uint32_t)a[i] | ((uint32_t)a[i + 1] << 16))
                          * m + carry;
        result[i]     = (uint16_t)(prod & 0xFFFF);
        result[i + 1] = (uint16_t)((prod >> 16) & 0xFFFF);
        carry = (uint64_t)(prod >> 32);
    }
    if (i < a_len) {
        cl_mulprod prod = (cl_mulprod)a[i] * m + carry;
        result[i++] = (uint16_t)(prod & 0xFFFF);
        carry = (uint64_t)(prod >> 16);
    }
#else
    /* 68020: 16x16->32 multiplies only, no 64-bit arithmetic.  With
     * m = mh:ml the carry stays below 2^31:
     *   p0    = a*ml + carry.lo          <= 0xFFFF*0xFFFF + 0xFFFF
     *   carry = a*mh + carry.hi + p0.hi  <= 0xFFFF*0x4000 + 2*0xFFFF */
    uint32_t ml = m & 0xFFFF, mh = m >> 16;
    uint32_t carry = 0;
    if (mh == 0) {
        for (; i < a_len; i++) {
            uint32_t prod = (uint32_t)a[i] * ml + carry;
            result[i] = (uint16_t)(prod & 0xFFFF);
            carry = prod >> 16;
        }
    } else {
        for (; i < a_len; i++) {
            uint32_t x = a[i];
            uint32_t p0 = x * ml + (carry & 0xFFFF);
            result[i] = (uint16_t)(p0 & 0xFFFF);
            carry = x * mh + (carry >> 16) + (p0 >> 16);
        }
    }
#endif
    for (; i < r_len; i++) {
        result[i] = (uint16_t)(carry & 0xFFFF);
        carry >>= 16;
    }
}

/* Number of significant bits in v (0 for v == 0). */
static uint32_t bit_length32(uint32_t v)
{
#if defined(__GNUC__)
    return v ? 32u - (uint32_t)__builtin_clz(v) : 0;   /* bfffo on 68020 */
#else
    uint32_t n = 0;
    while (v) { n++; v >>= 1; }
    return n;
#endif
}

/* The same for a fixnum's magnitude. */
#ifdef CL_OBJ64
static uint32_t bit_length_fix(CL_UFix v)
{
    return v ? 64u - (uint32_t)__builtin_clzll(v) : 0;
}
#else
#define bit_length_fix(v) bit_length32(v)
#endif

#if defined(PLATFORM_POSIX) || defined(PLATFORM_WIN32)
/* ================================================================
 * 32-bit limb operations for 64-bit hosts.
 * On 64-bit hosts, uint64_t intermediates are native — using 32-bit
 * limbs halves the limb count and gives ~4x speedup for multiplication.
 * The CL_Bignum heap format stays 16-bit; we pack/unpack at boundaries.
 * ================================================================ */

/* Pack 16-bit limbs into 32-bit limbs (pairs).  Returns number of 32-bit limbs. */
static uint32_t pack_16_to_32(const uint16_t *src, uint32_t n16, uint32_t *dst)
{
    uint32_t n32 = (n16 + 1) / 2;
    uint32_t i;
    for (i = 0; i < n16 / 2; i++)
        dst[i] = (uint32_t)src[2*i] | ((uint32_t)src[2*i+1] << 16);
    if (n16 & 1)
        dst[n32 - 1] = (uint32_t)src[n16 - 1];
    return n32;
}

/* Unpack 32-bit limbs back to 16-bit limbs.  Returns number of 16-bit limbs. */
static uint32_t unpack_32_to_16(const uint32_t *src, uint32_t n32, uint16_t *dst)
{
    uint32_t i;
    uint32_t n16 = n32 * 2;
    for (i = 0; i < n32; i++) {
        dst[2*i]     = (uint16_t)(src[i] & 0xFFFF);
        dst[2*i + 1] = (uint16_t)(src[i] >> 16);
    }
    /* Strip trailing zero limbs */
    while (n16 > 1 && dst[n16 - 1] == 0)
        n16--;
    return n16;
}

/* Schoolbook multiplication with 32-bit limbs and 64-bit intermediates */
static uint32_t bignum_mul_mag32(const uint32_t *a, uint32_t a_len,
                                  const uint32_t *b, uint32_t b_len,
                                  uint32_t *result)
{
    uint32_t i, j;
    uint32_t r_len = a_len + b_len;

    memset(result, 0, r_len * sizeof(uint32_t));

    for (i = 0; i < a_len; i++) {
        uint64_t carry = 0;
        for (j = 0; j < b_len; j++) {
            uint64_t prod = (uint64_t)a[i] * (uint64_t)b[j]
                          + (uint64_t)result[i + j] + carry;
            result[i + j] = (uint32_t)(prod & 0xFFFFFFFFULL);
            carry = prod >> 32;
        }
        result[i + b_len] += (uint32_t)carry;
    }

    while (r_len > 1 && result[r_len - 1] == 0)
        r_len--;
    return r_len;
}
#endif /* PLATFORM_POSIX */

/* Single-limb division: divide a[a_len] by d (uint16_t).
 * Quotient in quot, returns remainder. */
static uint16_t bignum_div_single(const uint16_t *a, uint32_t a_len,
                                   uint16_t d, uint16_t *quot)
{
    uint32_t i;
    uint32_t rem = 0;

    for (i = a_len; i > 0; i--) {
        uint32_t cur = (rem << 16) | (uint32_t)a[i - 1];
        quot[i - 1] = (uint16_t)(cur / d);
        rem = cur % d;
    }
    return (uint16_t)rem;
}

/* Multi-limb division (Knuth Algorithm D, simplified).
 * Computes quotient and remainder: a / b.
 * quot must have space for a_len - b_len + 1 limbs.
 * rem must have space for b_len limbs.
 * Returns quotient length (normalized). */
static uint32_t bignum_divmod(const uint16_t *a, uint32_t a_len,
                               const uint16_t *b, uint32_t b_len,
                               uint16_t *quot, uint16_t *rem)
{
    uint32_t q_len;

    /* Single-limb divisor: use fast path */
    if (b_len == 1) {
        uint16_t r;
        q_len = a_len;
        r = bignum_div_single(a, a_len, b[0], quot);
        rem[0] = r;
        while (q_len > 1 && quot[q_len - 1] == 0)
            q_len--;
        return q_len;
    }

    /* Multi-limb: Knuth Algorithm D */
    {
        /* Normalize: shift so that b's top limb has high bit set */
        uint16_t *u, *v;
        uint32_t n = b_len, m = a_len - b_len;
        uint32_t shift = 0;
        uint16_t bh = b[b_len - 1];
        uint32_t i, j;

        while (bh < 0x8000) { bh <<= 1; shift++; }

        /* Normalized copies: stack buffers for the common sizes, the heap
         * above them.  (Until 2026-09 anything past 256 / 128 limbs — a
         * dividend of 4,096 bits or a divisor above 2,048 — silently
         * returned quotient 0; tests/test_bignum.c divmod_*_bits.) */
        {
            uint16_t u_buf[256], v_buf[128];
            uint16_t *u_heap = NULL, *v_heap = NULL;
            if (a_len + 1 > 256)
                u = u_heap = (uint16_t *)platform_alloc((a_len + 1) * sizeof(uint16_t));
            else
                u = u_buf;
            if (b_len > 128)
                v = v_heap = (uint16_t *)platform_alloc(b_len * sizeof(uint16_t));
            else
                v = v_buf;

            /* Shift b left by 'shift' bits */
            {
                uint32_t carry = 0;
                for (i = 0; i < n; i++) {
                    uint32_t val = ((uint32_t)b[i] << shift) | carry;
                    v[i] = (uint16_t)(val & 0xFFFF);
                    carry = val >> 16;
                }
            }

            /* Shift a left by 'shift' bits */
            {
                uint32_t carry = 0;
                for (i = 0; i < a_len; i++) {
                    uint32_t val = ((uint32_t)a[i] << shift) | carry;
                    u[i] = (uint16_t)(val & 0xFFFF);
                    carry = val >> 16;
                }
                u[a_len] = (uint16_t)carry;
            }

            memset(quot, 0, (m + 1) * sizeof(uint16_t));

            for (j = m + 1; j > 0; j--) {
                uint32_t qhat, rhat;
                uint32_t idx = j - 1;  /* current quotient digit index */

                /* Estimate qhat */
                {
                    uint32_t u_hi = ((uint32_t)u[idx + n] << 16) | (uint32_t)u[idx + n - 1];
                    qhat = u_hi / (uint32_t)v[n - 1];
                    rhat = u_hi % (uint32_t)v[n - 1];
                }

                /* Refine qhat */
                while (qhat >= 0x10000 ||
                       (n >= 2 && qhat * (uint32_t)v[n - 2] >
                        ((rhat << 16) | (uint32_t)u[idx + n - 2]))) {
                    qhat--;
                    rhat += (uint32_t)v[n - 1];
                    if (rhat >= 0x10000) break;
                }

                /* Multiply and subtract */
                {
                    uint32_t carry2 = 0;
                    int32_t borrow2 = 0;
                    for (i = 0; i < n; i++) {
                        uint32_t prod = qhat * (uint32_t)v[i] + carry2;
                        carry2 = prod >> 16;
                        {
                            int32_t diff = (int32_t)(uint32_t)u[idx + i]
                                         - (int32_t)(prod & 0xFFFF) + borrow2;
                            u[idx + i] = (uint16_t)(diff & 0xFFFF);
                            borrow2 = diff >> 16;
                            if (borrow2 < -1) borrow2 = -1;
                        }
                    }
                    {
                        int32_t diff = (int32_t)(uint32_t)u[idx + n]
                                     - (int32_t)carry2 + borrow2;
                        u[idx + n] = (uint16_t)(diff & 0xFFFF);
                        borrow2 = diff >> 16;
                    }

                    quot[idx] = (uint16_t)qhat;

                    /* If negative, add back */
                    if (borrow2 < 0) {
                        uint32_t carry3 = 0;
                        quot[idx]--;
                        for (i = 0; i < n; i++) {
                            uint32_t sum = (uint32_t)u[idx + i] + (uint32_t)v[i] + carry3;
                            u[idx + i] = (uint16_t)(sum & 0xFFFF);
                            carry3 = sum >> 16;
                        }
                        u[idx + n] += (uint16_t)carry3;
                    }
                }
            }

            /* Un-shift remainder */
            if (shift > 0) {
                uint32_t carry = 0;
                for (i = n; i > 0; i--) {
                    uint32_t val = ((uint32_t)u[i-1]) | (carry << 16);
                    rem[i-1] = (uint16_t)(val >> shift);
                    carry = u[i-1] & (uint16_t)((1u << shift) - 1);
                }
            } else {
                memcpy(rem, u, n * sizeof(uint16_t));
            }

            if (u_heap) platform_free(u_heap);
            if (v_heap) platform_free(v_heap);
        }

        q_len = m + 1;
        while (q_len > 1 && quot[q_len - 1] == 0)
            q_len--;
        return q_len;
    }
}

/* ================================================================
 * Bignum ↔ fixnum conversion and normalization
 * ================================================================ */

/* Convert fixnum or bignum to bignum limbs.
 * Returns a pointer to the bignum's limbs and sets *len and *sign.
 * For fixnums, stores limbs in tmp_buf (which must have FIX_LIMBS elements). */
static const uint16_t *to_limbs(CL_Obj obj, uint32_t *len, uint32_t *sign,
                                 uint16_t *tmp_buf)
{
    if (CL_FIXNUM_P(obj)) {
        CL_Fix val = CL_FIXNUM_VAL(obj);
        CL_UFix uval;
        if (val < 0) {
            *sign = 1;
            uval = (CL_UFix)(-val);
        } else {
            *sign = 0;
            uval = (CL_UFix)val;
        }
        tmp_buf[0] = (uint16_t)(uval & 0xFFFF);
#ifdef CL_OBJ64
        tmp_buf[1] = (uint16_t)((uval >> 16) & 0xFFFF);
        tmp_buf[2] = (uint16_t)((uval >> 32) & 0xFFFF);
        tmp_buf[3] = (uint16_t)(uval >> 48);
        *len = (bit_length_fix(uval | 1) + 15) / 16;
#else
        tmp_buf[1] = (uint16_t)(uval >> 16);
        *len = (tmp_buf[1] != 0) ? 2 : (tmp_buf[0] != 0 ? 1 : 1);
#endif
        return tmp_buf;
    } else {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
        *len = bn->length;
        *sign = bn->sign;
        return bn->limbs;
    }
}

CL_Obj cl_bignum_normalize(CL_Obj obj)
{
    CL_Bignum *bn;
    uint32_t len;
    CL_UFix val;
    CL_Fix sval;

    if (!CL_BIGNUM_P(obj)) return obj;

    bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
    len = bn->length;

    /* Strip leading zero limbs */
    while (len > 1 && bn->limbs[len - 1] == 0)
        len--;
    bn->length = len;

    /* Check if fits in fixnum */
    if (len == 1) {
        val = bn->limbs[0];
    } else if (len == 2) {
        val = (uint32_t)bn->limbs[0] | ((uint32_t)bn->limbs[1] << 16);
#ifdef CL_OBJ64
    } else if (len <= 4) {
        val = (uint64_t)bn->limbs[0] | ((uint64_t)bn->limbs[1] << 16)
            | ((uint64_t)bn->limbs[2] << 32)
            | (len == 4 ? (uint64_t)bn->limbs[3] << 48 : 0);
#endif
    } else {
        return obj;  /* Too large for fixnum */
    }

    /* Zero is always positive fixnum */
    if (val == 0) return CL_MAKE_FIXNUM(0);

    if (bn->sign == 0) {
        /* Positive: must fit in CL_FIXNUM_MAX */
        if (val <= (CL_UFix)CL_FIXNUM_MAX)
            return CL_MAKE_FIXNUM((CL_Fix)val);
    } else {
        /* Negative: must fit in -CL_FIXNUM_MIN */
        if (val <= CL_FIXNUM_MIN_MAG) {
            sval = -(CL_Fix)val;
            return CL_MAKE_FIXNUM(sval);
        }
    }
    return obj;
}

/* Create an integer from a one-word magnitude + sign (0 = non-negative).
 * The one place the FIX_LIMBS layout is built; the public int32/uint32
 * constructors are thin wrappers.  Returns a fixnum when the value fits. */
static CL_Obj bignum_from_mag(CL_UFix val, uint32_t sign)
{
    CL_Obj obj;
    CL_Bignum *bn;

    if (val == 0) return CL_MAKE_FIXNUM(0);

    /* Check if fits in fixnum */
    if (sign == 0 && val <= (CL_UFix)CL_FIXNUM_MAX)
        return CL_MAKE_FIXNUM((CL_Fix)val);
    if (sign == 1 && val <= CL_FIXNUM_MIN_MAG)
        return CL_MAKE_FIXNUM(-(CL_Fix)val);

    obj = cl_make_bignum(FIX_LIMBS, sign);
    bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
    bn->limbs[0] = (uint16_t)(val & 0xFFFF);
#ifdef CL_OBJ64
    bn->limbs[1] = (uint16_t)((val >> 16) & 0xFFFF);
    bn->limbs[2] = (uint16_t)((val >> 32) & 0xFFFF);
    bn->limbs[3] = (uint16_t)(val >> 48);
#else
    bn->limbs[1] = (uint16_t)(val >> 16);
#endif
    return cl_bignum_normalize(obj);
}

CL_Obj cl_bignum_from_int32(int32_t val)
{
    uint32_t sign = val < 0 ? 1 : 0;
    uint32_t uval = val < 0 ? 0u - (uint32_t)val : (uint32_t)val;
    return bignum_from_mag(uval, sign);
}

/* Create a bignum from unsigned 32-bit value (public, sign=0) */
CL_Obj cl_bignum_from_uint32(uint32_t val)
{
    return bignum_from_mag(val, 0);
}

/* Build a bignum from limb array, normalize */
static CL_Obj bignum_from_limbs(const uint16_t *limbs, uint32_t len,
                                 uint32_t sign)
{
    CL_Obj obj;
    CL_Bignum *bn;

    /* Strip leading zeros */
    while (len > 1 && limbs[len - 1] == 0)
        len--;

    /* Zero? */
    if (len == 1 && limbs[0] == 0)
        return CL_MAKE_FIXNUM(0);

    obj = cl_make_bignum(len, sign);
    bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
    memcpy(bn->limbs, limbs, len * sizeof(uint16_t));
    return cl_bignum_normalize(obj);
}

/* ================================================================
 * Comparison
 * ================================================================ */

int cl_bignum_equal(CL_Obj a, CL_Obj b)
{
    CL_Bignum *ba, *bb;
    uint32_t i;

    if (!CL_BIGNUM_P(a) || !CL_BIGNUM_P(b)) return 0;

    ba = (CL_Bignum *)CL_OBJ_TO_PTR(a);
    bb = (CL_Bignum *)CL_OBJ_TO_PTR(b);

    if (ba->sign != bb->sign) return 0;
    if (ba->length != bb->length) return 0;
    for (i = 0; i < ba->length; i++) {
        if (ba->limbs[i] != bb->limbs[i]) return 0;
    }
    return 1;
}

uint32_t cl_bignum_hash(CL_Obj obj)
{
    CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
    uint32_t h = 0;
    uint32_t i;

    /* Hash sign */
    h = ((h << 5) | (h >> 27)) ^ bn->sign;

    /* Hash limbs — rotate-XOR (no multiply, fast on 68020) */
    for (i = 0; i < bn->length; i++) {
        h = ((h << 5) | (h >> 27)) ^ bn->limbs[i];
    }
    return h;
}

/* ================================================================
 * Arithmetic dispatch
 * ================================================================ */

/* Ensure integer type, signal error if not */
static void check_integer(CL_Obj obj, const char *op)
{
    if (!CL_FIXNUM_P(obj) && !CL_BIGNUM_P(obj))
        cl_error(CL_ERR_TYPE, "%s: not an integer", op);
}

/* Coerce a real number to match the float kind of a "template" — used by
 * complex canonicalization to apply the rule of float contagion (CLHS
 * 12.1.5.3.1).  After complex arithmetic, if either component is a float,
 * both must be the same float type. */
static CL_Obj coerce_real_to_float(CL_Obj part, int want_double)
{
    if (want_double) {
        if (CL_DOUBLE_FLOAT_P(part)) return part;
        return cl_make_double_float(cl_to_double(part));
    }
    if (CL_SINGLE_FLOAT_P(part)) return part;
    return cl_make_single_float((float)cl_to_double(part));
}

/* Build a canonical complex (or real) from two computed components.
 * Applies float contagion + CLHS 12.1.5.3 canonicalization (complex with
 * rational integer-zero imag becomes the real part). */
static CL_Obj make_complex_canonical(CL_Obj re, CL_Obj im)
{
    int re_dbl = CL_DOUBLE_FLOAT_P(re), im_dbl = CL_DOUBLE_FLOAT_P(im);
    int re_sgl = CL_SINGLE_FLOAT_P(re), im_sgl = CL_SINGLE_FLOAT_P(im);
    int want_double = re_dbl || im_dbl;
    int want_single = !want_double && (re_sgl || im_sgl);

    if (want_double || want_single) {
        CL_GC_PROTECT(re);
        CL_GC_PROTECT(im);
        re = coerce_real_to_float(re, want_double);
        im = coerce_real_to_float(im, want_double);
        CL_GC_UNPROTECT(2);
    }

    /* Per CLHS 12.1.5.3 — only canonicalize when imag is rational
     * integer-zero.  A float zero imag part stays complex. */
    if (CL_FIXNUM_P(im) && CL_FIXNUM_VAL(im) == 0)
        return re;
    return cl_make_complex(re, im);
}

/* Extract real/imag parts of x.  Reals look like x + 0i. */
static void complex_parts(CL_Obj x, CL_Obj *re, CL_Obj *im)
{
    if (CL_COMPLEX_P(x)) {
        CL_Complex *cx = (CL_Complex *)CL_OBJ_TO_PTR(x);
        *re = cx->realpart;
        *im = cx->imagpart;
    } else {
        *re = x;
        *im = CL_MAKE_FIXNUM(0);
    }
}

/* Cold integer add/sub tail, shared by cl_arith_add / cl_arith_sub.
 * Both operands are integers that reached the bignum path (not two fixnums
 * whose result fits).  `subtract` negates b's sign first, so subtraction is
 * "add with b negated" — the magnitude combine below is then identical.
 * GC-safe: al/bl (which may point into a's/b's arena limbs) are fully
 * consumed by the non-allocating bignum_{add,sub}_mag before the allocating
 * bignum_from_limbs runs, so no stale-offset window opens. */
static CL_Obj bignum_addsub(CL_Obj a, CL_Obj b, int subtract)
{
    uint16_t ta[FIX_LIMBS], tb[FIX_LIMBS];
    uint32_t a_len, b_len, a_sign, b_sign;
    const uint16_t *al, *bl;
    uint16_t result_stack[256];
    uint16_t *result;
    uint32_t r_len, max_len;
    int heap_result = 0;
    CL_Obj res;

    al = to_limbs(a, &a_len, &a_sign, ta);
    bl = to_limbs(b, &b_len, &b_sign, tb);

    if (subtract)
        b_sign = b_sign ? 0 : 1;  /* subtract = add with b's sign flipped */

    max_len = (a_len > b_len ? a_len : b_len) + 1;
    if (max_len <= 256) {
        result = result_stack;
    } else {
        result = (uint16_t *)platform_alloc(max_len * sizeof(uint16_t));
        heap_result = 1;
    }

    if (a_sign == b_sign) {
        /* Same sign: add magnitudes */
        r_len = bignum_add_mag(al, a_len, bl, b_len, result);
        res = bignum_from_limbs(result, r_len, a_sign);
    } else {
        /* Different signs: subtract smaller magnitude from larger */
        int cmp = bignum_compare_mag(al, a_len, bl, b_len);
        if (cmp == 0) {
            if (heap_result) platform_free(result);
            return CL_MAKE_FIXNUM(0);
        }
        if (cmp > 0) {
            r_len = bignum_sub_mag(al, a_len, bl, b_len, result);
            res = bignum_from_limbs(result, r_len, a_sign);
        } else {
            r_len = bignum_sub_mag(bl, b_len, al, a_len, result);
            res = bignum_from_limbs(result, r_len, b_sign);
        }
    }
    if (heap_result) platform_free(result);
    return res;
}

CL_Obj cl_arith_add(CL_Obj a, CL_Obj b)
{
    /* Complex path: compute components, recurse for each, canonicalize.
     * Must come before float/ratio paths since those don't recognize
     * complex operands. */
    if (CL_COMPLEX_P(a) || CL_COMPLEX_P(b)) {
        CL_Obj a_re, a_im, b_re, b_im, new_re, new_im;
        complex_parts(a, &a_re, &a_im);
        complex_parts(b, &b_re, &b_im);
        CL_GC_PROTECT(a_re); CL_GC_PROTECT(a_im);
        CL_GC_PROTECT(b_re); CL_GC_PROTECT(b_im);
        new_re = cl_arith_add(a_re, b_re);
        CL_GC_PROTECT(new_re);
        new_im = cl_arith_add(a_im, b_im);
        CL_GC_UNPROTECT(5);
        return make_complex_canonical(new_re, new_im);
    }

    /* Float path: either operand is float → float result */
    if (CL_FLOATP(a) || CL_FLOATP(b))
        return cl_float_add(a, b);

    /* Ratio path: either operand is ratio → ratio result */
    if (CL_RATIO_P(a) || CL_RATIO_P(b))
        return cl_ratio_add(a, b);

    /* Fast path: both fixnums */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
        CL_Fix sum = va + vb;
        if (sum >= CL_FIXNUM_MIN && sum <= CL_FIXNUM_MAX)
            return CL_MAKE_FIXNUM(sum);
        /* Overflow: fall through to bignum path */
    }

    return bignum_addsub(a, b, 0);
}

CL_Obj cl_arith_sub(CL_Obj a, CL_Obj b)
{
    /* Complex path */
    if (CL_COMPLEX_P(a) || CL_COMPLEX_P(b)) {
        CL_Obj a_re, a_im, b_re, b_im, new_re, new_im;
        complex_parts(a, &a_re, &a_im);
        complex_parts(b, &b_re, &b_im);
        CL_GC_PROTECT(a_re); CL_GC_PROTECT(a_im);
        CL_GC_PROTECT(b_re); CL_GC_PROTECT(b_im);
        new_re = cl_arith_sub(a_re, b_re);
        CL_GC_PROTECT(new_re);
        new_im = cl_arith_sub(a_im, b_im);
        CL_GC_UNPROTECT(5);
        return make_complex_canonical(new_re, new_im);
    }

    /* Float path */
    if (CL_FLOATP(a) || CL_FLOATP(b))
        return cl_float_sub(a, b);

    /* Ratio path */
    if (CL_RATIO_P(a) || CL_RATIO_P(b))
        return cl_ratio_sub(a, b);

    /* Fast path: both fixnums */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
        CL_Fix diff = va - vb;
        if (diff >= CL_FIXNUM_MIN && diff <= CL_FIXNUM_MAX)
            return CL_MAKE_FIXNUM(diff);
    }

    return bignum_addsub(a, b, 1);
}

CL_Obj cl_arith_mul(CL_Obj a, CL_Obj b)
{
    /* Complex path: (a+bi)(c+di) = (ac - bd) + (ad + bc)i */
    if (CL_COMPLEX_P(a) || CL_COMPLEX_P(b)) {
        CL_Obj a_re, a_im, b_re, b_im;
        CL_Obj ac = CL_NIL, bd = CL_NIL, ad = CL_NIL, bc = CL_NIL;
        CL_Obj new_re = CL_NIL, new_im = CL_NIL;
        complex_parts(a, &a_re, &a_im);
        complex_parts(b, &b_re, &b_im);
        CL_GC_PROTECT(a_re); CL_GC_PROTECT(a_im);
        CL_GC_PROTECT(b_re); CL_GC_PROTECT(b_im);
        CL_GC_PROTECT(ac); CL_GC_PROTECT(bd);
        CL_GC_PROTECT(ad); CL_GC_PROTECT(bc);
        CL_GC_PROTECT(new_re);
        ac = cl_arith_mul(a_re, b_re);
        bd = cl_arith_mul(a_im, b_im);
        new_re = cl_arith_sub(ac, bd);
        ad = cl_arith_mul(a_re, b_im);
        bc = cl_arith_mul(a_im, b_re);
        new_im = cl_arith_add(ad, bc);
        CL_GC_UNPROTECT(9);
        return make_complex_canonical(new_re, new_im);
    }

    /* Float path */
    if (CL_FLOATP(a) || CL_FLOATP(b))
        return cl_float_mul(a, b);

    /* Ratio path */
    if (CL_RATIO_P(a) || CL_RATIO_P(b))
        return cl_ratio_mul(a, b);

    /* Fast path: both fixnums, check for overflow */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
#ifdef CL_OBJ64
        CL_Fix prod;
        if (!__builtin_mul_overflow(va, vb, &prod) &&
            prod >= CL_FIXNUM_MIN && prod <= CL_FIXNUM_MAX)
            return CL_MAKE_FIXNUM(prod);
        goto bignum_mul;
#else
        /* Use wider intermediate to detect overflow */
        uint32_t ua, ub;
        uint32_t prod_lo;
        int neg;

        if (va == 0 || vb == 0) return CL_MAKE_FIXNUM(0);
        if (va == 1) return b;
        if (vb == 1) return a;

        /* Compute 32x32 → check if fits in 31 bits */
        neg = (va < 0) != (vb < 0);
        ua = va < 0 ? (uint32_t)(-va) : (uint32_t)va;
        ub = vb < 0 ? (uint32_t)(-vb) : (uint32_t)vb;

        /* 32x32 -> 64 with overflow detection using 16x16 partials.
         * Product = a_lo*b_lo + (a_hi*b_lo + a_lo*b_hi) << 16
         *         + a_hi*b_hi << 32. Need it to fit in uint32; bail to
         * the bignum path otherwise. */
        {
            uint32_t a_hi = ua >> 16, a_lo = ua & 0xFFFF;
            uint32_t b_hi = ub >> 16, b_lo = ub & 0xFFFF;
            uint32_t cross;

            /* Both have high parts: product is at least 2^32. */
            if (a_hi && b_hi) goto bignum_mul;

            /* Exactly one of a_hi / b_hi is non-zero, so the cross term is
             * a single 16x16 multiply. */
            cross = a_hi ? a_hi * b_lo : a_lo * b_hi;

            /* Cross term must fit in 16 bits or the shift loses bits. */
            if (cross > 0xFFFF) goto bignum_mul;

            prod_lo = a_lo * b_lo;

            /* Adding (cross << 16) to prod_lo overflows 32 bits when the
             * high half of the sum (prod_lo high half + cross) exceeds
             * 0xFFFF. Without this check, the addition silently wraps
             * mod 2^32 — e.g. (* 28639 151017) returned 30008567 instead
             * of 4324975863. */
            if ((prod_lo >> 16) + cross > 0xFFFF) goto bignum_mul;
            prod_lo += cross << 16;

            /* Check fixnum range */
            if (!neg && prod_lo <= (uint32_t)CL_FIXNUM_MAX)
                return CL_MAKE_FIXNUM((CL_Fix)prod_lo);
            if (neg && prod_lo <= (uint32_t)0x40000000u)
                return CL_MAKE_FIXNUM(-(int32_t)prod_lo);

            /* Fits in uint32_t but not fixnum */
            return bignum_from_mag(prod_lo, neg ? 1 : 0);
        }
#endif
    }

bignum_mul:
    /* Bignum x fixnum: one pass into the result object itself. */
    if (CL_FIXNUM_P(a) != CL_FIXNUM_P(b)) {
        CL_Obj big = CL_FIXNUM_P(a) ? b : a;
        CL_Fix v = CL_FIXNUM_VAL(CL_FIXNUM_P(a) ? a : b);
        CL_UFix m = v < 0 ? (CL_UFix)(-v) : (CL_UFix)v;
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(big);
        uint32_t a_len = bn->length;
        uint32_t r_sign = bn->sign ^ (v < 0 ? 1u : 0u);
        uint32_t r_len;
        CL_Obj res;
        CL_Bignum *rn;

        if (m == 0) return CL_MAKE_FIXNUM(0);
        if (v == 1) return big;

        /* The product has bits(a)+bits(m) bits, or one fewer: at most
         * one limb over, which the normalize below strips. */
        r_len = ((a_len - 1) * 16 + bit_length32(bn->limbs[a_len - 1])
                 + bit_length_fix(m) + 15) / 16;

        CL_GC_PROTECT(big);
        res = cl_make_bignum(r_len, r_sign);
        CL_GC_UNPROTECT(1);
        bn = (CL_Bignum *)CL_OBJ_TO_PTR(big);   /* may have moved */
        rn = (CL_Bignum *)CL_OBJ_TO_PTR(res);
        bignum_mul_small(bn->limbs, a_len, m, rn->limbs, r_len);
        return cl_bignum_normalize(res);
    }

    {
        uint16_t ta[FIX_LIMBS], tb[FIX_LIMBS];
        uint32_t a_len, b_len, a_sign, b_sign;
        const uint16_t *al, *bl;
        uint32_t r_sign;

        al = to_limbs(a, &a_len, &a_sign, ta);
        bl = to_limbs(b, &b_len, &b_sign, tb);

        /* Check for zero */
        if (a_len == 1 && al[0] == 0) return CL_MAKE_FIXNUM(0);
        if (b_len == 1 && bl[0] == 0) return CL_MAKE_FIXNUM(0);

        r_sign = a_sign ^ b_sign;

#if defined(PLATFORM_POSIX) || defined(PLATFORM_WIN32)
        /* 32-bit limb fast path: pack 16→32, multiply with uint64_t, unpack */
        {
            uint32_t a32_len = (a_len + 1) / 2;
            uint32_t b32_len = (b_len + 1) / 2;
            uint32_t r32_max = a32_len + b32_len;
            uint32_t r32_len;

            /* Use stack buffers for small operands, heap for large */
            if (r32_max <= 256) {
                uint32_t a32[256], b32[256], r32[256];
                uint16_t r16[512];
                uint32_t r16_len;

                a32_len = pack_16_to_32(al, a_len, a32);
                b32_len = pack_16_to_32(bl, b_len, b32);
                r32_len = bignum_mul_mag32(a32, a32_len, b32, b32_len, r32);
                r16_len = unpack_32_to_16(r32, r32_len, r16);
                return bignum_from_limbs(r16, r16_len, r_sign);
            } else {
                uint32_t *ha32 = (uint32_t *)platform_alloc(a32_len * sizeof(uint32_t));
                uint32_t *hb32 = (uint32_t *)platform_alloc(b32_len * sizeof(uint32_t));
                uint32_t *hr32;
                uint16_t *hr16;
                uint32_t r16_len;
                CL_Obj res;

                a32_len = pack_16_to_32(al, a_len, ha32);
                b32_len = pack_16_to_32(bl, b_len, hb32);
                hr32 = (uint32_t *)platform_alloc(r32_max * sizeof(uint32_t));
                r32_len = bignum_mul_mag32(ha32, a32_len, hb32, b32_len, hr32);
                platform_free(ha32);
                platform_free(hb32);

                hr16 = (uint16_t *)platform_alloc(r32_len * 2 * sizeof(uint16_t));
                r16_len = unpack_32_to_16(hr32, r32_len, hr16);
                platform_free(hr32);

                res = bignum_from_limbs(hr16, r16_len, r_sign);
                platform_free(hr16);
                return res;
            }
        }
#else
        /* 16-bit limb path (Amiga / 68020) */
        {
            uint16_t result[256];
            uint32_t r_len;

            if (a_len + b_len > 256) {
                uint16_t *heap_result = (uint16_t *)platform_alloc((a_len + b_len) * sizeof(uint16_t));
                CL_Obj res;
                r_len = bignum_mul_mag(al, a_len, bl, b_len, heap_result);
                res = bignum_from_limbs(heap_result, r_len, r_sign);
                platform_free(heap_result);
                return res;
            }

            r_len = bignum_mul_mag(al, a_len, bl, b_len, result);
            return bignum_from_limbs(result, r_len, r_sign);
        }
#endif
    }
}

/* Unified division dispatcher.  Handles complex via the conjugate trick:
 *   (a+bi)/(c+di) = ((ac+bd) + (bc-ad)i) / (c² + d²)
 * Real-only paths route to cl_float_div / cl_ratio_div as before. */
CL_Obj cl_arith_div(CL_Obj a, CL_Obj b)
{
    if (CL_COMPLEX_P(a) || CL_COMPLEX_P(b)) {
        CL_Obj a_re, a_im, b_re, b_im;
        CL_Obj c2 = CL_NIL, d2 = CL_NIL, denom = CL_NIL;
        CL_Obj ac = CL_NIL, bd = CL_NIL, bc = CL_NIL, ad = CL_NIL;
        CL_Obj re_num = CL_NIL, im_num = CL_NIL;
        CL_Obj new_re = CL_NIL, new_im = CL_NIL;

        complex_parts(a, &a_re, &a_im);
        complex_parts(b, &b_re, &b_im);

        if (cl_arith_zerop(b_re) && cl_arith_zerop(b_im))
            cl_error(CL_ERR_DIVZERO, "Division by zero");

        CL_GC_PROTECT(a_re); CL_GC_PROTECT(a_im);
        CL_GC_PROTECT(b_re); CL_GC_PROTECT(b_im);
        CL_GC_PROTECT(c2); CL_GC_PROTECT(d2); CL_GC_PROTECT(denom);
        CL_GC_PROTECT(ac); CL_GC_PROTECT(bd);
        CL_GC_PROTECT(bc); CL_GC_PROTECT(ad);
        CL_GC_PROTECT(re_num); CL_GC_PROTECT(im_num);
        CL_GC_PROTECT(new_re);

        c2 = cl_arith_mul(b_re, b_re);
        d2 = cl_arith_mul(b_im, b_im);
        denom = cl_arith_add(c2, d2);
        ac = cl_arith_mul(a_re, b_re);
        bd = cl_arith_mul(a_im, b_im);
        re_num = cl_arith_add(ac, bd);
        bc = cl_arith_mul(a_im, b_re);
        ad = cl_arith_mul(a_re, b_im);
        im_num = cl_arith_sub(bc, ad);

        if (CL_FLOATP(re_num) || CL_FLOATP(denom))
            new_re = cl_float_div(re_num, denom);
        else
            new_re = cl_ratio_div(re_num, denom);
        if (CL_FLOATP(im_num) || CL_FLOATP(denom))
            new_im = cl_float_div(im_num, denom);
        else
            new_im = cl_ratio_div(im_num, denom);

        CL_GC_UNPROTECT(14);
        return make_complex_canonical(new_re, new_im);
    }

    if (CL_FLOATP(a) || CL_FLOATP(b))
        return cl_float_div(a, b);
    return cl_ratio_div(a, b);
}

CL_Obj cl_arith_truncate(CL_Obj a, CL_Obj b)
{
    check_integer(b, "TRUNCATE");

    /* Fast path: both fixnums */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
        if (vb == 0) cl_error(CL_ERR_DIVZERO, "Division by zero");
        /* The one quotient out of range: CL_FIXNUM_MIN / -1. */
        if (vb == -1) return cl_arith_negate(a);
        return CL_MAKE_FIXNUM(va / vb);  /* C truncation toward zero */
    }

    {
        uint16_t ta[FIX_LIMBS], tb[FIX_LIMBS];
        uint32_t a_len, b_len, a_sign, b_sign, r_sign;
        const uint16_t *al, *bl;
        uint16_t quot_stack[256], rem_stack[256];
        uint16_t *quot, *rem;
        uint32_t q_len;
        int heap_bufs = 0;

        al = to_limbs(a, &a_len, &a_sign, ta);
        bl = to_limbs(b, &b_len, &b_sign, tb);

        /* Check for division by zero */
        if (b_len == 1 && bl[0] == 0)
            cl_error(CL_ERR_DIVZERO, "Division by zero");

        /* If |a| < |b|, quotient is 0 */
        if (bignum_compare_mag(al, a_len, bl, b_len) < 0)
            return CL_MAKE_FIXNUM(0);

        if (a_len > 256) {
            quot = (uint16_t *)platform_alloc(a_len * sizeof(uint16_t));
            rem = (uint16_t *)platform_alloc(a_len * sizeof(uint16_t));
            heap_bufs = 1;
        } else {
            quot = quot_stack;
            rem = rem_stack;
        }

        q_len = bignum_divmod(al, a_len, bl, b_len, quot, rem);
        r_sign = a_sign ^ b_sign;
        {
            CL_Obj res = bignum_from_limbs(quot, q_len, r_sign);
            if (heap_bufs) { platform_free(quot); platform_free(rem); }
            return res;
        }
    }
}

CL_Obj cl_arith_mod(CL_Obj a, CL_Obj b)
{
    CL_Obj rem_obj;

    check_integer(b, "MOD");

    /* Fast path: both fixnums */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
        CL_Fix r;
        if (vb == 0) cl_error(CL_ERR_DIVZERO, "Division by zero");
        r = va % vb;
        /* CL mod: result has same sign as divisor */
        if (r != 0 && ((r < 0) != (vb < 0)))
            r += vb;
        return CL_MAKE_FIXNUM(r);
    }

    {
        uint16_t ta[FIX_LIMBS], tb[FIX_LIMBS];
        uint32_t a_len, b_len, a_sign, b_sign;
        const uint16_t *al, *bl;
        uint16_t quot_stack[256], rem_stack[256];
        uint16_t *quot, *rem;
        uint32_t rem_len;
        int rem_is_zero;
        int heap_bufs = 0;

        /* b is read (sign check + cl_arith_add) after bignum_from_limbs
         * below can compact — keep it forwarded. */
        CL_GC_PROTECT(b);

        al = to_limbs(a, &a_len, &a_sign, ta);
        bl = to_limbs(b, &b_len, &b_sign, tb);

        if (b_len == 1 && bl[0] == 0)
            cl_error(CL_ERR_DIVZERO, "Division by zero");

        /* If |a| < |b|, remainder is a (with sign of a) */
        if (bignum_compare_mag(al, a_len, bl, b_len) < 0) {
            rem_obj = a;
        } else {
            if (a_len > 256) {
                quot = (uint16_t *)platform_alloc(a_len * sizeof(uint16_t));
                rem = (uint16_t *)platform_alloc(a_len * sizeof(uint16_t));
                heap_bufs = 1;
            } else {
                quot = quot_stack;
                rem = rem_stack;
            }
            bignum_divmod(al, a_len, bl, b_len, quot, rem);
            /* Find actual remainder length */
            rem_len = b_len;
            while (rem_len > 1 && rem[rem_len - 1] == 0)
                rem_len--;
            rem_obj = bignum_from_limbs(rem, rem_len, a_sign);
            if (heap_bufs) { platform_free(quot); platform_free(rem); }
        }

        /* CL mod: result has same sign as divisor.
         * If rem != 0 and signs differ, adjust: rem = rem + b */
        rem_is_zero = CL_FIXNUM_P(rem_obj) && CL_FIXNUM_VAL(rem_obj) == 0;
        if (!rem_is_zero) {
            /* Check sign mismatch */
            int rem_neg = CL_FIXNUM_P(rem_obj) ? CL_FIXNUM_VAL(rem_obj) < 0
                          : ((CL_Bignum *)CL_OBJ_TO_PTR(rem_obj))->sign;
            int b_neg = CL_FIXNUM_P(b) ? CL_FIXNUM_VAL(b) < 0
                        : ((CL_Bignum *)CL_OBJ_TO_PTR(b))->sign != 0;
            if (rem_neg != b_neg) {
                rem_obj = cl_arith_add(rem_obj, b);
            }
        }

        CL_GC_UNPROTECT(1);
        return rem_obj;
    }
}

CL_Obj cl_arith_negate(CL_Obj a)
{
    if (CL_COMPLEX_P(a)) {
        CL_Complex *ca = (CL_Complex *)CL_OBJ_TO_PTR(a);
        CL_Obj re = ca->realpart, im = ca->imagpart, nr, ni;
        CL_GC_PROTECT(re);
        CL_GC_PROTECT(im);
        nr = cl_arith_negate(re);
        CL_GC_PROTECT(nr);
        ni = cl_arith_negate(im);
        CL_GC_UNPROTECT(3);
        return make_complex_canonical(nr, ni);
    }

    if (CL_FLOATP(a))
        return cl_float_negate(a);

    if (CL_RATIO_P(a))
        return cl_ratio_negate(a);

    if (CL_FIXNUM_P(a)) {
        CL_Fix val = CL_FIXNUM_VAL(a);
        /* CL_FIXNUM_MIN negated overflows fixnum range */
        if (val == CL_FIXNUM_MIN)
            return bignum_from_mag(CL_FIXNUM_MIN_MAG, 0);
        return CL_MAKE_FIXNUM(-val);
    }
    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(a);
        uint16_t len = bn->length;
        uint16_t sign = bn->sign ? 0 : 1;
        CL_Obj result;
        CL_Bignum *rbn;
        CL_GC_PROTECT(a);
        result = cl_make_bignum(len, sign);
        bn = (CL_Bignum *)CL_OBJ_TO_PTR(a);
        rbn = (CL_Bignum *)CL_OBJ_TO_PTR(result);
        memcpy(rbn->limbs, bn->limbs, len * sizeof(uint16_t));
        CL_GC_UNPROTECT(1);
        return cl_bignum_normalize(result);
    }
}

CL_Obj cl_arith_abs(CL_Obj a)
{
    /* Complex: |z| = sqrt(re² + im²).  Returns exact integer when both
     * components are integers and the sum is a perfect square; otherwise
     * a double-float (matches SBCL).  Crashed before this path was added
     * because to_limbs() was called on a complex header. */
    if (CL_COMPLEX_P(a)) {
        CL_Complex *cx = (CL_Complex *)CL_OBJ_TO_PTR(a);
        CL_Obj re = cx->realpart, im = cx->imagpart;

        if (CL_FLOATP(re) || CL_FLOATP(im)) {
            double r = cl_to_double(re), i = cl_to_double(im);
            double m = sqrt(r * r + i * i);
            int want_double = CL_DOUBLE_FLOAT_P(re) || CL_DOUBLE_FLOAT_P(im);
            return want_double ? cl_make_double_float(m)
                               : cl_make_single_float((float)m);
        }

        {
            CL_Obj sq_re = CL_NIL, sq_im = CL_NIL, sum = CL_NIL;
            CL_GC_PROTECT(re); CL_GC_PROTECT(im);
            CL_GC_PROTECT(sq_re); CL_GC_PROTECT(sq_im); CL_GC_PROTECT(sum);
            sq_re = cl_arith_mul(re, re);
            sq_im = cl_arith_mul(im, im);
            sum   = cl_arith_add(sq_re, sq_im);

            if (CL_INTEGER_P(sum)) {
                CL_Obj isq = cl_arith_isqrt(sum);
                CL_Obj isq_sq;
                CL_GC_PROTECT(isq);
                isq_sq = cl_arith_mul(isq, isq);
                if (cl_arith_compare(isq_sq, sum) == 0) {
                    CL_GC_UNPROTECT(6);
                    return isq;
                }
                CL_GC_UNPROTECT(1);
            }

            {
                double m = sqrt(cl_to_double(sum));
                CL_GC_UNPROTECT(5);
                return cl_make_double_float(m);
            }
        }
    }

    if (CL_FLOATP(a)) {
        double v = cl_to_double(a);
        if (v < 0.0) v = -v;
        if (CL_DOUBLE_FLOAT_P(a))
            return cl_make_double_float(v);
        return cl_make_single_float((float)v);
    }

    if (CL_RATIO_P(a))
        return cl_ratio_abs(a);

    if (CL_FIXNUM_P(a)) {
        CL_Fix val = CL_FIXNUM_VAL(a);
        if (val == CL_FIXNUM_MIN)
            return bignum_from_mag(CL_FIXNUM_MIN_MAG, 0);
        return CL_MAKE_FIXNUM(val < 0 ? -val : val);
    }
    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(a);
        if (bn->sign == 0) return a;
        {
            uint16_t len = bn->length;
            CL_Obj result;
            CL_Bignum *rbn;
            CL_GC_PROTECT(a);
            result = cl_make_bignum(len, 0);
            bn = (CL_Bignum *)CL_OBJ_TO_PTR(a);
            rbn = (CL_Bignum *)CL_OBJ_TO_PTR(result);
            memcpy(rbn->limbs, bn->limbs, len * sizeof(uint16_t));
            CL_GC_UNPROTECT(1);
            return result;
        }
    }
}

int cl_arith_compare(CL_Obj a, CL_Obj b)
{
    /* Float path */
    if (CL_FLOATP(a) || CL_FLOATP(b))
        return cl_float_compare(a, b);

    /* Ratio path */
    if (CL_RATIO_P(a) || CL_RATIO_P(b))
        return cl_ratio_compare(a, b);

    /* Fast path: both fixnums */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
        CL_Fix va = CL_FIXNUM_VAL(a);
        CL_Fix vb = CL_FIXNUM_VAL(b);
        if (va < vb) return -1;
        if (va > vb) return 1;
        return 0;
    }

    {
        uint16_t ta[FIX_LIMBS], tb[FIX_LIMBS];
        uint32_t a_len, b_len, a_sign, b_sign;
        const uint16_t *al, *bl;

        al = to_limbs(a, &a_len, &a_sign, ta);
        bl = to_limbs(b, &b_len, &b_sign, tb);

        /* Different signs */
        if (a_sign != b_sign) {
            /* Check for zero */
            int a_zero = (a_len == 1 && al[0] == 0);
            int b_zero = (b_len == 1 && bl[0] == 0);
            if (a_zero && b_zero) return 0;
            return a_sign ? -1 : 1;
        }

        /* Same sign: compare magnitudes */
        {
            int cmp = bignum_compare_mag(al, a_len, bl, b_len);
            if (a_sign) cmp = -cmp;  /* Negative: reverse order */
            return cmp;
        }
    }
}

int cl_numeric_equal(CL_Obj a, CL_Obj b)
{
    int ac = CL_COMPLEX_P(a);
    int bc = CL_COMPLEX_P(b);
    if (!ac && !bc)
        return cl_arith_compare(a, b) == 0;
    if (ac && bc) {
        CL_Complex *ca = (CL_Complex *)CL_OBJ_TO_PTR(a);
        CL_Complex *cb = (CL_Complex *)CL_OBJ_TO_PTR(b);
        /* Snapshot the imagparts before the realpart compare — it
         * allocates for ratio/bignum parts, which would leave ca/cb
         * dangling for the second field read. */
        CL_Obj ai = ca->imagpart;
        CL_Obj bi = cb->imagpart;
        int req;
        CL_GC_PROTECT(ai);
        CL_GC_PROTECT(bi);
        req = cl_arith_compare(ca->realpart, cb->realpart) == 0;
        req = req && cl_arith_compare(ai, bi) == 0;
        CL_GC_UNPROTECT(2);
        return req;
    }
    if (ac) {
        CL_Complex *ca = (CL_Complex *)CL_OBJ_TO_PTR(a);
        return cl_arith_zerop(ca->imagpart) &&
               cl_arith_compare(ca->realpart, b) == 0;
    } else {
        CL_Complex *cb = (CL_Complex *)CL_OBJ_TO_PTR(b);
        return cl_arith_zerop(cb->imagpart) &&
               cl_arith_compare(a, cb->realpart) == 0;
    }
}

/* --- Numbers as EQUALP hash-table keys (allocation-free) --- */

/* |d| = (hi:lo) * 2^exp, exactly.  d must be finite. */
static void double_parts(double d, uint32_t *hi, uint32_t *lo, int *exp)
{
    union { double d; uint64_t u; } u;
    int e;
    u.d = d;
    *lo = (uint32_t)u.u;
    *hi = (uint32_t)(u.u >> 32);
    e = (int)((*hi >> 20) & 0x7FF);
    *hi &= 0xFFFFFu;
    if (e == 0)
        e = 1;                  /* zero or subnormal: no implicit bit */
    else
        *hi |= 0x100000u;
    *exp = e - 1075;
}

/* The 16 bits of (hi:lo) that start at bit OFF; OFF may lie outside. */
static uint32_t bits16_at(uint32_t hi, uint32_t lo, int32_t off)
{
    if (off <= -16 || off >= 64) return 0;
    if (off < 0)   return (lo << -off) & 0xFFFFu;
    if (off == 0)  return lo & 0xFFFFu;
    if (off >= 32) return (hi >> (off - 32)) & 0xFFFFu;
    return ((lo >> off) | (hi << (32 - off))) & 0xFFFFu;
}

/* |n| == (hi:lo) * 2^shift, for an integer n. */
static int integer_mag_is(CL_Obj n, uint32_t hi, uint32_t lo, int32_t shift)
{
    uint16_t tmp[FIX_LIMBS];
    uint32_t len, sign, i;
    const uint16_t *limbs = to_limbs(n, &len, &sign, tmp);
    int32_t off = -shift;
    for (i = 0; i < len; i++, off += 16)
        if (limbs[i] != bits16_at(hi, lo, off)) return 0;
    for (; off < 64; off += 16)
        if (bits16_at(hi, lo, off) != 0) return 0;
    return 1;
}

static int real_key_equal(CL_Obj a, CL_Obj b)
{
    double d;
    uint32_t hi, lo;
    int e;

    if (a == b) return 1;
    if (CL_FLOATP(b)) {
        if (CL_FLOATP(a)) return cl_to_double(a) == cl_to_double(b);
        { CL_Obj t = a; a = b; b = t; }
    }
    if (!CL_FLOATP(a)) {
        /* Rationals are canonical: = means same type, same parts. */
        if (CL_BIGNUM_P(a)) return cl_bignum_equal(a, b);
        if (CL_RATIO_P(a) && CL_RATIO_P(b)) {
            CL_Ratio *ra = (CL_Ratio *)CL_OBJ_TO_PTR(a);
            CL_Ratio *rb = (CL_Ratio *)CL_OBJ_TO_PTR(b);
            return real_key_equal(ra->numerator, rb->numerator) &&
                   real_key_equal(ra->denominator, rb->denominator);
        }
        return 0;               /* fixnums: a == b above */
    }

    /* Float a against rational b. */
    d = cl_to_double(a);
#ifdef CL_OBJ64
    /* Exact: a 63-bit integer need not have a double of its own. */
    if (CL_FIXNUM_P(b))
        return CL_DOUBLE_IN_FIXNUM_RANGE(d) && (double)(CL_Fix)d == d &&
               (CL_Fix)d == CL_FIXNUM_VAL(b);
#else
    if (CL_FIXNUM_P(b)) return d == (double)CL_FIXNUM_VAL(b);
#endif
    if (d == 0.0 || d != d || isinf(d)) return 0;
    double_parts(d, &hi, &lo, &e);
    if (CL_BIGNUM_P(b)) {
        if ((d < 0.0) != (((CL_Bignum *)CL_OBJ_TO_PTR(b))->sign != 0)) return 0;
    }
    while ((lo & 1u) == 0) {    /* odd mantissa: d is an integer iff e >= 0 */
        lo = (lo >> 1) | (hi << 31);
        hi >>= 1;
        e++;
    }
    if (CL_BIGNUM_P(b))
        return e >= 0 && integer_mag_is(b, hi, lo, e);
    {
        CL_Ratio *r = (CL_Ratio *)CL_OBJ_TO_PTR(b);
        int neg = CL_FIXNUM_P(r->numerator)
            ? CL_FIXNUM_VAL(r->numerator) < 0
            : ((CL_Bignum *)CL_OBJ_TO_PTR(r->numerator))->sign != 0;
        return e < 0 && (d < 0.0) == neg &&
               integer_mag_is(r->numerator, hi, lo, 0) &&
               integer_mag_is(r->denominator, 0, 1, -e);
    }
}

int cl_numeric_key_equal(CL_Obj a, CL_Obj b)
{
    CL_Obj ai = CL_MAKE_FIXNUM(0), bi = CL_MAKE_FIXNUM(0);
    if (CL_COMPLEX_P(a)) {
        CL_Complex *c = (CL_Complex *)CL_OBJ_TO_PTR(a);
        a = c->realpart; ai = c->imagpart;
    }
    if (CL_COMPLEX_P(b)) {
        CL_Complex *c = (CL_Complex *)CL_OBJ_TO_PTR(b);
        b = c->realpart; bi = c->imagpart;
    }
    return real_key_equal(a, b) && real_key_equal(ai, bi);
}

/* The hash is the value modulo the Mersenne prime 2^31-1.  Multiplying by a
 * power of two is a 31-bit rotation there, so an integer, a float
 * (mantissa * 2^e) and a ratio over a power of two reach the same residue
 * without a multiplication or a division.  No float equals any other ratio;
 * those keep cl_ratio_hash. */
#define KEY_MOD 0x7FFFFFFFu

static uint32_t key_rot(uint32_t x, uint32_t s)     /* x < 2^31, s < 31 */
{
    return s == 0 ? x : (((x << s) & KEY_MOD) | (x >> (31 - s)));
}

static uint32_t key_add(uint32_t x, uint32_t y)     /* x, y <= KEY_MOD */
{
    x += y;
    x = (x & KEY_MOD) + (x >> 31);
    return x >= KEY_MOD ? x - KEY_MOD : x;
}

static uint32_t integer_residue(CL_Obj n)
{
    uint16_t tmp[FIX_LIMBS];
    uint32_t len, sign, r = 0;
    const uint16_t *limbs = to_limbs(n, &len, &sign, tmp);
    while (len > 0)
        r = key_add(key_rot(r, 16), limbs[--len]);
    return sign && r != 0 ? KEY_MOD - r : r;
}

/* log2 of a positive integer that is a power of two, else -1. */
static int32_t integer_log2(CL_Obj n)
{
    uint16_t tmp[FIX_LIMBS];
    uint32_t len, sign, i, top;
    int32_t k;
    const uint16_t *limbs = to_limbs(n, &len, &sign, tmp);
    top = limbs[len - 1];
    if (top == 0 || (top & (top - 1)) != 0) return -1;
    for (i = 0; i + 1 < len; i++)
        if (limbs[i] != 0) return -1;
    k = (int32_t)(len - 1) * 16;
    while (top > 1) { top >>= 1; k++; }
    return k;
}

static uint32_t real_key_hash(CL_Obj x)
{
    if (CL_FIXNUM_P(x)) {
        CL_Fix v = CL_FIXNUM_VAL(x);
#ifdef CL_OBJ64
        uint32_t r = (uint32_t)((uint64_t)(v < 0 ? -v : v) % KEY_MOD);
        return v < 0 && r != 0 ? KEY_MOD - r : r;
#else
        return v >= 0 ? (uint32_t)v : KEY_MOD - (uint32_t)(-v);
#endif
    }
    if (CL_BIGNUM_P(x)) return integer_residue(x);
    if (CL_RATIO_P(x)) {
        CL_Ratio *r = (CL_Ratio *)CL_OBJ_TO_PTR(x);
        int32_t k = integer_log2(r->denominator);
        if (k < 0) return cl_ratio_hash(x);
        return key_rot(integer_residue(r->numerator),
                       (uint32_t)(31 - k % 31) % 31u);
    }
    {
        double d = cl_to_double(x);
        uint32_t hi, lo, r;
        int e;
        if (d != d) return 0;
        if (isinf(d)) return d < 0.0 ? 2u : 1u;
        double_parts(d, &hi, &lo, &e);
        /* 2^32 = 2 modulo 2^31-1 */
        r = key_add(key_rot(hi, 1), key_add(lo & KEY_MOD, lo >> 31));
        e %= 31;
        r = key_rot(r, (uint32_t)(e < 0 ? e + 31 : e));
        return d < 0.0 && r != 0 ? KEY_MOD - r : r;
    }
}

uint32_t cl_numeric_key_hash(CL_Obj obj)
{
    if (CL_COMPLEX_P(obj)) {
        /* A zero imaginary part adds nothing: #C(1.0 0.0) is = to 1. */
        CL_Complex *c = (CL_Complex *)CL_OBJ_TO_PTR(obj);
        return real_key_hash(c->realpart) + 31u * real_key_hash(c->imagpart);
    }
    return real_key_hash(obj);
}

int cl_arith_zerop(CL_Obj a)
{
    if (CL_COMPLEX_P(a)) {
        CL_Complex *cx = (CL_Complex *)CL_OBJ_TO_PTR(a);
        return cl_arith_zerop(cx->realpart) && cl_arith_zerop(cx->imagpart);
    }
    if (CL_FLOATP(a)) return cl_float_zerop(a);
    if (CL_RATIO_P(a)) return cl_ratio_zerop(a);
    if (CL_FIXNUM_P(a)) return CL_FIXNUM_VAL(a) == 0;
    /* Normalized bignums are never zero (they'd be fixnum 0) */
    return 0;
}

int cl_arith_plusp(CL_Obj a)
{
    if (CL_FLOATP(a)) return cl_float_plusp(a);
    if (CL_RATIO_P(a)) return cl_ratio_plusp(a);
    if (CL_FIXNUM_P(a)) return CL_FIXNUM_VAL(a) > 0;
    return ((CL_Bignum *)CL_OBJ_TO_PTR(a))->sign == 0;
}

int cl_arith_minusp(CL_Obj a)
{
    if (CL_FLOATP(a)) return cl_float_minusp(a);
    if (CL_RATIO_P(a)) return cl_ratio_minusp(a);
    if (CL_FIXNUM_P(a)) return CL_FIXNUM_VAL(a) < 0;
    return ((CL_Bignum *)CL_OBJ_TO_PTR(a))->sign != 0;
}

/* ================================================================
 * String conversion
 * ================================================================ */

CL_Obj cl_bignum_from_string(const char *str, int len, int negative)
{
    /* Horner's method: accumulator = accumulator * 10 + digit */
    uint16_t acc[256];
    uint32_t acc_len = 1;
    int i;

    memset(acc, 0, sizeof(acc));

    for (i = 0; i < len; i++) {
        uint32_t digit;
        uint32_t carry = 0;
        uint32_t j;

        if (str[i] < '0' || str[i] > '9') continue;
        digit = (uint32_t)(str[i] - '0');

        /* Multiply acc by 10 */
        for (j = 0; j < acc_len; j++) {
            uint32_t prod = (uint32_t)acc[j] * 10 + carry;
            acc[j] = (uint16_t)(prod & 0xFFFF);
            carry = prod >> 16;
        }
        if (carry) {
            if (acc_len < 256) acc[acc_len++] = (uint16_t)carry;
        }

        /* Add digit */
        carry = digit;
        for (j = 0; j < acc_len && carry; j++) {
            uint32_t sum = (uint32_t)acc[j] + carry;
            acc[j] = (uint16_t)(sum & 0xFFFF);
            carry = sum >> 16;
        }
        if (carry) {
            if (acc_len < 256) acc[acc_len++] = (uint16_t)carry;
        }
    }

    return bignum_from_limbs(acc, acc_len, negative ? 1 : 0);
}

void cl_bignum_print(CL_Obj obj, void (*out)(const char *))
{
    cl_bignum_print_base(obj, 10, out);
}

void cl_bignum_print_base(CL_Obj obj, int32_t base, void (*out)(const char *))
{
    static const char digit_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(obj);
    uint16_t work_stack[256];
    uint16_t *work;
    uint32_t work_len;
    char digits_stack[1024];
    char *digits;
    uint32_t digits_cap;
    int dpos = 0;
    int i;
    int heap_work = 0, heap_digits = 0;

    if (base < 2) base = 10;
    if (base > 36) base = 10;

    /* Use stack buffers for small bignums, heap for large */
    if (bn->length <= 256) {
        work = work_stack;
    } else {
        work = (uint16_t *)platform_alloc(bn->length * sizeof(uint16_t));
        heap_work = 1;
    }
    /* Each 16-bit limb can produce up to 16 binary digits; base 2 is worst case */
    digits_cap = bn->length * 16 + 2;
    if (digits_cap <= 1024) {
        digits = digits_stack;
    } else {
        digits = (char *)platform_alloc(digits_cap);
        heap_digits = 1;
    }

    memcpy(work, bn->limbs, bn->length * sizeof(uint16_t));
    work_len = bn->length;

    if (work_len == 1 && work[0] == 0) {
        out("0");
        goto cleanup;
    }

    /* Extract single digits by repeated division by base */
    while (work_len > 1 || work[0] != 0) {
        uint16_t rem;
        rem = bignum_div_single(work, work_len, (uint16_t)base, work);
        while (work_len > 1 && work[work_len - 1] == 0)
            work_len--;
        if ((uint32_t)dpos < digits_cap - 1)
            digits[dpos++] = digit_chars[rem];
    }

    /* Output sign */
    if (bn->sign) out("-");

    /* Output digits in reverse (dpos-1 is most significant) */
    {
        char outbuf[2];
        outbuf[1] = '\0';
        for (i = dpos - 1; i >= 0; i--) {
            outbuf[0] = digits[i];
            out(outbuf);
        }
    }

cleanup:
    if (heap_work) platform_free(work);
    if (heap_digits) platform_free(digits);
}

/* ================================================================
 * Extended integer operations
 * ================================================================ */

CL_Obj cl_arith_gcd(CL_Obj a, CL_Obj b)
{
    /* Euclidean algorithm.  GC-protect a and b across allocating calls
     * (cl_arith_abs and bignum_from_limbs both allocate).  Without this,
     * a and b would be swept by GC and their offsets become stale,
     * causing to_limbs() in the next iteration to read freed memory.
     * Manifested as random SIGSEGVs in heavy ratio arithmetic on large
     * bignums (e.g. ANSI floor.8 / floor.9 / / .10). */
    CL_GC_PROTECT(a);
    CL_GC_PROTECT(b);
    a = cl_arith_abs(a);
    b = cl_arith_abs(b);

    if (cl_arith_zerop(a)) { CL_GC_UNPROTECT(2); return b; }
    if (cl_arith_zerop(b)) { CL_GC_UNPROTECT(2); return a; }

    /* Use: gcd(a,b) = gcd(b, a mod b) with truncate-rem */
    while (!cl_arith_zerop(b)) {
        CL_Obj temp;
        /* Compute remainder (truncate, not mod — but since both positive, same) */
        if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b)) {
            CL_Fix va = CL_FIXNUM_VAL(a);
            CL_Fix vb = CL_FIXNUM_VAL(b);
            temp = CL_MAKE_FIXNUM(va % vb);
        } else {
            uint16_t ta2[FIX_LIMBS], tb2[FIX_LIMBS];
            uint32_t a_len2, b_len2, a_sign2, b_sign2;
            const uint16_t *al2, *bl2;
            uint16_t quot_stack[256], rem_stack[256];
            uint16_t *quot, *rem;
            uint32_t rem_len;
            int heap_bufs = 0;

            al2 = to_limbs(a, &a_len2, &a_sign2, ta2);
            bl2 = to_limbs(b, &b_len2, &b_sign2, tb2);

            if (bignum_compare_mag(al2, a_len2, bl2, b_len2) < 0) {
                temp = a;
            } else {
                if (a_len2 > 256) {
                    quot = (uint16_t *)platform_alloc(a_len2 * sizeof(uint16_t));
                    rem = (uint16_t *)platform_alloc(a_len2 * sizeof(uint16_t));
                    heap_bufs = 1;
                } else {
                    quot = quot_stack;
                    rem = rem_stack;
                }
                bignum_divmod(al2, a_len2, bl2, b_len2, quot, rem);
                rem_len = b_len2;
                while (rem_len > 1 && rem[rem_len - 1] == 0) rem_len--;
                temp = bignum_from_limbs(rem, rem_len, 0);
                if (heap_bufs) { platform_free(quot); platform_free(rem); }
            }
        }
        a = b;
        b = temp;
    }
    CL_GC_UNPROTECT(2);
    return a;
}

CL_Obj cl_arith_expt(CL_Obj base, CL_Obj exp)
{
    CL_Obj result;
    int exp_neg;

    check_integer(base, "EXPT");
    check_integer(exp, "EXPT");

    /* Negative exponent: integer expt returns 0 for |base| > 1 */
    exp_neg = cl_arith_minusp(exp);
    if (exp_neg) {
        /* base^(-n) = 1/base^n — for integers, 0 unless base is +-1 */
        if (cl_arith_compare(base, CL_MAKE_FIXNUM(1)) == 0)
            return CL_MAKE_FIXNUM(1);
        if (cl_arith_compare(base, CL_MAKE_FIXNUM(-1)) == 0) {
            /* (-1)^n: 1 if even, -1 if odd */
            return cl_arith_evenp(exp) ? CL_MAKE_FIXNUM(1) : CL_MAKE_FIXNUM(-1);
        }
        return CL_MAKE_FIXNUM(0);
    }

    if (cl_arith_zerop(exp)) return CL_MAKE_FIXNUM(1);

    /* Binary exponentiation */
    result = CL_MAKE_FIXNUM(1);
    CL_GC_PROTECT(result);
    CL_GC_PROTECT(base);
    CL_GC_PROTECT(exp);

    while (!cl_arith_zerop(exp)) {
        /* Check if exp is odd */
        if (cl_arith_evenp(exp) == 0) {
            result = cl_arith_mul(result, base);
        }
        base = cl_arith_mul(base, base);
        /* exp = exp / 2 */
        exp = cl_arith_truncate(exp, CL_MAKE_FIXNUM(2));
    }

    CL_GC_UNPROTECT(3);
    return result;
}

CL_Obj cl_arith_isqrt(CL_Obj n)
{
    CL_Obj x, x1;

    check_integer(n, "ISQRT");
    if (cl_arith_minusp(n))
        cl_error(CL_ERR_TYPE, "ISQRT: argument must be non-negative");

    if (cl_arith_zerop(n)) return CL_MAKE_FIXNUM(0);

    /* Newton's method: x_{n+1} = (x_n + n/x_n) / 2.
     * Starts from an UPPER bound (2^ceil(bl/2)) so the iteration
     * converges monotonically downward — the break-when-not-decreasing
     * test then terminates correctly.  Starting from a lower bound (eg
     * 2^floor(bl/2)) bounces above the true sqrt on the first step
     * and would terminate immediately with a wrong answer. */
    /* Protect n BEFORE the initial ash — it allocates a bignum for large n
     * and would leave n stale (protecting afterward roots a stale value). */
    CL_GC_PROTECT(n);

    {
        int bl = cl_arith_integer_length(n);
        x = cl_arith_ash(CL_MAKE_FIXNUM(1), CL_MAKE_FIXNUM((bl + 1) / 2));
    }

    CL_GC_PROTECT(x);

    /* Iterate.  Inner allocating calls are kept in separate statements so
     * the protected locals are re-read from (forwarded) memory afterward,
     * not captured in registers before the alloc. */
    {
        int iters = 0;
        while (iters++ < 1000) {
            x1 = cl_arith_truncate(n, x);
            x1 = cl_arith_add(x, x1);
            x1 = cl_arith_truncate(x1, CL_MAKE_FIXNUM(2));
            if (cl_arith_compare(x1, x) >= 0) break;
            x = x1;
        }
    }

    /* Ensure x*x <= n < (x+1)*(x+1) */
    for (;;) {
        x1 = cl_arith_mul(x, x);
        if (cl_arith_compare(x1, n) <= 0) break;
        x = cl_arith_sub(x, CL_MAKE_FIXNUM(1));
    }

    CL_GC_UNPROTECT(2);
    return x;
}

int cl_arith_evenp(CL_Obj a)
{
    if (CL_FIXNUM_P(a))
        return (CL_FIXNUM_VAL(a) & 1) == 0;
    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(a);
        return (bn->limbs[0] & 1) == 0;
    }
}

int cl_arith_integer_length(CL_Obj n)
{
    const uint16_t *limbs;
    uint32_t len;
    uint16_t top;
    int bits;

    if (CL_FIXNUM_P(n)) {
        CL_Fix val = CL_FIXNUM_VAL(n);
        CL_UFix uval;
        if (val == 0) return 0;
        if (val < 0) {
            /* For negative: integer-length of (lognot n) = integer-length of (-n - 1) */
            if (val == -1) return 0;
            uval = (CL_UFix)(-(val + 1));
        } else {
            uval = (CL_UFix)val;
        }
        bits = 0;
        while (uval) { bits++; uval >>= 1; }
        return bits;
    }

    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(n);
        limbs = bn->limbs;
        len = bn->length;
        if (len == 0) return 0;

        top = limbs[len - 1];
        bits = (int)(len - 1) * 16;
        while (top) { bits++; top >>= 1; }

        /* Negative bignum n: integer-length(n) = integer-length(|n|-1).
         * If |n| is exactly a power of two (single bit set across all
         * limbs), |n|-1 is one bit shorter — subtract 1.  Otherwise the
         * length is unchanged by the -1. */
        if (bn->sign != 0) {
            uint16_t t = limbs[len - 1];
            int top_one_bit = (t & (t - 1)) == 0;  /* top limb is 2^k */
            if (top_one_bit) {
                uint32_t i;
                int all_lower_zero = 1;
                for (i = 0; i < len - 1; i++) {
                    if (limbs[i] != 0) { all_lower_zero = 0; break; }
                }
                if (all_lower_zero) bits--;
            }
        }
    }

    return bits;
}

/* A shift count beyond 30 bits in either direction.  In the 32-bit layout
 * that is exactly a bignum. */
#ifdef CL_OBJ64
#define ASH_COUNT_HUGE(c) (!CL_FIXNUM_P(c) || \
                           CL_FIXNUM_VAL(c) > 0x3FFFFFFF || \
                           CL_FIXNUM_VAL(c) < -0x40000000)
#else
#define ASH_COUNT_HUGE(c) (!CL_FIXNUM_P(c))
#endif

CL_Obj cl_arith_ash(CL_Obj n, CL_Obj count)
{
    int shift;

    check_integer(n, "ASH");
    if (ASH_COUNT_HUGE(count)) {
        /* Bignum shift count: positive shift would create a result far
         * larger than any reasonable arena; negative shift floors to 0
         * (non-negative n) or -1 (negative n). */
        if (cl_arith_minusp(count)) {
            if (cl_arith_zerop(n)) return n;
            return cl_arith_minusp(n) ? CL_MAKE_FIXNUM(-1) : CL_MAKE_FIXNUM(0);
        }
        if (cl_arith_zerop(n)) return n;
        cl_error(CL_ERR_TYPE, "ASH: shift count too large for left shift");
    }

    shift = (int)CL_FIXNUM_VAL(count);

    if (shift == 0) return n;

    /* Fixnum fast path: avoids the limb-buffer + cl_make_bignum +
     * cl_bignum_normalize round-trip when both input and result fit
     * in a fixnum.  The bignum path always allocates a CL_Bignum
     * first and only converts back to fixnum afterwards, which shows
     * up heavily on profiles of code that does small-integer bit
     * twiddling (sento queue indexing, hash mixing). */
    if (CL_FIXNUM_P(n)) {
        CL_Fix v = CL_FIXNUM_VAL(n);
        if (v == 0) return CL_MAKE_FIXNUM(0);
        if (shift < 0) {
            /* Right shift: floor-toward-neg-inf.  C signed >> is
             * arithmetic on every target we build for (gcc on
             * x86_64/arm64/m68k). */
            int s = -shift;
            if (s >= CL_FIXNUM_BITS) return v < 0 ? CL_MAKE_FIXNUM(-1) : CL_MAKE_FIXNUM(0);
            return CL_MAKE_FIXNUM(v >> s);
        }
#ifdef CL_OBJ64
        if (shift < CL_FIXNUM_BITS) {
            CL_Fix top = v >> (CL_FIXNUM_BITS - 1 - shift);
            if (top == 0 || top == -1)
                return CL_MAKE_FIXNUM(v * ((CL_Fix)1 << shift));
        }
#else
        if (shift < 31) {
            int64_t r = (int64_t)v << shift;
            if (r >= CL_FIXNUM_MIN && r <= CL_FIXNUM_MAX)
                return CL_MAKE_FIXNUM((CL_Fix)r);
        }
#endif
        /* Overflows fixnum — fall through to bignum path. */
    }

    if (shift > 0) {
        /* Left shift */
        uint16_t tn[FIX_LIMBS];
        uint32_t n_len, n_sign;
        const uint16_t *nl;
        uint32_t word_shift = (uint32_t)shift / 16;
        uint32_t bit_shift = (uint32_t)shift % 16;
        uint32_t r_len, i;
        uint16_t result_stack[256];
        uint16_t *result;
        int heap_result = 0;
        CL_Obj res;

        nl = to_limbs(n, &n_len, &n_sign, tn);
        r_len = n_len + word_shift + 1;

        if (r_len <= 256) {
            result = result_stack;
        } else {
            result = (uint16_t *)platform_alloc(r_len * sizeof(uint16_t));
            heap_result = 1;
        }

        memset(result, 0, r_len * sizeof(uint16_t));

        if (bit_shift == 0) {
            memcpy(result + word_shift, nl, n_len * sizeof(uint16_t));
        } else {
            uint32_t carry = 0;
            for (i = 0; i < n_len; i++) {
                uint32_t val = ((uint32_t)nl[i] << bit_shift) | carry;
                result[i + word_shift] = (uint16_t)(val & 0xFFFF);
                carry = val >> 16;
            }
            if (carry) result[n_len + word_shift] = (uint16_t)carry;
        }

        while (r_len > 1 && result[r_len - 1] == 0) r_len--;
        res = bignum_from_limbs(result, r_len, n_sign);
        if (heap_result) platform_free(result);
        return res;
    } else {
        /* Right shift (arithmetic: toward negative infinity) */
        uint16_t tn[FIX_LIMBS];
        uint32_t n_len, n_sign;
        const uint16_t *nl;
        uint32_t word_shift = (uint32_t)(-shift) / 16;
        uint32_t bit_shift = (uint32_t)(-shift) % 16;
        uint32_t r_len, i;
        uint16_t result_stack[256];
        uint16_t *result;

        nl = to_limbs(n, &n_len, &n_sign, tn);

        if (word_shift >= n_len) {
            /* Shifted away entirely */
            return n_sign ? CL_MAKE_FIXNUM(-1) : CL_MAKE_FIXNUM(0);
        }

        r_len = n_len - word_shift;
        /* Heap above 256 limbs: a 4,096+-bit result overran this stack
         * buffer until 2026-09 (tests/test_bignum.c ash_right_over_4096_bits). */
        result = r_len > 256
            ? (uint16_t *)platform_alloc(r_len * sizeof(uint16_t))
            : result_stack;
        memset(result, 0, r_len * sizeof(uint16_t));

        if (bit_shift == 0) {
            memcpy(result, nl + word_shift, r_len * sizeof(uint16_t));
        } else {
            for (i = 0; i < r_len; i++) {
                uint32_t val = (uint32_t)nl[i + word_shift] >> bit_shift;
                if (i + word_shift + 1 < n_len) {
                    val |= ((uint32_t)nl[i + word_shift + 1] << (16 - bit_shift)) & 0xFFFF;
                }
                result[i] = (uint16_t)val;
            }
        }

        while (r_len > 1 && result[r_len - 1] == 0) r_len--;

        {
            CL_Obj res;
            /* Arithmetic shift: for negatives, floor toward -inf.
             * Check the shifted-out bits BEFORE bignum_from_limbs — nl may
             * point into n's limbs, which move if the alloc compacts. */
            int any_set = 0;
            if (n_sign) {
                uint32_t ws;
                for (ws = 0; ws < word_shift && ws < n_len; ws++) {
                    if (nl[ws] != 0) { any_set = 1; break; }
                }
                if (!any_set && bit_shift > 0 && word_shift < n_len) {
                    if (nl[word_shift] & ((1u << bit_shift) - 1))
                        any_set = 1;
                }
            }
            res = bignum_from_limbs(result, r_len, n_sign);
            if (result != result_stack) platform_free(result);
            if (n_sign && any_set) {
                res = cl_arith_sub(res, CL_MAKE_FIXNUM(1));
            }
            return res;
        }
    }
}

/* Helper: convert integer to a freshly allocated limb array for bitwise ops.
 * Uses two's complement for negative numbers.
 * Returns allocated length; caller should use the result buffer.
 * For negative numbers, computes two's complement. */
static uint32_t to_twos_complement(CL_Obj n, uint16_t *buf, uint32_t buf_size,
                                    int *is_negative)
{
    uint16_t tn[FIX_LIMBS];
    uint32_t n_len, n_sign;
    const uint16_t *nl;
    uint32_t i, len;

    nl = to_limbs(n, &n_len, &n_sign, tn);
    *is_negative = (int)n_sign;

    if (n_len + 1 > buf_size) n_len = buf_size - 1;
    len = n_len + 1; /* Extra limb for sign extension */
    if (len > buf_size) len = buf_size;

    memset(buf, 0, len * sizeof(uint16_t));
    memcpy(buf, nl, n_len * sizeof(uint16_t));

    if (n_sign) {
        /* Negate: invert and add 1 */
        uint32_t carry = 1;
        for (i = 0; i < len; i++) {
            uint32_t val = (uint32_t)(buf[i] ^ 0xFFFF) + carry;
            buf[i] = (uint16_t)(val & 0xFFFF);
            carry = val >> 16;
        }
    }

    return len;
}

/* Convert from two's complement back to sign-magnitude bignum */
static CL_Obj from_twos_complement(const uint16_t *buf, uint32_t len)
{
    /* If high bit of top limb is set, it's negative */
    int negative = (buf[len - 1] & 0x8000) != 0;
    uint16_t tmp_stack[256];
    uint16_t *tmp;
    uint32_t i;
    CL_Obj res;

    if (!negative) {
        /* Strip leading zeros */
        while (len > 1 && buf[len - 1] == 0) len--;
        return bignum_from_limbs(buf, len, 0);
    }

    /* Negative: invert and add 1.  Heap above 256 limbs — until 2026-09
     * the result was silently cut at 4,096 bits here. */
    tmp = len > 256 ? (uint16_t *)platform_alloc(len * sizeof(uint16_t))
                    : tmp_stack;
    {
        uint32_t carry = 1;
        for (i = 0; i < len; i++) {
            uint32_t val = (uint32_t)(buf[i] ^ 0xFFFF) + carry;
            tmp[i] = (uint16_t)(val & 0xFFFF);
            carry = val >> 16;
        }
        while (len > 1 && tmp[len - 1] == 0) len--;
        res = bignum_from_limbs(tmp, len, 1);
    }
    if (tmp != tmp_stack) platform_free(tmp);
    return res;
}

/* Bitwise ops for the cold (>fixnum) case.  The three CL bitwise operators
 * (LOGAND/LOGIOR/LOGXOR) share the entire two's-complement machinery and
 * differ only in the per-limb operator, so the callers keep their 1-line
 * fixnum fast path inline (see cl_arith_logand) and route the bignum tail
 * here.  `op` is loop-invariant, so -O3 loop-unswitching lifts the switch out
 * of the limb loop — no per-limb branch cost. */
typedef enum { BITOP_AND, BITOP_IOR, BITOP_XOR } BignumBitop;

static CL_Obj bignum_bitop(CL_Obj a, CL_Obj b, BignumBitop op, const char *name)
{
    uint16_t a_stack[128], b_stack[128], r_stack[128];
    uint16_t *ba = a_stack, *bb = b_stack, *result = r_stack, *heap = NULL;
    int a_neg, b_neg;
    uint32_t a_len, b_len, max_len, need, i;
    CL_Obj res;

    check_integer(a, name);
    check_integer(b, name);

    /* Room for the longer operand plus one sign-extension limb: stack
     * buffers for the common sizes, one heap block above 128 limbs (until
     * 2026-09 operands past 2,048 bits were silently truncated here;
     * tests/test_bignum.c bitops_over_2048_bits). */
    {
        uint16_t t[FIX_LIMBS];
        uint32_t la, lb, s;
        to_limbs(a, &la, &s, t);
        to_limbs(b, &lb, &s, t);
        need = (la > lb ? la : lb) + 1;
    }
    if (need > 128) {
        heap = (uint16_t *)platform_alloc(3 * need * sizeof(uint16_t));
        ba = heap;
        bb = heap + need;
        result = heap + 2 * need;
    }

    a_len = to_twos_complement(a, ba, need, &a_neg);
    b_len = to_twos_complement(b, bb, need, &b_neg);
    max_len = a_len > b_len ? a_len : b_len;

    /* Sign-extend the shorter operand, then combine limb by limb. */
    {
        uint16_t a_ext = a_neg ? 0xFFFF : 0;
        uint16_t b_ext = b_neg ? 0xFFFF : 0;
        for (i = 0; i < max_len; i++) {
            uint16_t av = i < a_len ? ba[i] : a_ext;
            uint16_t bv = i < b_len ? bb[i] : b_ext;
            switch (op) {
                case BITOP_AND: result[i] = (uint16_t)(av & bv); break;
                case BITOP_IOR: result[i] = (uint16_t)(av | bv); break;
                case BITOP_XOR: result[i] = (uint16_t)(av ^ bv); break;
            }
        }
    }

    res = from_twos_complement(result, max_len);
    if (heap) platform_free(heap);
    return res;
}

CL_Obj cl_arith_logand(CL_Obj a, CL_Obj b)
{
    /* Fixnum fast path.  Bits 30 and 31 of any int32 in fixnum range
     * are equal (sign extension), so AND/OR/XOR of two such values
     * has bits 30 and 31 equal in the result — i.e. always fits in
     * fixnum.  Skip the to_twos_complement → from_twos_complement →
     * cl_make_bignum round-trip. */
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b))
        return CL_MAKE_FIXNUM(CL_FIXNUM_VAL(a) & CL_FIXNUM_VAL(b));
    return bignum_bitop(a, b, BITOP_AND, "LOGAND");
}

CL_Obj cl_arith_logior(CL_Obj a, CL_Obj b)
{
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b))
        return CL_MAKE_FIXNUM(CL_FIXNUM_VAL(a) | CL_FIXNUM_VAL(b));
    return bignum_bitop(a, b, BITOP_IOR, "LOGIOR");
}

CL_Obj cl_arith_logxor(CL_Obj a, CL_Obj b)
{
    if (CL_FIXNUM_P(a) && CL_FIXNUM_P(b))
        return CL_MAKE_FIXNUM(CL_FIXNUM_VAL(a) ^ CL_FIXNUM_VAL(b));
    return bignum_bitop(a, b, BITOP_XOR, "LOGXOR");
}

CL_Obj cl_arith_lognot(CL_Obj a)
{
    check_integer(a, "LOGNOT");

    /* lognot(n) = -n - 1 = -(n+1) */
    return cl_arith_sub(CL_MAKE_FIXNUM(-1), a);
}

/* ================================================================
 * Bit counting / testing
 * ================================================================ */

/* Count 1-bits in a uint16_t */
static int popcount16(uint16_t v)
{
    int c = 0;
    while (v) { v &= v - 1; c++; }
    return c;
}

int cl_arith_logcount(CL_Obj n)
{
    /* For positive: count 1-bits. For negative: count 0-bits (= popcount of ~n = popcount of lognot(n)). */
    if (CL_FIXNUM_P(n)) {
        CL_Fix val = CL_FIXNUM_VAL(n);
        CL_UFix uval = (val < 0) ? (CL_UFix)~val : (CL_UFix)val;
        int c = 0;
        while (uval) { uval &= uval - 1; c++; }
        return c;
    }
    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(n);
        uint32_t i;
        int c = 0;
        if (bn->sign == 0) {
            /* Positive: count 1-bits in magnitude */
            for (i = 0; i < bn->length; i++)
                c += popcount16(bn->limbs[i]);
        } else {
            /* Negative: CLHS LOGCOUNT counts the 0-bits of a negative
             * integer, i.e. the 1-bits of lognot(n) = |n| - 1.  Stream the
             * subtraction limb by limb — no scratch buffer and no size cap
             * (until 2026-09 a tmp[128] silently capped this at 2,048 bits). */
            uint32_t borrow = 1;
            for (i = 0; i < bn->length; i++) {
                uint32_t val = (uint32_t)bn->limbs[i] - borrow;
                c += popcount16((uint16_t)(val & 0xFFFF));
                borrow = (val >> 16) & 1; /* borrow if underflow */
            }
        }
        return c;
    }
}

int cl_arith_logbitp(int index, CL_Obj integer)
{
    /* Test bit at position index in integer (two's complement). */
    if (index < 0) return 0;

    if (CL_FIXNUM_P(integer)) {
        CL_Fix val = CL_FIXNUM_VAL(integer);
        if (index >= CL_FIXNUM_BITS) return val < 0 ? 1 : 0; /* sign extension */
        return (val >> index) & 1;
    }
    {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(integer);
        uint32_t limb_idx = (uint32_t)index / 16;
        uint32_t bit_idx = (uint32_t)index % 16;

        if (bn->sign == 0) {
            /* Positive: just test the bit in magnitude */
            if (limb_idx >= bn->length) return 0;
            return (bn->limbs[limb_idx] >> bit_idx) & 1;
        } else {
            /* Negative: two's complement, bit i of -|m| = NOT(bit i of
             * (|m| - 1)).  Stream the subtraction up to the wanted limb,
             * keeping only the current one — no scratch buffer and no size
             * cap (until 2026-09 a tmp[128] reported every bit above 2,048
             * of a negative as set). */
            uint32_t borrow = 1;
            uint32_t i;
            uint16_t val = 0;
            if (limb_idx >= bn->length) {
                /* Beyond magnitude: two's complement sign extension = all 1s */
                return 1;
            }
            for (i = 0; i <= limb_idx; i++) {
                uint32_t v = (uint32_t)bn->limbs[i] - borrow;
                val = (uint16_t)(v & 0xFFFF);
                borrow = (v >> 16) & 1;
            }
            /* Two's complement: invert */
            return ((~val) >> bit_idx) & 1;
        }
    }
}

/* ================================================================
 * Initialization
 * ================================================================ */

/* Helper: intern a constant symbol with a fixnum value */
static void def_const(const char *name, uint32_t len, int32_t val,
                       CL_Obj *sym_out)
{
    CL_Obj sym = cl_intern_in(name, len, cl_package_cl);
    CL_Symbol *s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(val);
    s->flags |= CL_SYM_CONSTANT;
    if (sym_out) *sym_out = sym;
}

/* Float-constant definers: the float alloc can compact, so the symbol is
 * protected across it and the CL_Symbol* derived only afterward. */
static void def_float_single(const char *name, uint32_t len, float v)
{
    CL_Obj fsym = cl_intern_in(name, len, cl_package_cl);
    CL_Obj fval;
    CL_Symbol *fs;
    CL_GC_PROTECT(fsym);
    fval = cl_make_single_float(v);
    fs = (CL_Symbol *)CL_OBJ_TO_PTR(fsym);
    fs->value = fval;
    fs->flags |= CL_SYM_CONSTANT;
    CL_GC_UNPROTECT(1);
}

static void def_float_double(const char *name, uint32_t len, double v)
{
    CL_Obj fsym = cl_intern_in(name, len, cl_package_cl);
    CL_Obj fval;
    CL_Symbol *fs;
    CL_GC_PROTECT(fsym);
    fval = cl_make_double_float(v);
    fs = (CL_Symbol *)CL_OBJ_TO_PTR(fsym);
    fs->value = fval;
    fs->flags |= CL_SYM_CONSTANT;
    CL_GC_UNPROTECT(1);
}

void cl_bignum_init(void)
{
    CL_Obj sym;
    CL_Symbol *s;

    /* MOST-POSITIVE-FIXNUM */
    sym = cl_intern_in("MOST-POSITIVE-FIXNUM", 20, cl_package_cl);
    s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(CL_FIXNUM_MAX);
    s->flags |= CL_SYM_CONSTANT;

    /* MOST-NEGATIVE-FIXNUM */
    sym = cl_intern_in("MOST-NEGATIVE-FIXNUM", 20, cl_package_cl);
    s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(CL_FIXNUM_MIN);
    s->flags |= CL_SYM_CONSTANT;

    /* CALL-ARGUMENTS-LIMIT — the most arguments OP_APPLY will spread onto the
     * VM stack for one call (see CL_CALL_ARGS_LIMIT in vm.h).  Larger than
     * LAMBDA-PARAMETERS-LIMIT because a &rest function accepts arbitrarily many
     * actual arguments even though no function may *declare* that many. */
    sym = cl_intern_in("CALL-ARGUMENTS-LIMIT", 20, cl_package_cl);
    s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(CL_CALL_ARGS_LIMIT);
    s->flags |= CL_SYM_CONSTANT;
    /* LAMBDA-PARAMETERS-LIMIT — same upper bound for our compiler. */
    sym = cl_intern_in("LAMBDA-PARAMETERS-LIMIT", 23, cl_package_cl);
    s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(64);
    s->flags |= CL_SYM_CONSTANT;
    /* MULTIPLE-VALUES-LIMIT — fixed by VM mv buffer (see vm.c). */
    sym = cl_intern_in("MULTIPLE-VALUES-LIMIT", 21, cl_package_cl);
    s = (CL_Symbol *)CL_OBJ_TO_PTR(sym);
    s->value = CL_MAKE_FIXNUM(64);
    s->flags |= CL_SYM_CONSTANT;

    /* BOOLE operation constants (CL spec values 0-15) */
    def_const("BOOLE-CLR",   9,  0, &SYM_BOOLE_CLR);
    def_const("BOOLE-SET",   9,  1, &SYM_BOOLE_SET);
    def_const("BOOLE-1",     7,  2, &SYM_BOOLE_1);
    def_const("BOOLE-2",     7,  3, &SYM_BOOLE_2);
    def_const("BOOLE-C1",    8,  4, &SYM_BOOLE_C1);
    def_const("BOOLE-C2",    8,  5, &SYM_BOOLE_C2);
    def_const("BOOLE-AND",   9,  6, &SYM_BOOLE_AND);
    def_const("BOOLE-IOR",   9,  7, &SYM_BOOLE_IOR);
    def_const("BOOLE-XOR",   9,  8, &SYM_BOOLE_XOR);
    def_const("BOOLE-EQV",   9,  9, &SYM_BOOLE_EQV);
    def_const("BOOLE-NAND",  10, 10, &SYM_BOOLE_NAND);
    def_const("BOOLE-NOR",   9,  11, &SYM_BOOLE_NOR);
    def_const("BOOLE-ANDC1", 11, 12, &SYM_BOOLE_ANDC1);
    def_const("BOOLE-ANDC2", 11, 13, &SYM_BOOLE_ANDC2);
    def_const("BOOLE-ORC1",  10, 14, &SYM_BOOLE_ORC1);
    def_const("BOOLE-ORC2",  10, 15, &SYM_BOOLE_ORC2);

    /* Array limit constants (CL spec minimums: rank>=8, dim>=1024, total>=1024) */
    def_const("ARRAY-RANK-LIMIT", 16, 256, NULL);
    def_const("ARRAY-DIMENSION-LIMIT", 21, (int32_t)CL_ARRAY_DIMENSION_LIMIT, NULL);
    def_const("ARRAY-TOTAL-SIZE-LIMIT", 22, (int32_t)CL_ARRAY_TOTAL_SIZE_LIMIT, NULL);

    /* CHAR-CODE-LIMIT — upper exclusive bound on char-code values */
#ifdef CL_WIDE_STRINGS
    /* Full Unicode range: U+0000 to U+10FFFF (1114112 values) */
    def_const("CHAR-CODE-LIMIT", 15, 1114112, NULL);
#else
    def_const("CHAR-CODE-LIMIT", 15, 256, NULL);
#endif

    /* Float limit constants */
    {
        def_float_single("MOST-POSITIVE-SINGLE-FLOAT", 26, 3.4028235e+38f);

        def_float_single("MOST-NEGATIVE-SINGLE-FLOAT", 26, -3.4028235e+38f);

        def_float_double("MOST-POSITIVE-DOUBLE-FLOAT", 26, 1.7976931348623157e+308);

        def_float_double("MOST-NEGATIVE-DOUBLE-FLOAT", 26, -1.7976931348623157e+308);

        def_float_single("LEAST-POSITIVE-SINGLE-FLOAT", 27, 1.17549435e-38f);

        def_float_single("LEAST-NEGATIVE-SINGLE-FLOAT", 27, -1.17549435e-38f);

        def_float_double("LEAST-POSITIVE-DOUBLE-FLOAT", 27, 2.2250738585072014e-308);

        def_float_double("LEAST-NEGATIVE-DOUBLE-FLOAT", 27, -2.2250738585072014e-308);

        /* Epsilons defined by binary-search semantics per CLHS 12.1.4.4:
         *   <kind>-FLOAT-EPSILON           = smallest e where (1+e) /= 1
         *   <kind>-FLOAT-NEGATIVE-EPSILON  = smallest e where (1-e) /= 1
         * With IEEE round-half-even, that's nextafter(2^-24, +inf) for
         * single-float (since 1+2^-24 itself rounds back to 1.0 by ties-
         * to-even), and nextafter(2^-25, +inf) for the negative one.
         * Using nextafter() guarantees the constant matches whatever
         * rounding behavior the underlying FP unit gives us. */
        {
            float fp = nextafterf(ldexpf(1.0f, -24), 2.0f);
            float fn = nextafterf(ldexpf(1.0f, -25), 2.0f);
            double dp = nextafter(ldexp(1.0, -53), 2.0);
            double dn = nextafter(ldexp(1.0, -54), 2.0);
            def_float_single("SINGLE-FLOAT-EPSILON", 20, fp);

            def_float_double("DOUBLE-FLOAT-EPSILON", 20, dp);

            def_float_single("SHORT-FLOAT-EPSILON", 19, fp);

            def_float_double("LONG-FLOAT-EPSILON", 18, dp);

            (void)fn; (void)dn; /* used below */
        }

        /* short-float/long-float aliases for most-positive/negative */
        def_float_single("MOST-POSITIVE-SHORT-FLOAT", 25, 3.4028235e+38f);

        def_float_single("MOST-NEGATIVE-SHORT-FLOAT", 25, -3.4028235e+38f);

        def_float_double("MOST-POSITIVE-LONG-FLOAT", 24, 1.7976931348623157e+308);

        def_float_double("MOST-NEGATIVE-LONG-FLOAT", 24, -1.7976931348623157e+308);

        def_float_single("LEAST-POSITIVE-SHORT-FLOAT", 26, 1.17549435e-38f);

        def_float_single("LEAST-NEGATIVE-SHORT-FLOAT", 26, -1.17549435e-38f);

        def_float_double("LEAST-POSITIVE-LONG-FLOAT", 25, 2.2250738585072014e-308);

        def_float_double("LEAST-NEGATIVE-LONG-FLOAT", 25, -2.2250738585072014e-308);

        {
            float fn = nextafterf(ldexpf(1.0f, -25), 2.0f);
            double dn = nextafter(ldexp(1.0, -54), 2.0);

            def_float_single("SINGLE-FLOAT-NEGATIVE-EPSILON", 29, fn);

            def_float_double("DOUBLE-FLOAT-NEGATIVE-EPSILON", 29, dn);

            def_float_single("SHORT-FLOAT-NEGATIVE-EPSILON", 28, fn);

            def_float_double("LONG-FLOAT-NEGATIVE-EPSILON", 27, dn);
        }

        /* LEAST-{POSITIVE,NEGATIVE}-NORMALIZED-* — CLHS distinguishes
         * normalized from denormalized least floats.  We use C99 IEEE-754
         * doubles/floats with no subnormal-disabling, so the smallest
         * representable value happens to equal the smallest normalized
         * value (FLT_MIN / DBL_MIN); both pairs of constants therefore
         * share their values here.  If we ever expose subnormals these
         * should be re-derived. */
        def_float_single("LEAST-POSITIVE-NORMALIZED-SINGLE-FLOAT", 38, 1.17549435e-38f);

        def_float_single("LEAST-NEGATIVE-NORMALIZED-SINGLE-FLOAT", 38, -1.17549435e-38f);

        def_float_double("LEAST-POSITIVE-NORMALIZED-DOUBLE-FLOAT", 38, 2.2250738585072014e-308);

        def_float_double("LEAST-NEGATIVE-NORMALIZED-DOUBLE-FLOAT", 38, -2.2250738585072014e-308);

        def_float_single("LEAST-POSITIVE-NORMALIZED-SHORT-FLOAT", 37, 1.17549435e-38f);

        def_float_single("LEAST-NEGATIVE-NORMALIZED-SHORT-FLOAT", 37, -1.17549435e-38f);

        def_float_double("LEAST-POSITIVE-NORMALIZED-LONG-FLOAT", 36, 2.2250738585072014e-308);

        def_float_double("LEAST-NEGATIVE-NORMALIZED-LONG-FLOAT", 36, -2.2250738585072014e-308);

        /* PI — IEEE-754 closest double to π. */
        def_float_double("PI", 2, 3.14159265358979323846);
    }
}
