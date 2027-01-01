# 64-bit object word (`OBJ64=1`)

Status: step 1 in the tree; steps 2-4 open.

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

Tag bits are unchanged. The `10` tag has room for immediate single-floats
later. The arena stays capped at 4 GB.

## Reading a fixnum in C

- `CL_FIXNUM_INT32(obj)`: an index, count, size or small code. Saturates to
  the `int32_t` range, so the range check that follows still rejects 2^40.
- `CL_FIXNUM_VAL(obj)` into a `CL_Fix`: the full value (arithmetic,
  comparison, printing, hashing).
- An explicit `(uint32_t)CL_FIXNUM_VAL(obj)` only where truncation modulo
  2^32 is meant, such as an FFI poke. It silences the compiler.

## FASLs and images

- The FASL wire format does not change. An integer in the 31-bit range keeps
  `FASL_TAG_FIXNUM`; a larger one is written as a bignum. The 64-bit reader
  sign-extends the first and normalizes the second to a fixnum.
- FASLs shipped for the Amiga are built by a 32-bit-layout host binary, so no
  64-bit `most-positive-fixnum` or fixnum type decision is baked in.
- The FASL cache directory and the image header carry the word size.

## Steps

1. **Preparation.** `CL_Fix`, `CL_FIXNUM_INT32`, `sizeof(CL_Obj)` for
   hard-coded word sizes. No behavior change.
2. **Interpreter.** `make host OBJ64=1` in its own build directory, JIT off,
   through `make test` and `make test-gc-stress`.
   The worklist is what clang reports with
   `-DCL_OBJ64 -Wshorten-64-to-32 -Wall -Wextra`, plus what it cannot see:
   - explicit casts around `CL_FIXNUM_VAL`
   - fixnum `+ - *` overflow checks (the 32-bit trick of a wider sum does not
     carry over to `*`), and bignum code that assumes a fixnum is 2 limbs
   - `uint32_t` variables and tables that hold a `CL_Obj`
   - `platform_atomic_cas` on a cell, which is 32 bits wide
   - image roots, written as 4 bytes each
   - `GC_BYTECODE_TAIL` relocations, which patch 4 bytes
3. **arm64 JIT** (`jit_a64.c`), then bench-opt and sento against the default.
4. **Default on 64-bit hosts**, if the numbers hold up.

From step 2 on, the host suites and gc-stress run in both layouts. The 32-bit
host build stays the stand-in for the Amiga.

## Open decision

The heap header has a 23-bit size field, so an object is at most 8 MB. With
8-byte slots the longest general vector drops from about 2M to about 1M
elements. Either accept it or widen the header under `CL_OBJ64` (4 bytes of
padding follow it in most objects anyway). Decide in step 2.
