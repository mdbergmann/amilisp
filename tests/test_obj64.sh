#!/bin/sh
# What the object word's width reaches beyond arithmetic (specs/obj64.md):
# compare-and-swap, hashing, object and array sizes, grown bit vectors
# across a compaction, integers in FASLs, the FASL cache's name and heap
# images.  Everything here holds in both layouts -- `make test` and
# `make test OBJ64=1` run it, and `make test-gc-stress` in either one.
# (Arithmetic itself: tests/test_int_edges.sh.)
#
# Usage: sh tests/test_obj64.sh <path-to-amilisp>

AMILISP="${1:-build/host/amilisp}"
. "$(dirname "$0")/shpath.sh"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/amilisp-obj64.XXXXXX") || exit 1
trap 'rm -rf "$WORK"' EXIT
WORKN=$(native_path "$WORK")
pass=0; fail=0

check() {   # name expected actual
    if [ "$2" = "$3" ]; then
        pass=$((pass + 1)); echo "  ok  $1"
    else
        fail=$((fail + 1)); echo "  FAIL  $1 (expected '$2', got '$3')"
    fi
}

cat > "$WORK/consts.lisp" <<'L'
(defstruct o64 (wide 1099511627776) (neg -4611686018427387904))
(defun o64-consts ()
  (list 1073741823 1073741824 -1073741824 -1073741825 4294967301
        4611686018427387903 -4611686018427387904 4611686018427387904
        #(1099511627776 5) '(:k . -1099511627776)))
(defun o64-slots () (let ((o (make-o64))) (list (o64-wide o) (o64-neg o))))
L

cat > "$WORK/t.lisp" <<'L'
(defmacro r (name form)
  `(format t "~&~A ~S~%" ,name (handler-case ,form (error (c) (type-of c)))))
(defvar *k* (expt 2 32))

;; Two words that differ only above bit 32 are not EQ: the swap must miss.
(r "cas-miss" (let ((c (cons (+ *k* 5) nil)))
                (mp:cas (car c) 5 :swapped)
                (= (car c) (+ *k* 5))))
(r "cas-hit" (let* ((old (+ *k* 5)) (c (cons old nil)))
               (mp:cas (car c) old (* 3 *k*))
               (= (car c) (* 3 *k*))))

;; Keys that share their low 32 bits stay apart, in tables and in EQUAL ones.
(r "hash" (let ((ok t))
            (dolist (test '(eql equal equalp) ok)
              (let ((h (make-hash-table :test test)))
                (dotimes (i 100) (setf (gethash (+ 7 (* i *k*)) h) i))
                (dotimes (i 100)
                  (unless (eql i (gethash (+ 7 (* i *k*)) h)) (setq ok nil)))
                (unless (= 100 (hash-table-count h)) (setq ok nil))))))
(r "sxhash" (= (sxhash (+ 7 (* 3 *k*))) (sxhash (+ (* 3 *k*) 7))))

(r "random" (let ((high nil) (ok t))
              (dotimes (i 200 (and ok high))
                (let ((x (random (expt 2 61))))
                  (unless (and (integerp x) (<= 0 x) (< x (expt 2 61))) (setq ok nil))
                  (when (> x *k*) (setq high t))))))

;; An index or a count past 32 bits is refused, never wrapped to a small one.
(r "aref-wrap" (aref (vector 1 2 3) (1+ *k*)))
(r "make-array-wrap" (make-array (+ *k* 2)))
(r "nth-wrap" (nth (1+ *k*) '(1 2 3)))

;; A bit vector grown past its storage refers to the new one by an arena
;; offset in its packed words, which a compaction has to forward.
(let ((v (make-array 10 :element-type 'bit :adjustable t :fill-pointer 0))
      (junk nil))
  (dotimes (i 700) (vector-push-extend (if (zerop (mod i 7)) 1 0) v)
    (when (zerop (mod i 100)) (push (make-list 50) junk)))
  (setq junk nil)
  (dotimes (i 3) (make-list 2000) (ext:gc))
  (r "grown-bits" (list (length v) (count 1 v) (aref v 693) (aref v 694)))
  (setq v (adjust-array v 900 :initial-element 1 :fill-pointer 900))
  (ext:gc)
  (r "adjusted-bits" (list (length v) (count 1 v))))

;; Past the 32-bit layout's 8 MB object where the layout has room for it.
(r "big-vector"
   (or (< array-total-size-limit 2000000)
       (let ((v (make-array 2000000 :initial-element 0)))
         (setf (aref v 1999999) (list 1 2 3))
         (ext:gc)
         (and (equal (aref v 1999999) '(1 2 3)) (= (length v) 2000000)))))
L
cat >> "$WORK/t.lisp" <<L
(r "fasl" (progn (load (compile-file "$WORKN/consts.lisp" :output-file "$WORKN/consts.fasl"))
                 (equalp (funcall 'o64-consts)
                         (list (1- (expt 2 30)) (expt 2 30) (- (expt 2 30)) (- -1 (expt 2 30))
                               (+ *k* 5) (1- (expt 2 62)) (- (expt 2 62)) (expt 2 62)
                               (vector (expt 2 40) 5) (cons :k (- (expt 2 40)))))))
(r "fasl-slots" (equal (funcall 'o64-slots) (list (expt 2 40) (- (expt 2 62)))))
(format t "~&WORD ~A~%" (integer-length most-positive-fixnum))
L
out=$("$AMILISP" --no-userinit --non-interactive --heap 64M --load "$WORKN/t.lisp" </dev/null 2>&1)
got() { printf '%s\n' "$out" | sed -n "s/^$1 //p" | tail -1; }

check "a swap compares the whole word" T "$(got cas-miss)"
check "a swap on a wide integer" T "$(got cas-hit)"
check "keys equal in their low 32 bits stay apart" T "$(got hash)"
check "SXHASH of a wide integer is stable" T "$(got sxhash)"
check "RANDOM covers a limit past 32 bits" T "$(got random)"
check "MAKE-ARRAY refuses a wrapping size" 1 "$(got make-array-wrap | grep -c ERROR)"
check "AREF refuses a wrapping index" 1 "$(got aref-wrap | grep -c ERROR)"
check "NTH past the end" NIL "$(got nth-wrap)"
check "a grown bit vector follows its moved storage" "(700 100 1 0)" "$(got grown-bits)"
check "an adjusted bit vector follows its moved storage" "(900 100)" "$(got adjusted-bits)"
check "a vector past 8 MB" T "$(got big-vector)"
check "integers of every width through a FASL" T "$(got fasl)"
check "wide slot defaults through a FASL" T "$(got fasl-slots)"

# The layouts must not share cached FASLs.
word=$(got WORD)
case "$word" in 62) want=1 ;; 30) want=0 ;; *) want="a word of 30 or 62 bits" ;; esac
AMILISP_FASL_CACHE_DIR="$WORKN/cache" "$AMILISP" --no-userinit --non-interactive \
    --eval "(compile-file \"$WORKN/consts.lisp\")" </dev/null >/dev/null 2>&1
check "the FASL cache directory names the layout" "$want" \
    "$(ls "$WORK/cache" | grep -c -e '-obj64$')"

# A heap image keeps wide integers (roots and cells are words of the layout).
"$AMILISP" --no-userinit --non-interactive --heap 16M \
    --eval '(defvar *o64* (list (expt 2 40) (- (expt 2 62)) (expt 2 90)))' \
    --eval "(ext:save-image \"$WORKN/o64.img\")" </dev/null >/dev/null 2>&1
out=$("$AMILISP" --image "$WORKN/o64.img" --no-userinit --non-interactive --heap 16M \
    --eval '(format t "~&IMG ~S~%" (equal *o64* (list (expt 2 40) (- (expt 2 62)) (expt 2 90))))' \
    </dev/null 2>&1)
check "wide integers through a heap image" T "$(got IMG)"

# An image of the other layout is refused: needs the other layout's binary,
# so only when its build directory is there.
case "$AMILISP" in
    */host/amilisp)       other=${AMILISP%/host/amilisp}/host-obj64/amilisp ;;
    */host-obj64/amilisp) other=${AMILISP%/host-obj64/amilisp}/host/amilisp ;;
    *) other= ;;
esac
if [ -n "$other" ] && [ -x "$other" ]; then
    out=$("$other" --image "$WORKN/o64.img" --no-userinit --non-interactive \
        --eval '(format t "~&IMG ~S~%" (boundp (quote *o64*)))' </dev/null 2>&1)
    check "the other layout refuses the image" "" "$(got IMG | grep T)"
fi

echo "$pass passed, $fail failed, $((pass + fail)) total"
[ "$fail" -eq 0 ]
