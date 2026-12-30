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
;;;; After 2 the task's nesting count is too low: the diagnostic set it to
;;;; "not forbidden" while the task still owed one Permit() per Forbid() it was
;;;; in -- ours, and usually a second one inside the clock call the spin makes.
;;;; WC-LEVEL reads the count and settles it exactly, before anything else is
;;;; done: this is the Shell's own process, so a count left at -2 would make
;;;; every Forbid() of the legs after this one do nothing (until 2026-12-30 it
;;;; did, and they hung at random: the Shell in exec's wait list, marked
;;;; running, its signal delivered).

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

;; ExecBase->TDNestCnt, the running task's count: -1 = not forbidden.
(defun wc-nesting ()
  (let ((n (ffi:peek-u8 (ffi:make-foreign-pointer
                         (+ (ffi:peek-u32 (ffi:make-foreign-pointer 4)) #x127)))))
    (if (> n 127) (- n 256) n)))

(defun wc-level ()
  (loop for n = (wc-nesting)
        until (= n -1)
        do (if (< n -1)
               (amiga.raw.exec:forbid)
               (amiga.raw.exec:permit))))

(defun wc-has (text &rest needles)
  (every (lambda (needle) (search needle text)) needles))

;; warm both functions up: under Forbid() nothing may compile or collect
(wc-spin 0)
(wc-level)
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
  (wc-level)
  (let* ((forbidden (wc-report))
         (caught (wc-has forbidden
                         "ran FORBIDDEN for 5 s without a break"
                         "the diagnostic broke that Forbid()"))
         (level (= (wc-nesting) -1)))
    (format t "WEDGE-DIAG forbidden spin reported: ~A~%" (and caught t))
    (format t "WEDGE-DIAG nesting count level again: ~A~%" level)
    (format t "~A~%" (if (and task-dump caught level)
                         "WEDGE-DIAG-PASSED"
                         "WEDGE-DIAG-FAILED"))))
