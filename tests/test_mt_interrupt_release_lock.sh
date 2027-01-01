#!/bin/sh
# Regression test: an interrupt or a destroy pending when a WITH-LOCK-HELD
# cleanup calls MP:RELEASE-LOCK must not leave the lock held.
#
# Every call delivers a pending interrupt before it runs.  At the cleanup's
# RELEASE-LOCK that meant: the interrupt function signalled, the thread left
# the cleanup, and the lock stayed held for good (by a dead thread, where it
# ended that way -- the Clamacs REPL's REPL-DETACH in the debugger hung on
# it).  It is delivered at the next safepoint after the release now.
#
# The order is fixed: the body ends by joining the thread that publishes the
# interrupt, so the release is the next call.
#
# Run: sh tests/test_mt_interrupt_release_lock.sh build/host/amilisp

AMILISP="${1:-build/host/amilisp}"

TIMEOUT=$(command -v timeout 2>/dev/null || command -v gtimeout 2>/dev/null || true)
if [ -z "$TIMEOUT" ]; then
    echo "SKIP test_mt_interrupt_release_lock: neither timeout nor gtimeout on PATH"
    exit 0
fi

tmp=$(mktemp "${TMPDIR:-/tmp}/amilisp_mtrel_XXXXXX") || exit 1
trap 'rm -f "$tmp"' EXIT

cat > "$tmp" <<'EOF'
(defun free-p (lk) (and (mp:with-lock-held (lk :timeout 1) t) t))
;; The helper publishes the interrupt and exits; the join returns with it
;; pending, and the release is the holder's next call.
(defun helper (act)
  (let ((me (mp:current-thread)))
    (mp:make-thread (lambda () (funcall act me)))))
(defun hold (lk th-fn act)
  (mp:with-lock-held (lk) (mp:join-thread (funcall th-fn act))))
(defun hold-own-cleanup (lk th-fn act)
  (mp:acquire-lock lk)
  (unwind-protect (mp:join-thread (funcall th-fn act))
    (funcall 'mp:release-lock lk)))
(defun probe (holder act)
  (let* ((lk (mp:make-lock "probe"))
         (th (mp:make-thread
              (lambda ()
                (handler-case (progn (funcall holder lk #'helper act) (identity 1)
                                     (sleep 0.01) (list :missed))
                  (error (c) (list (princ-to-string c) (free-p lk))))))))
    (let ((r (handler-case (mp:join-thread th) (error () :died))))
      (list (if (consp r) r :ended) (free-p lk)))))
(defun int (th) (mp:interrupt-thread th (lambda () (error "int"))))
(defun run ()
  (format t "INT:~s~%" (probe #'hold #'int))
  (format t "INT-OWN:~s~%" (probe #'hold-own-cleanup #'int))
  (format t "DESTROY:~s~%" (second (probe #'hold #'mp:destroy-thread))))
(run)
;; Again with the holders called often enough to be native code.
(defun nothing (x) (declare (ignore x)) nil)
(let ((lk (mp:make-lock)))
  (dotimes (i 300)
    (hold lk (lambda (act) act) (mp:make-thread #'list))))
(dotimes (i 3) (format t "HOT:~s~%" (probe #'hold #'int)))
;; Interrupts at random places: the error is only raised inside the
;; protected form, so the worker survives each one.
(defvar *l* (mp:make-lock "random"))
(defvar *stop* nil) (defvar *inside* nil) (defvar *why* nil) (defvar *hits* 0)
(defun work ()
  (loop until *stop* do
    (handler-case
        (progn (setf *inside* t)
               (mp:with-lock-held (*l*) (nothing 1))
               (setf *inside* nil))
      (error (c)
        (setf *inside* nil)
        (unless (string= "int" (princ-to-string c)) (setf *why* (princ-to-string c)))))))
(let ((w (mp:make-thread #'work))
      (end (+ (get-internal-real-time) (* 2 internal-time-units-per-second))))
  (loop while (and (null *why*) (< (get-internal-real-time) end))
        do (mp:interrupt-thread w (lambda ()
                                    (when *inside*
                                      (setf *inside* nil)
                                      (incf *hits*)
                                      (error "int"))))
           (dotimes (i (random 200)) (nothing i)))
  (setf *stop* t)
  (mp:join-thread w)
  (format t "RANDOM:~s ~s ~s~%" (> *hits* 20) *why* (free-p *l*)))
EOF

pass=0 fail=0
check() { # label, line that must be there, output
    if printf '%s\n' "$3" | grep -qxF -- "$2"; then
        pass=$((pass + 1)); echo "  ok  $1"
    else
        fail=$((fail + 1)); echo "  FAIL  $1 (missing: $2)"; printf '%s\n' "$3" | tail -12
    fi
}

for hot in "" 1; do
    out=$(AMILISP_JIT_HOT=$hot "$TIMEOUT" 60 "$AMILISP" --no-userinit --non-interactive --load "$tmp" </dev/null 2>&1)
    check "WITH-LOCK-HELD releases, the interrupt comes after (hot=$hot)" 'INT:(("int" T) T)' "$out"
    check "so does an UNWIND-PROTECT of one's own (hot=$hot)" 'INT-OWN:(("int" T) T)' "$out"
    check "a destroyed thread leaves the lock free (hot=$hot)" 'DESTROY:T' "$out"
    check "the same after warming up (hot=$hot)" 'HOT:(("int" T) T)' "$out"
    check "interrupts at random places leak nothing (hot=$hot)" 'RANDOM:T NIL T' "$out"
done
echo "test_mt_interrupt_release_lock: $pass passed, $fail failed, $((pass + fail)) total"
[ "$fail" -eq 0 ]
