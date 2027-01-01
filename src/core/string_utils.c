#include "string_utils.h"
#include "mem.h"
#include "../platform/platform.h"
#include <string.h>
#include <stdio.h>

/* Materialize a range [start,end) of an adjustable/fill-pointer character
 * vector (CL_STRING_VECTOR_P) into a fresh simple string.  Picks a wide
 * string if any char exceeds 255 (when wide strings are enabled), else a
 * base TYPE_STRING.  Allocates — GC-protects vobj across the allocation and
 * re-fetches the data pointer afterward (the source may have moved). */
static CL_Obj string_vector_range_to_string(CL_Obj vobj, uint32_t start, uint32_t end)
{
    uint32_t i, n = end - start;
    CL_Obj result;
    CL_Vector *v;
    CL_Obj *data;
    CL_GC_PROTECT(vobj);
#ifdef CL_WIDE_STRINGS
    {
        int wide = 0;
        v = (CL_Vector *)CL_OBJ_TO_PTR(vobj);
        data = cl_vector_data(v);
        for (i = 0; i < n; i++) {
            CL_Obj ch = data[start + i];
            if (CL_CHAR_P(ch) && (uint32_t)CL_CHAR_VAL(ch) > 255) { wide = 1; break; }
        }
        result = wide ? cl_make_wide_string(NULL, n) : cl_make_string(NULL, n);
    }
#else
    result = cl_make_string(NULL, n);
#endif
    CL_GC_UNPROTECT(1);
    v = (CL_Vector *)CL_OBJ_TO_PTR(vobj);
    data = cl_vector_data(v);
    for (i = 0; i < n; i++) {
        CL_Obj ch = data[start + i];
        cl_string_set_char_at(result, i, CL_CHAR_P(ch) ? CL_CHAR_VAL(ch) : 0);
    }
    return result;
}

CL_Obj cl_string_copy(CL_Obj str)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str)) {
        CL_WideString *ws = (CL_WideString *)CL_OBJ_TO_PTR(str);
        return cl_make_wide_string(ws->data, ws->length);
    }
#endif
    if (CL_STRING_VECTOR_P(str))
        return string_vector_range_to_string(str, 0, cl_string_length(str));
    {
        CL_String *s = (CL_String *)CL_OBJ_TO_PTR(str);
        return cl_make_string(s->data, s->length);
    }
}

/* --- Symbol and package names (see string_utils.h) --- */

int cl_utf8_encode_any(int ch, char *out)
{
    uint32_t c = (uint32_t)ch;
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

uint32_t cl_name_next_char(const char *p, const char *end, int *wide, int *ch)
{
    const unsigned char *s = (const unsigned char *)p;
    uint32_t avail = (uint32_t)(end - p), used = 0, n, i;
    int c;

    if (*s == CL_NAME_MARK && avail > 1) {
        *wide = 1;
        s++; avail--; used = 1;
    }
    c = *s;
    n = !*wide || c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : c < 0xF8 ? 4 : 1;
    if (n > avail) n = 1;
    for (i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) n = 1;
    if (n > 1) {
        c &= 0x7F >> n;
        for (i = 1; i < n; i++) c = (c << 6) | (s[i] & 0x3F);
    }
    *ch = c;
    return used + n;
}

int cl_name_mark_at(const char *p, const char *end)
{
    const unsigned char *s = (const unsigned char *)p + 1;
    const unsigned char *e = (const unsigned char *)end;

    while (s < e && *s != CL_NAME_MARK) {
        uint32_t i, n;
        if (*s < 0x80) { s++; continue; }
        n = *s < 0xC2 ? 0 : *s < 0xE0 ? 2 : *s < 0xF0 ? 3 : *s < 0xF5 ? 4 : 0;
        if (n == 0 || n > (uint32_t)(e - s)) return 0;
        for (i = 1; i < n; i++)
            if ((s[i] & 0xC0) != 0x80) return 0;
        return 1;
    }
    return 0;
}

/* Decode the bytes P..END; the characters go to OUT unless it is CL_NIL.
 * Returns their number and stores the highest code in *MAX.  With MESSAGE the
 * bytes are text around names: a CL_NAME_MARK may be a plain character, and
 * a wide build reads the rest as UTF-8 (a file name) or, where it is not
 * valid as that, as the characters of a plain name. */
static uint32_t name_decode(const char *p, const char *end, CL_Obj out, int *max,
                            int message)
{
    uint32_t n = 0;
    int wide = 0, ch;
#ifdef CL_WIDE_STRINGS
    wide = message;
#endif
    *max = 0;
    while (p < end) {
        if (message && (unsigned char)*p == CL_NAME_MARK &&
            !cl_name_mark_at(p, end)) {
            ch = CL_NAME_MARK;
            p++;
        } else {
            p += cl_name_next_char(p, end, &wide, &ch);
        }
        if (ch > *max) *max = ch;
        if (!CL_NULL_P(out)) cl_string_set_char_at(out, n, ch);
        n++;
    }
    return n;
}

uint32_t cl_name_bytes(CL_Obj str, char *buf, uint32_t size)
{
    int is_char = CL_CHAR_P(str);
    uint32_t len = is_char ? 1 : cl_string_length(str);
    uint32_t i, n = 0;
    int encode = 0;

#define NAME_CH(i) (is_char ? (int)CL_CHAR_VAL(str) : cl_string_char_at(str, i))
    for (i = 0; i < len && !encode; i++) {
        int ch = NAME_CH(i);
        encode = ch > 0xFF || (i == 0 && ch == CL_NAME_MARK);
    }
#ifndef CL_WIDE_STRINGS
    /* What cl_name_to_string could not decode is the name already. */
    if (encode && CL_STRING_P(str)) {
        CL_String *s = (CL_String *)CL_OBJ_TO_PTR(str);
        int max;
        name_decode(s->data, s->data + len, CL_NIL, &max, 0);
        if (max > 0xFF) encode = 0;
    }
#endif
    if (encode) {
        if (n < size) buf[n] = (char)CL_NAME_MARK;
        n++;
    }
    for (i = 0; i < len; i++) {
        char enc[4];
        uint32_t k, m = 1;
        if (encode) m = (uint32_t)cl_utf8_encode_any(NAME_CH(i), enc);
        else enc[0] = (char)NAME_CH(i);
        for (k = 0; k < m; k++, n++)
            if (n < size) buf[n] = enc[k];
    }
#undef NAME_CH
    return n;
}

CL_Obj cl_string_to_name(CL_Obj str)
{
    CL_Obj name;
    uint32_t n;

    if (cl_name_plain_p(str)) return str;
    n = cl_name_bytes(str, NULL, 0);
    CL_GC_PROTECT(str);
    name = cl_make_string(NULL, n);
    CL_GC_UNPROTECT(1);
    cl_name_bytes(str, ((CL_String *)CL_OBJ_TO_PTR(name))->data, n);
    return name;
}

CL_Obj cl_name_to_string(CL_Obj name)
{
    CL_String *s;
    CL_Obj str;
    uint32_t n;
    int max;

    if (!CL_STRING_P(name) || cl_name_plain_p(name)) return name;
    s = (CL_String *)CL_OBJ_TO_PTR(name);
    n = name_decode(s->data, s->data + s->length, CL_NIL, &max, 0);
#ifndef CL_WIDE_STRINGS
    if (max > 0xFF) return name;
#endif
    CL_GC_PROTECT(name);
#ifdef CL_WIDE_STRINGS
    str = max > 0xFF ? cl_make_wide_string(NULL, n) : cl_make_string(NULL, n);
#else
    str = cl_make_string(NULL, n);
#endif
    CL_GC_UNPROTECT(1);
    s = (CL_String *)CL_OBJ_TO_PTR(name);
    name_decode(s->data, s->data + s->length, str, &max, 0);
    return str;
}

CL_Obj cl_message_to_string(const char *msg)
{
    uint32_t len = (uint32_t)strlen(msg);
#ifdef CL_WIDE_STRINGS
    /* Wide from #x80 on: the report is used as a format control, and FORMAT
     * reads the bytes of a byte string as UTF-8. */
    int max;
    uint32_t n = name_decode(msg, msg + len, CL_NIL, &max, 1);
    if (max > 0x7F) {
        CL_Obj str = cl_make_wide_string(NULL, n);
        name_decode(msg, msg + len, str, &max, 1);
        return str;
    }
#else
    if (memchr(msg, CL_NAME_MARK, len)) {
        int max;
        uint32_t n = name_decode(msg, msg + len, CL_NIL, &max, 1);
        if (max <= 0xFF) {
            CL_Obj str = cl_make_string(NULL, n);
            name_decode(msg, msg + len, str, &max, 1);
            return str;
        }
    }
#endif
    return cl_make_string(msg, len);
}

uint32_t cl_string_to_utf8(CL_Obj str, char *buf, uint32_t buf_size)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str))
        return cl_wide_string_to_utf8(str, buf, buf_size);
#endif
    {
        CL_String *s = (CL_String *)CL_OBJ_TO_PTR(str);
        uint32_t n = s->length;
        uint32_t limit = (buf_size > 0) ? buf_size - 1 : 0;
        if (n > limit) n = limit;
        memcpy(buf, s->data, n);
        if (buf_size > 0) buf[n] = '\0';
        return n;
    }
}

CL_Obj cl_string_substring(CL_Obj str, uint32_t start, uint32_t end)
{
#ifdef CL_WIDE_STRINGS
    if (CL_WIDE_STRING_P(str)) {
        CL_WideString *ws = (CL_WideString *)CL_OBJ_TO_PTR(str);
        return cl_make_wide_string(ws->data + start, end - start);
    }
#endif
    if (CL_STRING_VECTOR_P(str))
        return string_vector_range_to_string(str, start, end);
    {
        CL_String *s = (CL_String *)CL_OBJ_TO_PTR(str);
        return cl_make_string(s->data + start, end - start);
    }
}

CL_Obj cl_string_to_bytes(CL_Obj str)
{
    uint32_t i, len, pos = 0;
    CL_Obj result;
    char u8[4];

    if (CL_STRING_P(str) || !(CL_ANY_STRING_P(str) || CL_STRING_VECTOR_P(str)))
        return str;
    len = cl_string_length(str);
#ifdef CL_WIDE_STRINGS
#define BYTES_OF(ch) cl_utf8_encode((ch), u8)
#else
#define BYTES_OF(ch) (u8[0] = (char)(ch), 1)
#endif
    for (i = 0; i < len; i++) {
        int nb = BYTES_OF(cl_string_char_at(str, i));
        pos += nb ? (uint32_t)nb : 1;
    }
    CL_GC_PROTECT(str);
    result = cl_make_string(NULL, pos);
    CL_GC_UNPROTECT(1);
    for (i = pos = 0; i < len; i++) {
        int nb = BYTES_OF(cl_string_char_at(str, i));
        if (nb == 0) { nb = 1; u8[0] = '?'; }   /* a lone surrogate */
        memcpy(((CL_String *)CL_OBJ_TO_PTR(result))->data + pos, u8, (size_t)nb);
        pos += (uint32_t)nb;
    }
#undef BYTES_OF
    return result;
}

CL_Obj cl_string_put(CL_Obj str, uint32_t idx, int ch)
{
#ifdef CL_WIDE_STRINGS
    if ((uint32_t)ch > 0xFF && CL_STRING_P(str))
        str = cl_string_widen(str);
#endif
    cl_string_set_char_at(str, idx, ch);
    return str;
}

#ifdef CL_WIDE_STRINGS

void cl_string_store_too_wide(int ch)
{
    cl_signal_type_error(CL_MAKE_CHAR(ch), "BASE-CHAR",
                         "storing into a one-byte string (use MAKE-STRING)");
}

CL_Obj cl_string_widen(CL_Obj base_str)
{
    CL_String *s = (CL_String *)CL_OBJ_TO_PTR(base_str);
    uint32_t len = s->length;
    uint32_t i;
    CL_WideString *ws;
    CL_Obj result;

    CL_GC_PROTECT(base_str);
    result = cl_make_wide_string(NULL, len);
    CL_GC_UNPROTECT(1);

    /* Re-deref after allocation (GC may have moved nothing, but base_str
       is arena-relative so pointer is still valid) */
    s = (CL_String *)CL_OBJ_TO_PTR(base_str);
    ws = (CL_WideString *)CL_OBJ_TO_PTR(result);
    for (i = 0; i < len; i++)
        ws->data[i] = (uint32_t)(unsigned char)s->data[i];
    return result;
}

CL_Obj cl_string_narrow(CL_Obj wide_str)
{
    CL_WideString *ws = (CL_WideString *)CL_OBJ_TO_PTR(wide_str);
    uint32_t len = ws->length;
    uint32_t i;
    CL_String *s;
    CL_Obj result;

    /* Check if all characters fit in a byte */
    for (i = 0; i < len; i++) {
        if (ws->data[i] > 255)
            return wide_str;  /* Can't narrow */
    }

    CL_GC_PROTECT(wide_str);
    result = cl_make_string(NULL, len);
    CL_GC_UNPROTECT(1);

    ws = (CL_WideString *)CL_OBJ_TO_PTR(wide_str);
    s = (CL_String *)CL_OBJ_TO_PTR(result);
    for (i = 0; i < len; i++)
        s->data[i] = (char)ws->data[i];
    s->data[len] = '\0';
    return result;
}

#endif /* CL_WIDE_STRINGS */

/* --- UTF-8 codec ---
 * cl_utf8_encode / cl_utf8_decode are pure codecs with no wide-string
 * dependency, and are used unconditionally across the runtime (builtins_io,
 * builtins_pathname, builtins_stream, printer, reader, stream, ...) — including
 * in non-wide (Amiga) builds.  They therefore live OUTSIDE the CL_WIDE_STRINGS
 * guard; without this the Amiga build fails to link (undefined cl_utf8_encode).
 */

int cl_utf8_encode(int cp, char *buf)
{
    if (cp < 0) return 0;
    if (cp <= 0x7F) {
        buf[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        /* Reject surrogates (U+D800..U+DFFF) */
        if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
        buf[0] = (char)(0xE0 | (cp >> 12));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp <= 0x10FFFF) {
        buf[0] = (char)(0xF0 | (cp >> 18));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (cp & 0x3F));
        return 4;
    }
    return 0;  /* Code point out of range */
}

static int utf8_decode(const unsigned char *buf, uint32_t buflen, int *codepoint,
                       int surrogates)
{
    unsigned char b0;
    int cp, expected;

    if (buflen == 0) return 0;
    b0 = buf[0];

    if (b0 <= 0x7F) {
        *codepoint = b0;
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0) {
        cp = b0 & 0x1F;
        expected = 2;
    } else if ((b0 & 0xF0) == 0xE0) {
        cp = b0 & 0x0F;
        expected = 3;
    } else if ((b0 & 0xF8) == 0xF0) {
        cp = b0 & 0x07;
        expected = 4;
    } else {
        /* Invalid lead byte or continuation byte */
        *codepoint = 0xFFFD;  /* replacement character */
        return 1;
    }

    if ((uint32_t)expected > buflen) {
        /* Truncated sequence */
        *codepoint = 0xFFFD;
        return 1;
    }

    {
        int i;
        for (i = 1; i < expected; i++) {
            if ((buf[i] & 0xC0) != 0x80) {
                /* Invalid continuation byte */
                *codepoint = 0xFFFD;
                return 1;
            }
            cp = (cp << 6) | (buf[i] & 0x3F);
        }
    }

    /* Reject overlong encodings */
    if ((expected == 2 && cp < 0x80) ||
        (expected == 3 && cp < 0x800) ||
        (expected == 4 && cp < 0x10000)) {
        *codepoint = 0xFFFD;
        return expected;
    }

    /* Reject surrogates and out-of-range */
    if ((cp >= 0xD800 && cp <= 0xDFFF && !surrogates) || cp > 0x10FFFF) {
        *codepoint = 0xFFFD;
        return expected;
    }

    *codepoint = cp;
    return expected;
}

int cl_utf8_decode(const unsigned char *buf, uint32_t buflen, int *codepoint)
{
    return utf8_decode(buf, buflen, codepoint, 0);
}

int cl_utf8_decode_any(const unsigned char *buf, uint32_t buflen, int *codepoint)
{
    return utf8_decode(buf, buflen, codepoint, 1);
}

int cl_utf8_encode_external(int ch, char *buf)
{
    int nb = cl_utf8_encode(ch, buf);
    return nb > 0 ? nb : cl_utf8_encode(0xFFFD, buf);
}

#ifdef CL_WIDE_STRINGS  /* wide-string <-> UTF-8 conversion helpers */

uint32_t cl_wide_string_to_utf8(CL_Obj wide_str, char *buf, uint32_t buf_size)
{
    CL_WideString *ws = (CL_WideString *)CL_OBJ_TO_PTR(wide_str);
    uint32_t i, pos = 0;
    uint32_t limit = (buf_size > 0) ? buf_size - 1 : 0;

    for (i = 0; i < ws->length && pos < limit; i++) {
        char tmp[4];
        int nb = cl_utf8_encode((int)ws->data[i], tmp);
        int j;
        if (nb == 0) nb = 1, tmp[0] = '?';  /* fallback for invalid */
        if (pos + (uint32_t)nb > limit) break;
        for (j = 0; j < nb; j++)
            buf[pos++] = tmp[j];
    }
    if (buf_size > 0) buf[pos] = '\0';
    return pos;
}

CL_Obj cl_utf8_to_cl_string(const char *buf, uint32_t len)
{
    uint32_t i;
    int has_multibyte = 0;

    /* Quick scan: if all bytes <= 0x7F, it's pure ASCII → base string */
    for (i = 0; i < len; i++) {
        if ((unsigned char)buf[i] > 0x7F) {
            has_multibyte = 1;
            break;
        }
    }

    if (!has_multibyte)
        return cl_make_string(buf, len);

    /* Decode UTF-8 into a wide string */
    {
        /* First pass: count code points */
        uint32_t cp_count = 0;
        uint32_t pos = 0;
        while (pos < len) {
            int cp;
            int nb = cl_utf8_decode_any((const unsigned char *)buf + pos,
                                        len - pos, &cp);
            if (nb == 0) break;
            cp_count++;
            pos += (uint32_t)nb;
        }

        /* Allocate wide string and decode again */
        {
            CL_Obj result = cl_make_wide_string(NULL, cp_count);
            CL_WideString *ws = (CL_WideString *)CL_OBJ_TO_PTR(result);
            uint32_t ci = 0;
            pos = 0;
            while (pos < len && ci < cp_count) {
                int cp;
                int nb = cl_utf8_decode_any((const unsigned char *)buf + pos,
                                            len - pos, &cp);
                if (nb == 0) break;
                ws->data[ci++] = (uint32_t)cp;
                pos += (uint32_t)nb;
            }
            return result;
        }
    }
}

#endif /* CL_WIDE_STRINGS */

/* platform.h: the environment lookup with the pre-rename fallback.  An
 * AMILISP_<X> variable that is not set is looked up as CLAMIGA_<X> (what it
 * was called before 0.12); any other name is passed through unchanged. */
const char *platform_getenv(const char *name, char *buf, int bufsize)
{
    const char *v = platform_getenv_raw(name, buf, bufsize);
    /* An empty value counts as unset (the runtime's convention, so a child
     * can clear an inherited export with AMILISP_X=), and an unset new name
     * falls back to the old one. */
    if ((v == NULL || v[0] == '\0') && strncmp(name, "AMILISP_", 8) == 0) {
        char legacy[128];
        if (snprintf(legacy, sizeof(legacy), "CLAMIGA_%s", name + 8)
            < (int)sizeof(legacy))
            v = platform_getenv_raw(legacy, buf, bufsize);
    }
    return v;
}

/* platform_getenv for one-shot reads where the caller has no buffer of its
 * own (startup and diagnostic switches): the value lives in a static buffer
 * until the next call, so it is not for concurrent or repeated use. */
const char *platform_getenv_s(const char *name)
{
    static char buf[256];
    return platform_getenv(name, buf, (int)sizeof(buf));
}
