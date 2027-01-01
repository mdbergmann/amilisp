#!/bin/sh
# Conformance gaps found by loading Coalton (2026-12-31):
#   - tests/amiga/language-gaps.lisp, the portable part
#   - a FASL unit with more than 65535 shared objects and a cycle among them
#   - a structure whose MAKE-LOAD-FORM is just MAKE-LOAD-FORM-SAVING-SLOTS
#   - LOAD-TIME-VALUE in a form that COMPILE-FILE evaluates as well
#   - symbol and package names beyond Latin-1 in a FASL and in an image
#   - ASDF's :AROUND-COMPILE hook, which AmiLisp's compile step has to call
#
# Run: sh tests/test_language_gaps.sh [path-to-amilisp]

AMILISP="${1:-build/host/amilisp}"
case "$AMILISP" in
    /*|[A-Za-z]:/*) ;;
    *) AMILISP="$(cd "$(dirname "$AMILISP")" && pwd)/$(basename "$AMILISP")" ;;
esac
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/shpath.sh"

passed=0
failed=0
TMP="${TMPDIR:-/tmp}/amilisp-gaps-$$"
mkdir -p "$TMP/sys"
trap 'rm -rf "$TMP"' EXIT
NTMP="$(native_path "$TMP")"

run() {
    AMILISP_NO_USERINIT=1 AMILISP_FASL_CACHE_DIR="$NTMP/cache" \
        "$AMILISP" --no-userinit --heap 96M --non-interactive --load "$1" \
        </dev/null 2>&1
}

check() {   # DESC PATTERN OUTPUT
    if printf '%s\n' "$3" | grep -q "$2"; then
        echo "  ok  $1"; passed=$((passed + 1))
    else
        echo "  FAIL  $1"; failed=$((failed + 1))
        printf '%s\n' "$3" | tail -14 | sed 's/^/      | /'
    fi
}

check "portable cases" "^GAPS-DONE 0 failures" \
      "$(run "$(native_path "$HERE/amiga/language-gaps.lisp")")"

# A file is valid UTF-8: a surrogate is written as U+FFFD, not left out.
cat > "$TMP/surrogate.lisp" <<EOF2
(with-open-file (o "$NTMP/sur.txt" :direction :output :if-exists :supersede)
  (write-char #\a o) (write-char (code-char #xD800) o) (write-char #\b o)
  (write-string (concatenate 'string "c" (string (code-char #xDFFF)) "d") o))
(with-open-file (i "$NTMP/sur.txt" :element-type '(unsigned-byte 8))
  (format t "~&SUR=~S~%" (loop for b = (read-byte i nil) while b collect b)))
EOF2
check "a surrogate written to a file" \
      "^SUR=(97 239 191 189 98 99 239 191 189 100)" "$(run "$TMP/surrogate.lisp")"

# One literal holding 70000 distinct conses, a second reference to the last
# of them, and a cycle through the first: ids beyond 16 bits, both as
# definitions and as references.
cat > "$TMP/many.lisp" <<'EOF2'
(defmacro many-literal ()
  (let ((v (make-array 70002)))
    (dotimes (i 70000) (setf (aref v i) (list i)))
    (setf (aref v 70000) (aref v 69999)
          (aref v 70001) v)
    (list 'quote v)))
(defparameter *many* (many-literal))
EOF2
cat > "$TMP/many-comp.lisp" <<EOF2
(compile-file "$NTMP/many.lisp" :output-file "$NTMP/many.fasl")
EOF2
cat > "$TMP/many-load.lisp" <<EOF2
(load "$NTMP/many.fasl")
(when (and (= (length *many*) 70002)
           (loop for i below 70000 always (equal (aref *many* i) (list i)))
           (eq (aref *many* 69999) (aref *many* 70000))
           (not (eq (aref *many* 0) (aref *many* 65536)))
           (eq (aref *many* 70001) *many*))
  (format t "~&MANY-OK~%"))
EOF2
run "$TMP/many-comp.lisp" > "$TMP/many.log"
check "more than 65535 shared objects in one unit" "^MANY-OK" \
      "$(cat "$TMP/many.log"; run "$TMP/many-load.lisp")"

# The structure dump must restore every slot, keep sharing, and stay in use
# (no SETF form per slot); a method that does more must still be honoured.
cat > "$TMP/slots.lisp" <<'EOF2'
(eval-when (:compile-toplevel :load-toplevel :execute)
  (defstruct gs-a x y)
  (defstruct gs-b x y)
  (defmethod make-load-form ((s gs-a) &optional env)
    (make-load-form-saving-slots s :environment env))
  (defmethod make-load-form ((s gs-b) &optional env)
    (make-load-form-saving-slots s :slot-names '(x) :environment env)))
(defmacro gs-literal ()
  (let* ((inner (make-gs-a :x "in" :y 'sym)) (a (make-gs-a :x inner :y inner)))
    (list 'quote (list a (make-gs-b :x 1 :y 2)))))
(defparameter *gs* (gs-literal))
EOF2
cat > "$TMP/slots-comp.lisp" <<EOF2
(compile-file "$NTMP/slots.lisp" :output-file "$NTMP/slots.fasl")
(format t "~&PLAIN ~S PARTIAL ~S~%"
        (null (amilisp::%fasl-load-form (make-gs-a :x 1 :y 2)))
        (null (amilisp::%fasl-load-form (make-gs-b :x 1 :y 2))))
EOF2
cat > "$TMP/slots-load.lisp" <<EOF2
(load "$NTMP/slots.fasl")
(let* ((a (first *gs*)) (i (gs-a-x a)))
  (when (and (gs-a-p i) (eq i (gs-a-y a)) (equal (gs-a-x i) "in")
             (eq (gs-a-y i) 'sym) (eql 1 (gs-b-x (second *gs*)))
             (not (eql 2 (ignore-errors (gs-b-y (second *gs*))))))
    (format t "~&SLOTS-OK~%")))
EOF2
out=$(run "$TMP/slots-comp.lisp")
check "saving all slots uses the structure dump" "^PLAIN T PARTIAL NIL" "$out"
check "saving-slots literals load" "^SLOTS-OK" "$(run "$TMP/slots-load.lisp")"

# LOAD-TIME-VALUE in a form that COMPILE-FILE evaluates too: the FASL must
# evaluate it again, not carry a copy of the compile-time object.
cat > "$TMP/ltv.lisp" <<'EOF2'
(eval-when (:compile-toplevel :load-toplevel :execute)
  (defvar *ltv-cells* (list (list :a) (list :b) (list :c)))
  (defun ltv-cell (k) (assoc k *ltv-cells*)))
(eval-when (:compile-toplevel :load-toplevel :execute)
  (setf (cdr (load-time-value (ltv-cell :a))) 1)
  (defun ltv-b () (load-time-value (ltv-cell :b)))
  (setf (cdr (ltv-b)) 2))
(defmacro ltv-c () (setf (cdr (load-time-value (ltv-cell :c))) 3) nil)
(ltv-c)
(defun ltv-same () (load-time-value (list 1)))
EOF2
cat > "$TMP/ltv-comp.lisp" <<EOF2
(compile-file "$NTMP/ltv.lisp" :output-file "$NTMP/ltv.fasl")
EOF2
cat > "$TMP/ltv-load.lisp" <<EOF2
(load "$NTMP/ltv.fasl")
(when (and (equal *ltv-cells* '((:a . 1) (:b . 2) (:c)))
           (eq (ltv-b) (second *ltv-cells*)) (eq (ltv-same) (ltv-same))
           (progn (macroexpand-1 '(ltv-c)) (eql 3 (cdr (ltv-cell :c)))))
  (format t "~&LTV-OK~%"))
EOF2
run "$TMP/ltv-comp.lisp" > "$TMP/ltv.log"
check "LOAD-TIME-VALUE in forms evaluated while compiling" "^LTV-OK" \
      "$(cat "$TMP/ltv.log"; run "$TMP/ltv-load.lisp")"

# Wide names in a FASL (UTF-8 source; 255 characters make 1021 bytes, which
# a reader with a buffer of 256 dropped) and in a heap image.
lam=$(printf '\316\273')
long=$(printf '%0255d' 0 | sed "s/0/$lam/g")
cat > "$TMP/names.lisp" <<EOF2
(defpackage "P$lam" (:use :cl) (:export "$lam"))
(in-package "P$lam")
(defun $lam (&key $lam) (list $lam '|$long| '#:$lam :$lam))
EOF2
cat > "$TMP/names-comp.lisp" <<EOF2
(compile-file "$NTMP/names.lisp" :output-file "$NTMP/names.fasl")
EOF2
cat > "$TMP/names-check.lisp" <<'EOF2'
(when (> char-code-limit #x10000)
  (let* ((lam (string (code-char #x3bb)))
         (p (find-package (concatenate 'string "P" lam)))
         (long (make-string 255 :initial-element (char lam 0))))
    (destructuring-bind (a b c d) (funcall (find-symbol lam p) (intern lam :keyword) 4)
      (when (and (eql a 4) (eq b (find-symbol long p)) (string= long (symbol-name b))
                 (null (symbol-package c)) (string= c lam)
                 (eq d (intern lam :keyword)))
        (format t "~&NAMES-OK~%")))))
EOF2
cat > "$TMP/names-load.lisp" <<EOF2
(load "$NTMP/names.fasl")
(load "$NTMP/names-check.lisp")
EOF2
cat > "$TMP/names-save.lisp" <<EOF2
(load "$NTMP/names.fasl")
(ext:save-image "$NTMP/names.img")
EOF2
run "$TMP/names-comp.lisp" > "$TMP/names.log"
check "wide names in a FASL" "^NAMES-OK" \
      "$(cat "$TMP/names.log"; run "$TMP/names-load.lisp")"
run "$TMP/names-save.lisp" > "$TMP/names.log"
check "wide names in a heap image" "^NAMES-OK" \
      "$(cat "$TMP/names.log"; AMILISP_NO_USERINIT=1 "$AMILISP" --no-userinit \
          --image "$NTMP/names.img" --non-interactive \
          --load "$NTMP/names-check.lisp" </dev/null 2>&1)"

cat > "$TMP/sys/gaphook.asd" <<'EOF2'
(defpackage :gap-hook (:use :cl) (:export #:around))
(defun gap-hook:around (thunk)
  (let ((*features* (cons :gap-hook-ran *features*))) (funcall thunk)))
(asdf:defsystem "gaphook" :around-compile "gap-hook:around"
  :components ((:file "f")))
EOF2
cat > "$TMP/sys/f.lisp" <<'EOF2'
(defun cl-user::gap-hook-result () #+gap-hook-ran :ran #-gap-hook-ran :not-run)
EOF2
cat > "$TMP/hook.lisp" <<EOF2
(require "asdf")
(asdf:load-asd "$NTMP/sys/gaphook.asd")
(asdf:load-system "gaphook")
(format t "~&HOOK ~S~%" (cl-user::gap-hook-result))
EOF2
check "ASDF :around-compile hook" "^HOOK :RAN" "$(run "$TMP/hook.lisp")"

echo ""
echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ]
