#include "test.h"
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
#include "core/stream.h"
#include "platform/platform.h"

/* 12MB heap — boot.lisp + CLOS + ASDF live data is ~11.1MB */
#define ASDF_HEAP_SIZE (12 * 1024 * 1024)

static void setup(void)
{
    platform_init();
    cl_thread_init();
    cl_error_init();
    cl_mem_init(ASDF_HEAP_SIZE);
    cl_package_init();
    cl_symbol_init();
    cl_reader_init();
    cl_printer_init();
    cl_compiler_init();
    cl_vm_init(0, 0);
    cl_stream_init();
    cl_builtins_init();
    cl_repl_init();  /* Loads boot.lisp + CLOS via (require "clos") */
}

static void teardown(void)
{
    cl_mem_shutdown();
    platform_shutdown();
}

/* Helper: eval a string, return printed result */
static const char *eval_print(const char *str)
{
    static char buf[512];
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
        cl_vm.sp = 0;
        cl_vm.fp = 0;
        return buf;
    }
}

/* Helper: load a file, return 0 on success, error code on failure */
static int load_file(const char *path)
{
    int err; CL_CATCH(err);
    if (err == CL_ERR_NONE) {
        cl_load_file(path);
        CL_UNCATCH();
        return 0;
    } else {
        CL_UNCATCH();
        cl_vm.sp = 0;
        cl_vm.fp = 0;
        return err;
    }
}

TEST(clos_loaded)
{
    /* CLOS must be available before ASDF can load.
     * defclass/defgeneric/defmethod are compiler special forms (not fboundp).
     * Check for CLOS runtime primitives instead. */
    ASSERT_STR_EQ(eval_print("(fboundp 'make-instance)"), "T");
    ASSERT_STR_EQ(eval_print("(fboundp 'find-class)"), "T");
    ASSERT_STR_EQ(eval_print("(not (null (find-class 'standard-class)))"), "T");
}

TEST(load_asdf)
{
    int err = load_file("lib/asdf.lisp");
    ASSERT_EQ_INT(err, 0);
}

TEST(asdf_package_exists)
{
    ASSERT_STR_EQ(eval_print("(package-name (find-package \"ASDF\"))"),
                  "\"ASDF/INTERFACE\"");
}

/* UIOP's ENSURE-PACKAGE takes the symbols of used packages in bulk on AmiLisp
 * (lib/asdf.lisp): the result and every conflict must be the original's. */
TEST(define_package_use)
{
    eval_print("(uiop:define-package :dp-a (:use) (:export #:x #:y))");
    eval_print("(uiop:define-package :dp-b (:use) (:export #:x #:z))");
    /* Re-exported, its own, an inherited name in :EXPORT, plain inherited */
    eval_print("(uiop:define-package :dp-c (:use :dp-a :cl) (:reexport :dp-a) (:export #:own #:car))");
    ASSERT_STR_EQ(eval_print(
        "(mapcar (lambda (n) (multiple-value-bind (s st) (find-symbol n :dp-c)"
        " (list (package-name (symbol-package s)) st))) '(\"X\" \"Y\" \"OWN\" \"CAR\" \"CDR\"))"),
        "((\"DP-A\" :EXTERNAL) (\"DP-A\" :EXTERNAL) (\"DP-C\" :EXTERNAL)"
        " (\"COMMON-LISP\" :EXTERNAL) (\"COMMON-LISP\" :INHERITED))");
}

TEST(define_package_use_conflicts)
{
#define DP_ERR(form) "(handler-case (progn (eval '" form ") :none)" \
                     " (error (e) (substitute #\\' #\\\" (princ-to-string e))))"
#define DP_HOME(n, p) "(package-name (symbol-package (find-symbol \"" n "\" " p ")))"
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-d (:use :dp-a :dp-b))")),
                  "\"Can't inherit 'X' from 'DP-B', it is inherited from 'DP-A'\"");
    /* The same between packages DP-E uses already */
    eval_print("(let ((x (find-symbol \"X\" :dp-b))) (unexport x :dp-b)"
               " (make-package :dp-e :use '(:dp-b :dp-a)) (export x :dp-b))");
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-e (:use :dp-a :dp-b))")),
                  "\"Can't inherit 'X' from 'DP-B', it is inherited from 'DP-A'\"");
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-f (:use :dp-a) (:import-from :dp-b #:x))")),
                  "\"Can't inherit 'X' from 'DP-A', it is imported from 'DP-B'\"");
    /* :SHADOW and :MIX resolve it */
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-g (:use :dp-a :dp-b) (:shadow #:x))")), ":NONE");
    ASSERT_STR_EQ(eval_print(DP_HOME("X", ":dp-g")), "\"DP-G\"");
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-h (:mix :dp-b :dp-a))")), ":NONE");
    ASSERT_STR_EQ(eval_print(DP_HOME("X", ":dp-h")), "\"DP-B\"");
    /* A present symbol gives way to the used package's */
    eval_print("(progn (make-package :dp-i :use nil) (intern \"Y\" :dp-i))");
    ASSERT_STR_EQ(eval_print(DP_ERR("(uiop:define-package :dp-i (:use :dp-a))")), ":NONE");
    ASSERT_STR_EQ(eval_print(DP_HOME("Y", ":dp-i")), "\"DP-A\"");
#undef DP_ERR
#undef DP_HOME
}

TEST(asdf_version)
{
    ASSERT_STR_EQ(eval_print("(symbol-value (find-symbol \"*ASDF-VERSION*\" \"ASDF\"))"),
                  "\"3.3.7\"");
}

int main(void)
{
    test_init();
    setup();

    RUN(clos_loaded);
    RUN(load_asdf);
    RUN(asdf_package_exists);
    RUN(asdf_version);
    RUN(define_package_use);
    RUN(define_package_use_conflicts);

    teardown();
    REPORT();
}
