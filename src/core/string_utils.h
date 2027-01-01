#ifndef CL_STRING_UTILS_H
#define CL_STRING_UTILS_H

/*
 * String accessor functions — abstract over base strings (TYPE_STRING)
 * and wide strings (TYPE_WIDE_STRING) for dual-string Unicode support.
 *
 * These should be used instead of direct s->data[i] access in code
 * that needs to handle both string types.
 */

#include "types.h"
#include "error.h"

/* Get string length (works for both base and wide strings) */
static inline uint32_t cl_string_length(CL_Obj str)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str))
        return ((CL_WideString *)CL_OBJ_TO_PTR(str))->length;
#endif
    /* Adjustable / fill-pointer character vector (CLHS: a valid STRING).
     * Active length honors the fill pointer. */
    if (CL_STRING_VECTOR_P(str))
        return cl_vector_active_length((CL_Vector *)CL_OBJ_TO_PTR(str));
    return ((CL_String *)CL_OBJ_TO_PTR(str))->length;
}

/* Get character at index as code point (works for both types) */
static inline int cl_string_char_at(CL_Obj str, uint32_t idx)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str))
        return (int)((CL_WideString *)CL_OBJ_TO_PTR(str))->data[idx];
#endif
    if (CL_STRING_VECTOR_P(str)) {
        CL_Vector *v = (CL_Vector *)CL_OBJ_TO_PTR(str);
        CL_Obj ch = cl_vector_data(v)[idx];
        return CL_CHAR_P(ch) ? (int)CL_CHAR_VAL(ch) : 0;
    }
    return (int)(unsigned char)((CL_String *)CL_OBJ_TO_PTR(str))->data[idx];
}

#ifdef CL_WIDE_STRINGS
/* Signals the TYPE-ERROR for a character above #xFF going into a base
 * string, whose storage has one byte per character. */
CL_NORETURN void cl_string_store_too_wide(int ch);
#endif

/* Set character at index (works for both types).  A character that a base
 * string cannot hold is a TYPE-ERROR, never a truncated store; code that
 * builds a new string widens it instead (cl_string_put). */
static inline void cl_string_set_char_at(CL_Obj str, uint32_t idx, int ch)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str)) {
        ((CL_WideString *)CL_OBJ_TO_PTR(str))->data[idx] = (uint32_t)ch;
        return;
    }
#endif
    /* Adjustable / fill-pointer character vector: elements are CL_MAKE_CHAR. */
    if (CL_STRING_VECTOR_P(str)) {
        cl_vector_data((CL_Vector *)CL_OBJ_TO_PTR(str))[idx] = CL_MAKE_CHAR(ch);
        return;
    }
#ifdef CL_WIDE_STRINGS
    if ((uint32_t)ch > 0xFF)
        cl_string_store_too_wide(ch);
#endif
    ((CL_String *)CL_OBJ_TO_PTR(str))->data[idx] = (char)ch;
}

/* cl_string_set_char_at for a string under construction: returns STR, or a
 * wide copy of it when STR is a base string and CH does not fit.  The copy
 * ALLOCATES; the caller continues with the returned string. */
CL_Obj cl_string_put(CL_Obj str, uint32_t idx, int ch);

/* Check if string is a base string (TYPE_STRING) */
static inline int cl_string_is_base(CL_Obj str)
{
    return CL_STRING_P(str);
}

/* Get raw data pointer for base strings only.
 * Caller must ensure str is a base string (TYPE_STRING). */
static inline const char *cl_string_base_data(CL_Obj str)
{
    return ((CL_String *)CL_OBJ_TO_PTR(str))->data;
}

/* Copy a string (preserves type: base→base, wide→wide).
 * Allocates — may trigger GC. Caller must GC-protect inputs. */
CL_Obj cl_string_copy(CL_Obj str);

/* Copy STR (base or wide) into BUF as a NUL-terminated UTF-8 C string,
 * truncating at BUF_SIZE-1 bytes (on a code-point boundary for wide
 * strings).  Returns the number of bytes written (excluding the NUL).
 * The error/debugger report paths use this: a report formatted with any
 * non-ASCII character arrives as a TYPE_WIDE_STRING, and reading it
 * through CL_String->data emits UTF-32 code units as bytes.  Compiled
 * in all builds — without CL_WIDE_STRINGS it is a bounded copy. */
uint32_t cl_string_to_utf8(CL_Obj str, char *buf, uint32_t buf_size);

/* STR as the one-byte string that C code reads through CL_String->data: STR
 * itself when it is one, a fresh UTF-8 copy of a wide string or a character
 * vector (its bytes unchanged in a build without wide strings), and any other
 * object as it is, for the caller's type check.  A builtin that hands a string
 * to C passes its argument through here first, args[i] = ...(args[i]):
 * testing CL_STRING_P alone refuses what MAKE-STRING returns.  Allocates
 * (roots STR itself). */
CL_Obj cl_string_to_bytes(CL_Obj str);

/* Extract substring [start, end).
 * Allocates — may trigger GC. Caller must GC-protect inputs. */
CL_Obj cl_string_substring(CL_Obj str, uint32_t start, uint32_t end);

/* --- UTF-8 codec --- */
/* Pure codecs with no wide-string dependency — compiled (and used, e.g. the
 * reader and PROVIDE/REQUIRE's character string designator) in ALL builds,
 * so they are declared OUTSIDE the CL_WIDE_STRINGS guard.  They were once
 * inside it, which left non-wide builds on C89 implicit declarations —
 * a link fluke on Amiga and a hard compile error under -std=c99. */

/* Encode a Unicode code point as UTF-8 into buf (must have room for 4 bytes).
 * Returns the number of bytes written (1–4), or 0 on invalid code point. */
int cl_utf8_encode(int codepoint, char *buf);

/* Decode one UTF-8 character from buf (up to buflen bytes available).
 * Sets *codepoint to the decoded value.
 * Returns the number of bytes consumed (1–4), or 0 on invalid/truncated. */
int cl_utf8_decode(const unsigned char *buf, uint32_t buflen, int *codepoint);

/* The same pair for text that stays inside the runtime -- the buffers of
 * string streams, the reader, READ-LINE, FORMAT.  CODE-CHAR makes characters
 * of the surrogate codes #xD800..#xDFFF too; UTF-8 has no form for them, and
 * these two use the three bytes the scheme would give, so that no character
 * is lost on the way through a buffer. */
int cl_utf8_encode_any(int codepoint, char *buf);
int cl_utf8_decode_any(const unsigned char *buf, uint32_t buflen, int *codepoint);

/* For text that leaves the runtime (file, socket, console): always valid
 * UTF-8, U+FFFD in place of a surrogate. */
int cl_utf8_encode_external(int codepoint, char *buf);

/* --- Symbol and package names ---
 * A name is stored as a base string, one byte per character, and all of C
 * reads it that way.  A name with a character above #xFF is stored as
 * CL_NAME_MARK followed by UTF-8.  A name that begins with the character of
 * that code (y with diaeresis) is stored so too: two names never share their
 * bytes, and lookup, hashing, FASLs and images need not know about it.
 * Strings from Lisp become names here, and names strings again. */
#define CL_NAME_MARK 0xFF

/* STR is a base string whose characters are the bytes of the name. */
static inline int cl_name_plain_p(CL_Obj str)
{
    CL_String *s;
    if (!CL_STRING_P(str)) return 0;
    s = (CL_String *)CL_OBJ_TO_PTR(str);
    return s->length == 0 || (unsigned char)s->data[0] != CL_NAME_MARK;
}

/* Store the name bytes for the string (any kind) or character STR in BUF and
 * return their number.  Nothing past SIZE is written: a result above SIZE
 * means that BUF is too small.  Does not allocate. */
uint32_t cl_name_bytes(CL_Obj str, char *buf, uint32_t size);

/* The name object for a string of any kind or a character: STR itself when it
 * is plain, else a fresh base string.  Allocates (roots STR itself). */
CL_Obj cl_string_to_name(CL_Obj str);

/* The string a name stands for: NAME itself when it is plain, else a fresh
 * string.  Allocates (roots NAME itself).  A build without wide strings
 * cannot represent a name with a character above #xFF and returns NAME. */
CL_Obj cl_name_to_string(CL_Obj name);

/* cl_name_to_string over the list NAMES: a fresh list, or NAMES itself when
 * all are plain.  With PAIRS, NAMES is an alist by name.  Allocates (roots
 * NAMES itself).  Defined in builtins_package.c. */
CL_Obj cl_names_to_strings(CL_Obj names, int pairs);

/* The next character of the name bytes P..END; *WIDE is the state, 0 at the
 * start.  Returns the bytes consumed. */
uint32_t cl_name_next_char(const char *p, const char *end, int *wide, int *ch);

/* Whether the CL_NAME_MARK byte at P, in the C text ending at END, starts an
 * encoded name.  Text also carries the plain character of that code; an
 * encoded name has a UTF-8 sequence of several bytes after its mark. */
int cl_name_mark_at(const char *p, const char *end);

/* A Lisp string from the C text of a message, which may contain names. */
CL_Obj cl_message_to_string(const char *msg);

#ifdef CL_WIDE_STRINGS
/* Widen a base string to a wide string (allocates — may trigger GC).
 * Returns a new TYPE_WIDE_STRING. Caller must GC-protect inputs. */
CL_Obj cl_string_widen(CL_Obj base_str);

/* Narrow a wide string to a base string if all chars <= 255.
 * Returns TYPE_STRING if possible, or the original wide string if not. */
CL_Obj cl_string_narrow(CL_Obj wide_str);

/* Convert a wide string to a NUL-terminated UTF-8 C string.
 * Writes at most buf_size-1 bytes plus NUL.
 * Returns the number of bytes written (excluding NUL). */
uint32_t cl_wide_string_to_utf8(CL_Obj wide_str, char *buf, uint32_t buf_size);

/* Decode a UTF-8 byte buffer into a CL string.
 * If all bytes are <= 127, creates a base string; otherwise a wide string.
 * For the runtime's own buffers: surrogates as cl_utf8_encode_any writes them.
 * Allocates — may trigger GC. */
CL_Obj cl_utf8_to_cl_string(const char *buf, uint32_t len);
#endif

#endif /* CL_STRING_UTILS_H */
