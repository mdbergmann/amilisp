# 64-bit object word (`OBJ64=1`)

Status: steps 1 to 3 in the tree; step 4 open.

## Goal

On 64-bit hosts a fixnum has 63 bits, so integer code past 2^30 no longer
allocates. The 32-bit layout stays the default, and the only one on AmigaOS
and MorphOS. One source tree, one build switch.

**Hard rule: the Amiga binary does not pay for this.** After every step, build
`make -f Makefile.cross amiga` before and after and compare. Step 1 must be
byte-identical. Later steps may differ only where unavoidable, and the size
difference is stated in the commit message. 64-bit logic goes behind
`#ifdef CL_OBJ64` or into macros that collapse to the old expression.
Baseline 2027-01-01 (5ab37fbc): 959,364 bytes, text 867,208.

## Layout

| | default | `CL_OBJ64` |
|---|---|---|
| `CL_Obj` | `uint32_t` | `uint64_t` |
| `CL_Fix` (holds any fixnum) | `int32_t` | `int64_t` |
| fixnum | 31 bits | 63 bits |
| heap reference | 32-bit arena offset | the same, zero-extended |
| heap header (`CL_HdrWord`) | 32 bits, size field 23 bits | 64 bits, size field 31 bits |
| largest object | 8 MB | 2 GB |
| `ARRAY-DIMENSION-LIMIT`, `ARRAY-TOTAL-SIZE-LIMIT` | 2^20 | 2^27 |
| cons | 12 bytes, 16 on a 64-bit host | 24 bytes |

Tag bits are unchanged. The `10` tag has room for immediate single-floats
later. The arena stays capped at 4 GB.

The header was widened (decided 2027-01-01) because 8-byte slots would
otherwise have halved the longest vector. Most objects had 4 bytes of padding
after the old header, so they do not grow; strings and a few small objects take
up to 8 bytes more.

## Reading a fixnum in C

- `CL_FIXNUM_INT32(obj)`: an index, count, size or small code. Saturates to
  the `int32_t` range, so the range check that follows still rejects 2^40.
- `CL_FIXNUM_VAL(obj)` into a `CL_Fix`: the full value (arithmetic,
  comparison, printing, hashing).
- An explicit `(uint32_t)CL_FIXNUM_VAL(obj)` only where truncation modulo
  2^32 is meant, such as an FFI poke. It silences the compiler.

## The arm64 JIT

`jit_a64.c` is one source for both layouts. `OBJ_SIZE`, `OBJ_SHIFT` and
`OBJ_SF` (the instruction width) describe the object word; an instruction that
touches a `CL_Obj` uses them, one on a 32-bit field (`sp`, `mv_count`, the
frame's `ip`) does not. Three places differ beyond the width:

- `*` takes the 128-bit product (`mul` + `smulh`) and goes to the helper unless
  the high word is the sign of the low one.
- The header type is read as the upper half of the 64-bit header.
- The short `ldur` form reaches 32 operand-stack slots instead of 64; longer
  offsets go through x17, as before.

A heap reference stays a zero-extended 32-bit offset, so the address of an
object, a direct call's cell (generation and callee in one 64-bit word) and the
unbound test are the same code in both.

## FASLs and images

- The FASL wire format does not change. An integer in the 31-bit range keeps
  `FASL_TAG_FIXNUM`; a larger one is written as a bignum. The 64-bit reader
  sign-extends the first and normalizes the second to a fixnum.
- FASLs shipped for the Amiga are built by a 32-bit-layout host binary, so no
  64-bit `most-positive-fixnum` or fixnum type decision is baked in.
- The FASL cache directory ends in `-obj64` in the 64-bit layout. An image of
  the other layout is refused: the struct sizes in its fingerprint differ.

## Steps

1. **Preparation.** `CL_Fix`, `CL_FIXNUM_INT32`, `sizeof(CL_Obj)` for
   hard-coded word sizes. No behavior change.
2. **Interpreter.** `make host OBJ64=1` in `build/host-obj64`. Takes
   every gate: `make test OBJ64=1`, `make test-gc-stress OBJ64=1`,
   `make test-memleak OBJ64=1`, and `GC=immix` with it.
   Tests for the layout: `tests/test_int_edges.sh` (arithmetic around 2^30,
   2^32, 2^62 and 2^64, also in the Amiga suite) and `tests/test_obj64.sh`.
3. **arm64 JIT** (`jit_a64.c`), then bench-opt and sento against the default:
   `docs/benchmarks.md`, 2027-01-01. `make test-jit-eager OBJ64=1` joins the
   gates; `tests/test_jit_a64_walk.sh` has the layout's own checks (P2-WIDE-MUL
   to P2-MANY-CONSTANTS).
4. **Default on 64-bit hosts**, if the numbers hold up.

From step 2 on, the host suites and gc-stress run in both layouts. The 32-bit
host build stays the stand-in for the Amiga.
