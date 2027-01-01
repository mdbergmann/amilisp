/*
 * builtins_random.c — Random number generation: random, make-random-state,
 *                     *random-state*, random-state-p
 *
 * Algorithm: xorshift128 — 16-byte state (4 x uint32_t), fast on 68020.
 */

#include "builtins.h"
#include "symbol.h"
#include "package.h"
#include "mem.h"
#include "float.h"
#include "bignum.h"
#include "error.h"
#include "../platform/platform.h"
#include <string.h>

/* --- xorshift128 PRNG --- */

static uint32_t xorshift128_next(CL_RandomState *rs)
{
    uint32_t t = rs->s[3];
    uint32_t s = rs->s[0];
    rs->s[3] = rs->s[2];
    rs->s[2] = rs->s[1];
    rs->s[1] = s;
    t ^= t << 11;
    t ^= t >> 8;
    rs->s[0] = t ^ s ^ (s >> 19);
    return rs->s[0];
}

/* Get the current *random-state* value */
static CL_RandomState *get_default_random_state(void)
{
    return (CL_RandomState *)CL_OBJ_TO_PTR(cl_symbol_value(SYM_RANDOM_STATE));
}

/* --- (random limit &optional random-state) --- */

static CL_Obj bi_random(CL_Obj *args, int n)
{
    CL_Obj limit = args[0];
    CL_RandomState *rs;

    /* Get random state */
    if (n >= 2 && !CL_NULL_P(args[1])) {
        if (!CL_RANDOM_STATE_P(args[1]))
            cl_error(CL_ERR_TYPE, "RANDOM: second argument must be a random-state");
        rs = (CL_RandomState *)CL_OBJ_TO_PTR(args[1]);
    } else {
        rs = get_default_random_state();
    }

    /* Integer limit (fixnum) */
    if (CL_FIXNUM_P(limit)) {
        CL_Fix lim = CL_FIXNUM_VAL(limit);
        uint32_t r;
        if (lim <= 0)
            cl_signal_type_error(limit, "(INTEGER 1 *)", "RANDOM");
        r = xorshift128_next(rs);
#ifdef CL_OBJ64
        if (lim > (CL_Fix)UINT32_MAX) {
            uint64_t wide = ((uint64_t)xorshift128_next(rs) << 32) | r;
            return CL_MAKE_FIXNUM((CL_Fix)(wide % (uint64_t)lim));
        }
#endif
        return CL_MAKE_FIXNUM((CL_Fix)(r % (uint32_t)lim));
    }

    /* Integer limit (bignum) */
    if (CL_BIGNUM_P(limit)) {
        CL_Bignum *bn = (CL_Bignum *)CL_OBJ_TO_PTR(limit);
        CL_Obj result;
        uint32_t i;
        CL_Bignum *rbn;
        if (bn->sign != 0)
            cl_signal_type_error(limit, "(INTEGER 1 *)", "RANDOM");

        /* Generate a random bignum with same number of limbs, then reduce mod limit */
        CL_GC_PROTECT(limit);
        result = cl_make_bignum(bn->length, 0);
        CL_GC_UNPROTECT(1);
        rbn = (CL_Bignum *)CL_OBJ_TO_PTR(result);
        /* Re-read bn pointer after potential GC */
        bn = (CL_Bignum *)CL_OBJ_TO_PTR(limit);
        /* Re-derive rs too: the alloc may have moved the random-state, and
         * xorshift128_next WRITES through the pointer — a stale rs would
         * corrupt whatever now lives at the old location. */
        if (n >= 2 && !CL_NULL_P(args[1]))
            rs = (CL_RandomState *)CL_OBJ_TO_PTR(args[1]);
        else
            rs = get_default_random_state();
        for (i = 0; i < bn->length; i++) {
            rbn->limbs[i] = (uint16_t)(xorshift128_next(rs) & 0xFFFF);
        }
        /* Mask top limb to same bit width as limit's top limb */
        if (bn->length > 0) {
            uint16_t top = bn->limbs[bn->length - 1];
            uint16_t mask = 0xFFFF;
            if (top > 0) {
                uint16_t t = top;
                mask = 0;
                while (t > 0) {
                    mask = (mask << 1) | 1;
                    t >>= 1;
                }
            }
            rbn->limbs[bn->length - 1] &= mask;
        }
        /* Compute result mod limit using: r - truncate(r/limit) * limit */
        {
            CL_Obj r_obj = cl_bignum_normalize(result);
            CL_Obj q, rem;
            CL_GC_PROTECT(r_obj);
            CL_GC_PROTECT(limit);
            q = cl_arith_truncate(r_obj, limit);
            CL_GC_PROTECT(q);
            rem = cl_arith_mul(q, limit);
            rem = cl_arith_sub(r_obj, rem);
            CL_GC_UNPROTECT(3);
            return rem;
        }
    }

    /* Float limit (single-float) */
    if (CL_SINGLE_FLOAT_P(limit)) {
        float lim = ((CL_SingleFloat *)CL_OBJ_TO_PTR(limit))->value;
        uint32_t r;
        float fval;
        if (lim <= 0.0f)
            cl_signal_type_error(limit, "(SINGLE-FLOAT (0.0))", "RANDOM");
        r = xorshift128_next(rs);
        fval = ((float)(r >> 8)) / 16777216.0f * lim;  /* 24-bit mantissa */
        return cl_make_single_float(fval);
    }

    /* Float limit (double-float) */
    if (CL_DOUBLE_FLOAT_P(limit)) {
        double lim = ((CL_DoubleFloat *)CL_OBJ_TO_PTR(limit))->value;
        uint32_t r1, r2;
        double dval;
        if (lim <= 0.0)
            cl_signal_type_error(limit, "(DOUBLE-FLOAT (0.0d0))", "RANDOM");
        r1 = xorshift128_next(rs);
        r2 = xorshift128_next(rs);
        /* Combine two 32-bit values for ~53-bit precision */
        dval = (((double)(r1 >> 5)) * 67108864.0 + (double)(r2 >> 6))
               / 9007199254740992.0 * lim;
        return cl_make_double_float(dval);
    }

    cl_signal_type_error(limit, "REAL", "RANDOM");
    return CL_NIL;
}

/* --- (make-random-state &optional state) --- */

static CL_Obj bi_make_random_state(CL_Obj *args, int n)
{
    CL_Obj arg = (n > 0) ? args[0] : CL_NIL;
    CL_RandomState *src;
    CL_RandomState *dst;
    CL_Obj result;

    /* arg = T: create fresh state seeded from time */
    if (arg == CL_T) {
        return cl_make_random_state(platform_time_ms() ^ platform_universal_time());
    }

    /* arg = NIL or no arg: copy *random-state* */
    if (CL_NULL_P(arg)) {
        result = cl_make_random_state(0);
        dst = (CL_RandomState *)CL_OBJ_TO_PTR(result);
        /* Derive src only AFTER the alloc — a pointer taken before it
         * dangles once the alloc compacts (copies a garbage seed). */
        src = get_default_random_state();
        dst->s[0] = src->s[0];
        dst->s[1] = src->s[1];
        dst->s[2] = src->s[2];
        dst->s[3] = src->s[3];
        return result;
    }

    /* arg = random-state: copy it */
    if (CL_RANDOM_STATE_P(arg)) {
        result = cl_make_random_state(0);
        dst = (CL_RandomState *)CL_OBJ_TO_PTR(result);
        /* Re-read src from the rooted args[0] after the alloc — the arg
         * local copy is itself stale after compaction. */
        src = (CL_RandomState *)CL_OBJ_TO_PTR(args[0]);
        dst->s[0] = src->s[0];
        dst->s[1] = src->s[1];
        dst->s[2] = src->s[2];
        dst->s[3] = src->s[3];
        return result;
    }

    cl_signal_type_error(arg, "RANDOM-STATE", "MAKE-RANDOM-STATE");
    return CL_NIL;
}

/* --- (random-state-p obj) --- */

static CL_Obj bi_random_state_p(CL_Obj *args, int n)
{
    CL_UNUSED(n);
    return CL_RANDOM_STATE_P(args[0]) ? CL_T : CL_NIL;
}

/* --- Registration --- */

void cl_builtins_random_init(void)
{
    defun("RANDOM", bi_random, 1, 2);
    defun("MAKE-RANDOM-STATE", bi_make_random_state, 0, 1);
    defun("RANDOM-STATE-P", bi_random_state_p, 1, 1);
}
