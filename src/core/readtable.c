#include "readtable.h"
#include "symbol.h"
#include "vm.h"
#include "mem.h"
#include "thread.h"
#include "../platform/platform_thread.h"
#include <string.h>

CL_Readtable cl_readtable_pool[CL_RT_POOL_SIZE];
uint32_t cl_readtable_alloc_mask = 0;
void *cl_readtable_rwlock = NULL;

void cl_readtable_init(void)
{
    CL_Readtable *std;
    int i;

    if (!cl_readtable_rwlock)
        platform_rwlock_init(&cl_readtable_rwlock);

    memset(cl_readtable_pool, 0, sizeof(cl_readtable_pool));
    cl_readtable_alloc_mask = 0;

    /* Set up slot 0: standard readtable */
    std = &cl_readtable_pool[0];

    /* Default: all constituent */
    for (i = 0; i < CL_RT_CHARS; i++) {
        std->syntax[i] = CL_CHAR_CONSTITUENT;
        std->macro_fn[i] = CL_NIL;
        std->dispatch_fn[i] = CL_NIL;
    }

    /* Whitespace characters */
    std->syntax[' ']  = CL_CHAR_WHITESPACE;
    std->syntax['\t'] = CL_CHAR_WHITESPACE;
    std->syntax['\n'] = CL_CHAR_WHITESPACE;
    std->syntax['\r'] = CL_CHAR_WHITESPACE;
    std->syntax['\f'] = CL_CHAR_WHITESPACE;

    /* Terminating macro characters (macro_fn = CL_NIL means built-in) */
    std->syntax['(']  = CL_CHAR_TERM_MACRO;
    std->syntax[')']  = CL_CHAR_TERM_MACRO;
    std->syntax['\''] = CL_CHAR_TERM_MACRO;
    std->syntax[';']  = CL_CHAR_TERM_MACRO;
    std->syntax['"']  = CL_CHAR_TERM_MACRO;
    std->syntax['`']  = CL_CHAR_TERM_MACRO;
    std->syntax[',']  = CL_CHAR_TERM_MACRO;

    /* Non-terminating macro character: # */
    std->syntax['#']  = CL_CHAR_NONTERM_MACRO;

    /* Single escape: backslash */
    std->syntax['\\'] = CL_CHAR_ESCAPE;

    /* Multiple escape: pipe */
    std->syntax['|']  = CL_CHAR_MULTI_ESCAPE;

    /* Copy slot 0 -> slot 1 (user-modifiable initial readtable) */
    memcpy(&cl_readtable_pool[1], &cl_readtable_pool[0], sizeof(CL_Readtable));

    /* Mark slots 0 and 1 as allocated */
    cl_readtable_alloc_mask = 0x03; /* bits 0 and 1 */
}

CL_Readtable *cl_readtable_get(int idx)
{
    if (idx < 0 || idx >= CL_RT_POOL_SIZE)
        return &cl_readtable_pool[1]; /* fallback to default user */
    return &cl_readtable_pool[idx];
}

CL_Readtable *cl_readtable_current(void)
{
    CL_Obj rt_val;
    int idx;
    rt_val = cl_symbol_value(SYM_STAR_READTABLE);
    if (CL_FIXNUM_P(rt_val)) {
        idx = CL_FIXNUM_INT32(rt_val);
        if (idx >= 0 && idx < CL_RT_POOL_SIZE)
            return &cl_readtable_pool[idx];
    }
    return &cl_readtable_pool[1]; /* fallback */
}

/* --- Characters >= CL_RT_CHARS ---
 *
 * `high` is a list of entries (key syntax . fn).  The key is the character
 * object for a macro character and the fixnum code for a dispatch sub-char,
 * so one list serves both.  A list is never modified once it is stored: a
 * setter builds a new one, which is why COPY-READTABLE may share it and a
 * reader on another thread may walk it without the lock. */
static CL_Obj high_entry(const CL_Readtable *rt, CL_Obj key)
{
    CL_Obj l;
    for (l = rt->high; !CL_NULL_P(l); l = cl_cdr(l)) {
        CL_Obj e = cl_car(l);
        if (cl_car(e) == key) return cl_cdr(e);
    }
    return CL_NIL;
}

static void high_set(int idx, CL_Obj key, uint8_t syntax, CL_Obj fn)
{
    CL_Obj l = cl_readtable_pool[idx].high;
    CL_Obj out = CL_NIL;

    CL_GC_PROTECT(l);
    CL_GC_PROTECT(out);
    CL_GC_PROTECT(fn);
    if (syntax != CL_CHAR_CONSTITUENT || !CL_NULL_P(fn)) {
        CL_Obj e = cl_cons(CL_MAKE_FIXNUM(syntax), fn);
        e = cl_cons(key, e);
        out = cl_cons(e, CL_NIL);
    }
    for (; !CL_NULL_P(l); l = cl_cdr(l)) {
        if (cl_car(cl_car(l)) != key)
            out = cl_cons(cl_car(l), out);
    }
    if (CL_MT()) platform_rwlock_wrlock(cl_readtable_rwlock);
    cl_readtable_pool[idx].high = out;
    if (CL_MT()) platform_rwlock_unlock(cl_readtable_rwlock);
    CL_GC_UNPROTECT(3);
}

uint8_t cl_readtable_syntax(const CL_Readtable *rt, int ch)
{
    CL_Obj e;
    if (ch < 0) return CL_CHAR_CONSTITUENT;
    if (ch < CL_RT_CHARS) return rt->syntax[ch];
    if (CL_NULL_P(rt->high)) return CL_CHAR_CONSTITUENT;
    e = high_entry(rt, CL_MAKE_CHAR(ch));
    return CL_NULL_P(e) ? CL_CHAR_CONSTITUENT
                        : (uint8_t)CL_FIXNUM_INT32(cl_car(e));
}

CL_Obj cl_readtable_macro_fn(const CL_Readtable *rt, int ch)
{
    if (ch < 0) return CL_NIL;
    if (ch < CL_RT_CHARS) return rt->macro_fn[ch];
    if (CL_NULL_P(rt->high)) return CL_NIL;
    return cl_cdr(high_entry(rt, CL_MAKE_CHAR(ch)));
}

CL_Obj cl_readtable_dispatch_fn(const CL_Readtable *rt, int sub_ch)
{
    if (sub_ch < 0) return CL_NIL;
    if (sub_ch < CL_RT_CHARS) return rt->dispatch_fn[sub_ch];
    if (CL_NULL_P(rt->high)) return CL_NIL;
    return cl_cdr(high_entry(rt, CL_MAKE_FIXNUM(sub_ch)));
}

void cl_readtable_set_macro(int idx, int ch, uint8_t syntax, CL_Obj fn)
{
    if (ch >= CL_RT_CHARS) {
        high_set(idx, CL_MAKE_CHAR(ch), syntax, fn);
        return;
    }
    if (CL_MT()) platform_rwlock_wrlock(cl_readtable_rwlock);
    cl_readtable_pool[idx].syntax[ch] = syntax;
    cl_readtable_pool[idx].macro_fn[ch] = fn;
    if (CL_MT()) platform_rwlock_unlock(cl_readtable_rwlock);
}

void cl_readtable_set_dispatch(int idx, int sub_ch, CL_Obj fn)
{
    if (sub_ch >= CL_RT_CHARS) {
        high_set(idx, CL_MAKE_FIXNUM(sub_ch), CL_CHAR_CONSTITUENT, fn);
        return;
    }
    if (CL_MT()) platform_rwlock_wrlock(cl_readtable_rwlock);
    cl_readtable_pool[idx].dispatch_fn[sub_ch] = fn;
    if (CL_MT()) platform_rwlock_unlock(cl_readtable_rwlock);
}

int cl_readtable_copy(int from, int to)
{
    if (from < 0 || from >= CL_RT_POOL_SIZE)
        return -1;

    if (cl_readtable_rwlock) platform_rwlock_wrlock(cl_readtable_rwlock);

    if (to == -1) {
        /* Allocate a new slot */
        int i;
        for (i = 2; i < CL_RT_POOL_SIZE; i++) {
            if (!(cl_readtable_alloc_mask & (1u << i))) {
                to = i;
                break;
            }
        }
        if (to == -1) {
            /* Try to reclaim unreferenced slots */
            cl_readtable_reclaim();
            for (i = 2; i < CL_RT_POOL_SIZE; i++) {
                if (!(cl_readtable_alloc_mask & (1u << i))) {
                    to = i;
                    break;
                }
            }
        }
        if (to == -1) {
            if (cl_readtable_rwlock) platform_rwlock_unlock(cl_readtable_rwlock);
            return -1; /* No free slots */
        }
    }

    if (to < 0 || to >= CL_RT_POOL_SIZE) {
        if (cl_readtable_rwlock) platform_rwlock_unlock(cl_readtable_rwlock);
        return -1;
    }

    memcpy(&cl_readtable_pool[to], &cl_readtable_pool[from], sizeof(CL_Readtable));
    cl_readtable_alloc_mask |= (1u << to);
    if (cl_readtable_rwlock) platform_rwlock_unlock(cl_readtable_rwlock);
    return to;
}

void cl_readtable_free(int idx)
{
    if (idx < 2 || idx >= CL_RT_POOL_SIZE)
        return; /* Don't free slots 0 or 1 */
    if (cl_readtable_rwlock) platform_rwlock_wrlock(cl_readtable_rwlock);
    cl_readtable_alloc_mask &= ~(1u << idx);
    if (cl_readtable_rwlock) platform_rwlock_unlock(cl_readtable_rwlock);
}

/* Reclaim readtable slots not referenced by *readtable* or
   any saved binding on the dynamic binding stack. */
void cl_readtable_reclaim(void)
{
    uint32_t in_use = 0x03; /* slots 0 and 1 are always in use */
    int i, idx;
    CL_Obj rt_cur;

    /* Mark current *readtable* value */
    rt_cur = cl_symbol_value(SYM_STAR_READTABLE);
    if (CL_FIXNUM_P(rt_cur)) {
        idx = CL_FIXNUM_INT32(rt_cur);
        if (idx >= 0 && idx < CL_RT_POOL_SIZE)
            in_use |= (1u << idx);
    }

    /* Mark slots referenced by saved bindings on the dynamic stack */
    for (i = 0; i < cl_dyn_top; i++) {
        if (cl_dyn_stack[i].symbol == SYM_STAR_READTABLE) {
            CL_Obj val = cl_dyn_stack[i].old_value;
            if (CL_FIXNUM_P(val)) {
                idx = CL_FIXNUM_INT32(val);
                if (idx >= 0 && idx < CL_RT_POOL_SIZE)
                    in_use |= (1u << idx);
            }
        }
    }

    /* Free any allocated slot that's not in use */
    cl_readtable_alloc_mask &= in_use;
}

