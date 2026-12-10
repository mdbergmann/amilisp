;;;; wedge-check.lisp -- the wedge-diagnostic leg of the Amiga suite.
;;;;
;;;; call-on-ustartup runs this with AMILISP_WEDGE_DIAG=2 and
;;;; AMILISP_WEDGE_DIAG_FILE=AmiLisp:build/amiga/wedge-check.log
;;;; (platform_thread_amiga.c).  Two things a stuck process looks like:
;;;;
;;;;  1. it runs and says nothing -- the watcher process must write what
;;;;     every task of the program is doing: the Lisp threads' GC flags, the
;;;;     collector's counters, the semaphores, each task's exec state;
;;;;  2. it spins inside Forbid() -- nothing else can run then, the watcher
;;;;     included, so the vertical-blank server must record the task, break
;;;;     the Forbid() after 5 s and let the watcher write that down.
;;;;
;;;; After 2 the task's nesting count is one too low (the diagnostic set it
;;;; to "not forbidden" under a Forbid() the task still owes a Permit() for),
;;;; so the check takes one more Forbid() to stand level again before it
;;;; exits.  A leg of its own for that reason.

(require "amiga/raw/exec")

(defun wc-spin (seconds)
  (let ((end (+ (get-internal-real-time) (* seconds 1000))))
    (loop while (< (get-internal-real-time) end))))

(defun wc-report ()
  (with-open-file (s "build/amiga/wedge-check.log" :if-does-not-exist nil)
    (if s
        (with-output-to-string (text)
          (loop for line = (read-line s nil) while line
                do (write-line line text)))
        "")))

(defun wc-has (text &rest needles)
  (every (lambda (needle) (search needle text)) needles))

;; warm both functions up: under Forbid() nothing may compile or collect
(wc-spin 0)
(wc-report)

;; output is what the watcher counts as progress: the silence starts here,
;; whatever the boot took
(format t "WEDGE-DIAG check starts~%")
(finish-output)
(wc-spin 4)                             ; silent for 4 s: dumps at 2 s
(let* ((silent (wc-report))
       (task-dump (wc-has silent
                          "wedge dump 1: no output for 2 s"
                          "lisp: stw_in_progress=0 threads=1"
                          "tid=0 status=1 live=1 gc_req=0 stopped=0 safe=0"
                          "heap: arena=8388608 bump="
                          "sem gc_mutex"
                          "state=3(ready)"
                          "code: ")))
  (format t "WEDGE-DIAG silent run reported: ~A~%" (and task-dump t))
  (finish-output)
  (amiga.raw.exec:forbid)
  (wc-spin 7)                           ; caught at 5 s, written by 6 s
  (amiga.raw.exec:permit)
  (let* ((forbidden (wc-report))
         (caught (wc-has forbidden
                         "ran FORBIDDEN for 5 s without a break"
                         "the diagnostic broke that Forbid()")))
    (when caught (amiga.raw.exec:forbid))   ; level again, see above
    (format t "WEDGE-DIAG forbidden spin reported: ~A~%" (and caught t))
    (format t "~A~%" (if (and task-dump caught)
                         "WEDGE-DIAG-PASSED"
                         "WEDGE-DIAG-FAILED"))))
