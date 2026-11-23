/*
 * test_time.c — universal-time encoding/decoding.
 *
 * Regression: encode-universal-time over-counted leap days for the 400-year
 * cycle (the "(truncate (+ y 399) 400)" term should be "(+ y 299)"), so every
 * date in 1901-2000 was encoded one day (86400 s) too large while decode was
 * correct.  This silently shifted local-time timestamps a day into the past
 * (the local-time epoch is a read-time #.(encode-universal-time ... 1 3 2000)),
 * which made the chipi InfluxDB persistence write points outside the retention
 * window.  Absolute values below are UTC universal time = unix + 2208988800.
 */
#include "test.h"
#include <stdlib.h>
#include <time.h>
#include "core/types.h"
#include "core/mem.h"
#include "core/error.h"
#include "core/package.h"
#include "core/symbol.h"
#include "core/reader.h"
#include "core/printer.h"
#include "core/compiler.h"
#include "core/vm.h"
#include "core/builtins.h"
#include "core/repl.h"
#include "platform/platform.h"

static void setup(void)
{
    platform_init();
    cl_thread_init();
    cl_error_init();
    cl_mem_init(CL_DEFAULT_HEAP_SIZE);
    cl_package_init();
    cl_symbol_init();
    cl_reader_init();
    cl_printer_init();
    cl_compiler_init();
    cl_vm_init(0, 0);
    cl_builtins_init();
    cl_repl_init();
}

static void teardown(void)
{
    cl_mem_shutdown();
    platform_shutdown();
}

static const char *eval_print(const char *str)
{
    static char buf[256];
    int err;
    CL_CATCH(err);
    if (err == CL_ERR_NONE) {
        CL_Obj result = cl_eval_string(str);
        cl_prin1_to_string(result, buf, sizeof(buf));
        CL_UNCATCH();
        return buf;
    } else {
        CL_UNCATCH();
        snprintf(buf, sizeof(buf), "ERROR:%d", err);
        return buf;
    }
}

TEST(encode_universal_time_absolute)
{
    /* These all fell in the formerly-broken 1901-2000 range (and the boundary
       just after, 2001, which was already correct). */
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 1 1 1999 0)"), "3124137600");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 1 1 2000 0)"), "3155673600");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 29 2 2000 0)"), "3160771200");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 1 3 2000 0)"), "3160857600");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 1 1 2001 0)"), "3187296000");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 27 6 2026 0)"), "3991507200");
}

TEST(encode_decode_roundtrip_leap_range)
{
    /* encode must be the inverse of (correct) decode across the leap boundary */
    ASSERT_STR_EQ(eval_print(
        "(multiple-value-bind (s mi h d mo y)"
        "    (decode-universal-time (encode-universal-time 33 22 11 29 2 2000 0) 0)"
        "  (list s mi h d mo y))"),
        "(33 22 11 29 2 2000)");
    /* a date well after the boundary still round-trips */
    ASSERT_STR_EQ(eval_print(
        "(multiple-value-bind (s mi h d mo y)"
        "    (decode-universal-time (encode-universal-time 30 45 12 15 6 2025 0) 0)"
        "  (list s mi h d mo y))"),
        "(30 45 12 15 6 2025)");
}

/* --- The local zone (CLHS 25.1.4.1: an omitted time zone means local time
 * with daylight saving applied; the zone returned is hours WEST of Greenwich
 * without daylight saving, and DST-P says whether it is in effect) ---
 *
 * Regression: DECODE-UNIVERSAL-TIME, ENCODE-UNIVERSAL-TIME and
 * GET-DECODED-TIME treated an omitted zone as UTC, so GET-DECODED-TIME was
 * an hour behind the wall clock in a CET winter and two in summer. */

static const char *decode_list(const char *args)
{
    char form[200];
    snprintf(form, sizeof(form),
             "(multiple-value-list (decode-universal-time %s))", args);
    return eval_print(form);
}

TEST(explicit_zone_is_not_local)
{
    /* 3991507200 = 2026-06-27 00:00:00 UTC, a Saturday (day 5). */
    ASSERT_STR_EQ(decode_list("3991507200 0"), "(0 0 0 27 6 2026 5 NIL 0)");
    ASSERT_STR_EQ(decode_list("3991507200 -1"), "(0 0 1 27 6 2026 5 NIL -1)");
    ASSERT_STR_EQ(decode_list("3991507200 5"), "(0 0 19 26 6 2026 4 NIL 5)");
    /* a zone is a rational multiple of 1/3600 */
    ASSERT_STR_EQ(decode_list("3991507200 -11/2"), "(0 30 5 27 6 2026 5 NIL -11/2)");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 30 5 27 6 2026 -11/2)"),
                  "3991507200");
}

TEST(local_zone_roundtrip)
{
    /* Whatever zone this machine is in: encode undoes decode, the zone
     * returned is a rational, and decoding with that zone (plus the hour of
     * daylight saving) gives the same wall clock. */
    ASSERT_STR_EQ(eval_print(
        "(let ((ut 3991550000))"
        "  (multiple-value-bind (s mi h d mo y) (decode-universal-time ut)"
        "    (= ut (encode-universal-time s mi h d mo y))))"), "T");
    ASSERT_STR_EQ(eval_print(
        "(multiple-value-bind (s mi h d mo y dow dst tz)"
        "    (decode-universal-time 3991550000)"
        "  (declare (ignore dow))"
        "  (and (rationalp tz) (<= -24 tz 24)"
        "       (equal (list s mi h d mo y)"
        "              (multiple-value-bind (s mi h d mo y)"
        "                  (decode-universal-time (+ 3991550000 (if dst 3600 0)) tz)"
        "                (list s mi h d mo y)))))"), "T");
    ASSERT_STR_EQ(eval_print("(length (multiple-value-list (get-decoded-time)))"), "9");
    /* a time past what a 32-bit universal time holds (2036) still works */
    ASSERT_STR_EQ(eval_print(
        "(multiple-value-bind (s mi h d mo y)"
        "    (decode-universal-time (encode-universal-time 1 2 3 4 5 2100))"
        "  (list s mi h d mo y))"), "(1 2 3 4 5 2100)");
}

#ifndef _WIN32   /* the Windows CRT reads TZ with US rules only */
static void set_zone(const char *tz)
{
    setenv("TZ", tz, 1);
    tzset();
}

TEST(local_zone_cet_winter_and_summer)
{
    /* POSIX rule string: needs no zone database on the machine. */
    set_zone("CET-1CEST,M3.5.0,M10.5.0/3");

    /* winter: UTC+1, no daylight saving; 2026-01-15 is a Thursday (3) */
    ASSERT_STR_EQ(decode_list("(encode-universal-time 0 30 12 15 1 2026 0)"),
                  "(0 30 13 15 1 2026 3 NIL -1)");
    /* summer: UTC+2, daylight saving, and the zone stays -1 */
    ASSERT_STR_EQ(decode_list("3991507200"), "(0 0 2 27 6 2026 5 T -1)");
    /* local midnight belongs to the previous UTC day */
    ASSERT_STR_EQ(decode_list("(encode-universal-time 0 30 23 26 6 2026 0)"),
                  "(0 30 1 27 6 2026 5 T -1)");

    /* encode reads its components as local time */
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 2 27 6 2026)"), "3991507200");
    ASSERT_STR_EQ(eval_print(
        "(= (encode-universal-time 0 30 13 15 1 2026)"
        "   (encode-universal-time 0 30 12 15 1 2026 0))"), "T");

    /* GET-DECODED-TIME is the local decode of now */
    ASSERT_STR_EQ(eval_print("(nth 8 (multiple-value-list (get-decoded-time)))"), "-1");
}

TEST(local_zone_cet_switch_days)
{
    set_zone("CET-1CEST,M3.5.0,M10.5.0/3");
    /* 2026-03-29: 02:00 CET becomes 03:00 CEST at 01:00 UTC */
    ASSERT_STR_EQ(eval_print(
        "(= (encode-universal-time 0 30 1 29 3 2026)"
        "   (encode-universal-time 0 30 0 29 3 2026 0))"), "T");
    ASSERT_STR_EQ(eval_print(
        "(= (encode-universal-time 0 30 3 29 3 2026)"
        "   (encode-universal-time 0 30 1 29 3 2026 0))"), "T");
    ASSERT_STR_EQ(decode_list("(encode-universal-time 59 59 0 29 3 2026 0)"),
                  "(59 59 1 29 3 2026 6 NIL -1)");
    ASSERT_STR_EQ(decode_list("(encode-universal-time 0 0 1 29 3 2026 0)"),
                  "(0 0 3 29 3 2026 6 T -1)");
    /* 2026-10-25: 03:00 CEST becomes 02:00 CET at 01:00 UTC */
    ASSERT_STR_EQ(eval_print(
        "(= (encode-universal-time 0 30 1 25 10 2026)"
        "   (encode-universal-time 0 30 23 24 10 2026 0))"), "T");
    ASSERT_STR_EQ(eval_print(
        "(= (encode-universal-time 0 30 3 25 10 2026)"
        "   (encode-universal-time 0 30 2 25 10 2026 0))"), "T");
    ASSERT_STR_EQ(decode_list("(encode-universal-time 0 0 1 25 10 2026 0)"),
                  "(0 0 2 25 10 2026 6 NIL -1)");
}

TEST(local_zone_other_zones)
{
    /* west of Greenwich: the zone is positive */
    set_zone("EST5EDT,M3.2.0,M11.1.0");
    ASSERT_STR_EQ(decode_list("3991507200"), "(0 0 20 26 6 2026 4 T 5)");
    ASSERT_STR_EQ(decode_list("(encode-universal-time 0 0 12 15 1 2026 0)"),
                  "(0 0 7 15 1 2026 3 NIL 5)");
    /* a half-hour zone is a ratio */
    set_zone("IST-5:30");
    ASSERT_STR_EQ(decode_list("3991507200"), "(0 30 5 27 6 2026 5 NIL -11/2)");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 30 5 27 6 2026)"), "3991507200");
    /* and UTC is what it always was */
    set_zone("UTC0");
    ASSERT_STR_EQ(decode_list("3991507200"), "(0 0 0 27 6 2026 5 NIL 0)");
    ASSERT_STR_EQ(eval_print("(encode-universal-time 0 0 0 27 6 2026)"), "3991507200");
}
#endif

int main(void)
{
    setup();
    RUN(explicit_zone_is_not_local);
    RUN(local_zone_roundtrip);
#ifndef _WIN32
    RUN(local_zone_cet_winter_and_summer);
    RUN(local_zone_cet_switch_days);
    RUN(local_zone_other_zones);
#endif
    RUN(encode_universal_time_absolute);
    RUN(encode_decode_roundtrip_leap_range);
    teardown();
    REPORT();
}
