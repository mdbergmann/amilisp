;;;; Integer arithmetic around the word boundaries: 2^30 (the 32-bit
;;;; layout's fixnum limit), 2^31, 2^32, 2^62 (the 64-bit layout's, make host
;;;; OBJ64=1) and 2^64.  The results do not depend on the layout, so the host
;;;; (tests/test_int_edges.sh, both layouts and under GC stress) and the Amiga
;;;; suite (run-tests.lisp) run this one file.
;;;;
;;;; Each operator is applied to every operand (pair) of *IE-VALUES*, as a
;;;; compiled form on variables; the printed results are folded into a
;;;; checksum.  The expected checksums were computed with Python integers.
;;;; (ie-run) returns the list of (operator got expected) that differ.

(defpackage :int-edges (:use :common-lisp) (:export #:ie-run))
(in-package :int-edges)

(defvar *ie-values*
  '(0 1 -1 2
    -3 32768 -46341 1073741823
    -1073741824 1073741824 -1073741825 2147483647
    -2147483648 4294967295 4294967296 -4294967297
    3037000500 -3037000499 281474976710661 9007199254740993
    2305843009213693952 4611686018427387903 -4611686018427387904 4611686018427387904
    -4611686018427387905 9223372036854775807 -9223372036854775808 18446744073709551616
    -18446744073709551619))

(defun ie-sum (h x)
  (let ((s (write-to-string x)))
    (dotimes (i (length s))
      (setq h (mod (+ (* h 31) (char-code (char s i))) 1000003)))
    (mod (+ (* h 31) 32) 1000003)))

(defvar *ie-failures* nil)

(defun ie-check (name got expected)
  (unless (equal got expected)
    (push (list name got expected) *ie-failures*)))

(defmacro ie-pairs (name expected form &optional nonzero)
  `(let ((h 7))
     (dolist (a *ie-values*)
       (dolist (b *ie-values*)
         (unless (and ,nonzero (eql b 0))
           (setq h (ie-sum h ,form)))))
     (ie-check ,name h ,expected)))

(defmacro ie-singles (name expected form)
  `(let ((h 7))
     (dolist (a *ie-values*)
       (setq h (ie-sum h ,form)))
     (ie-check ,name h ,expected)))

(defun ie-run ()
  (setq *ie-failures* nil)
  (ie-pairs "+" 516268 (+ a b))
  (ie-pairs "-" 605561 (- a b))
  (ie-pairs "*" 433460 (* a b))
  (ie-pairs "truncate" 816799 (multiple-value-list (truncate a b)) t)
  (ie-pairs "floor" 166348 (multiple-value-list (floor a b)) t)
  (ie-pairs "round" 805755 (multiple-value-list (round a b)) t)
  (ie-pairs "mod+rem" 247112 (list (mod a b) (rem a b)) t)
  (ie-pairs "gcd" 702353 (gcd a b))
  (ie-pairs "logand" 89988 (logand a b))
  (ie-pairs "logior" 646915 (logior a b))
  (ie-pairs "logxor" 766820 (logxor a b))
  (ie-pairs "compare" 837212 (list (< a b) (> a b) (<= a b) (>= a b) (= a b) (eql a b)))
  (ie-pairs "min+max" 377642 (list (min a b) (max a b)))
  (ie-singles "negate" 294828
    (list (- a) (abs a) (lognot a) (1+ a) (1- a)))
  (ie-singles "bits" 35859
    (list (integer-length a) (logcount a)))
  (ie-singles "logbitp" 132234
    (mapcar (lambda (i) (logbitp i a)) '(0 1 29 30 31 32 61 62 63 64 90)))
  (ie-singles "ash" 471017
    (mapcar (lambda (i) (ash a i)) '(0 1 2 15 29 30 31 32 47 61 62 63 64 -1 -2 -29 -30 -31 -32 -61 -62 -63 -64 -90)))
  (ie-singles "isqrt" 464420
    (isqrt (abs a)))
  (ie-singles "bases" 647080
    (list (write-to-string a :base 2 :radix nil) (write-to-string a :base 16 :radix nil) (write-to-string a :base 36 :radix nil)))
  (ie-singles "reader" 833814
    (list (read-from-string (write-to-string a)) (read-from-string (concatenate 'string "#x" (write-to-string a :base 16 :radix nil))) (read-from-string (concatenate 'string "#b" (write-to-string a :base 2 :radix nil)))))
  ;; A float equals the one integer it denotes, not its neighbours.
  (ie-check "float=" (list (= 9007199254740992 9007199254740992d0)
                           (= 9007199254740993 9007199254740992d0)
                           (= (expt 2 62) (scale-float 1d0 62))
                           (= (1- (expt 2 62)) (scale-float 1d0 62))
                           (= (- (expt 2 62)) (scale-float -1d0 62)))
            '(t nil t nil t))
  (ie-check "float floor" (list (floor (scale-float 1d0 62)) (floor (scale-float -1d0 62))
                                (truncate 1073741824.5d0) (round 4294967296.5d0))
            '(4611686018427387904 -4611686018427387904 1073741824 4294967296))
  (reverse *ie-failures*))
