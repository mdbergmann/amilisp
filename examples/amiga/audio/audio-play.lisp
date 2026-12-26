;;; audio-play.lisp — a tune on Paula through audio.device (AMIGA.AUDIO)
;;;
;;;   amilisp --load examples/amiga/audio/audio-play.lisp
;;;
;;; The plain-Paula sibling of ahi-play.lisp: no AHI needed, 8-bit
;;; samples in chip RAM, one handle per hardware channel.  It plays
;;;
;;;   1. a melody with a bass line on two channels, the classic Amiga
;;;      way: one 32-byte waveform, looped (:CYCLES 0), and the Paula
;;;      period alone makes the pitch;
;;;   2. a chord on every channel it can get (four on a free Paula);
;;;   3. a bell, a one-shot sample that ends by itself, polled with
;;;      PLAYING-P.
;;;
;;; RUN returns a plist of what it did.  Without a free audio.device
;;; channel it says so and returns NIL.

(require "amiga/audio")

(defpackage "AUDIO-PLAY"
  (:use "CL")
  (:export "RUN"))

(in-package "AUDIO-PLAY")

(defconstant +wave-bytes+ 32)

(defun delay (ticks)
  "dos.library Delay: TICKS fiftieths of a second."
  (amiga.ffi:with-library (dos "dos.library")
    (amiga:call-library dos -198 (list :d1 ticks))))

(defun wave ()
  "One cycle of a mellow tone, a sine with some octave on top, as signed
8-bit samples in the (unsigned-byte 8) vector ALLOC-CHIP-BYTES takes."
  (let ((out (make-array +wave-bytes+ :element-type '(unsigned-byte 8))))
    (dotimes (i +wave-bytes+ out)
      (let ((x (/ (* 2 pi i) +wave-bytes+)))
        (setf (aref out i)
              (logand #xFF (round (+ (* 90 (sin x)) (* 30 (sin (* 2 x)))))))))))

(defun bell (hz rate n)
  "N samples of a HZ sine at RATE Hz dying away.  One period is computed
and then scaled with integers, so a 68020 is not asked for N SINs."
  (let* ((period (round rate hz))
         (cycle (make-array period))
         (out (make-array n :element-type '(unsigned-byte 8))))
    (dotimes (i period)
      (setf (aref cycle i) (round (* 120 (sin (/ (* 2 pi i) period))))))
    (dotimes (i n out)
      (let ((left (floor (* 256 (- n i)) n)))      ; 256 .. 0, squared below
        (setf (aref out i)
              (logand #xFF (truncate (* (aref cycle (mod i period)) left left)
                                     65536)))))))

(defparameter *notes*
  '((:g2 . 98.0) (:c3 . 130.8) (:c4 . 261.6) (:d4 . 293.7) (:e4 . 329.6)
    (:f4 . 349.2) (:g4 . 392.0) (:c5 . 523.3))
  "Note names and their frequencies in Hz.")

(defun start-note (audio wave note volume)
  "Loop WAVE on AUDIO's channel at NOTE's pitch until the next call."
  (amiga.audio:play-sample
   audio wave +wave-bytes+
   :period (amiga.audio:period-for-rate
            (* +wave-bytes+ (cdr (assoc note *notes*))))
   :volume volume :cycles 0))

(defparameter *tune*
  '((:e4 16 :c3) (:e4 16) (:f4 16) (:g4 16)
    (:g4 16 :g2) (:f4 16) (:e4 16) (:d4 16)
    (:c4 16 :c3) (:c4 16) (:d4 16) (:e4 16)
    (:e4 24 :g2) (:d4 8)  (:d4 32)
    (:e4 16 :c3) (:e4 16) (:f4 16) (:g4 16)
    (:g4 16 :g2) (:f4 16) (:e4 16) (:d4 16)
    (:c4 16 :c3) (:c4 16) (:d4 16) (:e4 16)
    (:d4 24 :g2) (:c4 8 :c3) (:c4 32))
  "Beethoven's Ode to Joy: (note ticks [new bass note]), 50 ticks a second.")

(defun play-tune (melody bass wave)
  "Play *TUNE* on the handle MELODY, its bass on BASS unless that is NIL."
  (dolist (step *tune*)
    (destructuring-bind (note ticks &optional bass-note) step
      (when (and bass bass-note)
        (start-note bass wave bass-note 40))
      (start-note melody wave note 64)
      (delay (- ticks 2))
      (amiga.audio:stop-sample melody)          ; a gap, so repeats are heard
      (delay 2)))
  (when bass (amiga.audio:stop-sample bass)))

(defun play-chord (channels wave ticks)
  (loop for audio in channels
        for note in '(:c4 :e4 :g4 :c5)
        do (start-note audio wave note 48))
  (delay ticks)
  (mapc #'amiga.audio:stop-sample channels))

(defun wait-quiet (audio ticks)
  "Wait until AUDIO's sample has ended, TICKS at most.  T when it did."
  (loop repeat (ceiling ticks 5)
        while (amiga.audio:playing-p audio)
        do (delay 5))
  (not (amiga.audio:playing-p audio)))

(defun open-channels ()
  "Up to four handles, as many as audio.device has channels free."
  ;; there is no audio.device off AmigaOS/MorphOS: no channels, no error
  (when (member :amigaos *features*)
    (loop repeat 4
          for audio = (amiga.audio:open-audio)
          while audio collect audio)))

(defun run ()
  (let ((channels (open-channels))
        (wave nil)
        (bell nil))
    (unless channels
      (format t "~&audio.device is not available here (or has no free channel) -- nothing played.~%")
      (return-from run nil))
    (unwind-protect
         (let ((rate 16000) (n 24000) (ended nil))
           (setf wave (amiga.exec:alloc-chip-bytes (wave))
                 bell (amiga.exec:alloc-chip-bytes (bell 1000 rate n)))
           (format t "~&Paula: ~D channel~:P, masks~{ ~D~}~%" (length channels)
                   (mapcar #'amiga.audio:audio-channel-mask channels))
           (format t "Ode to Joy, a ~D-byte waveform looped at changing periods ...~%"
                   +wave-bytes+)
           (finish-output)
           (play-tune (first channels) (second channels) wave)
           (format t "  ... a chord, one note a channel~%")
           (finish-output)
           (play-chord channels wave 100)
           (format t "  ... and a bell, ~D bytes at ~D Hz, played once~%" n rate)
           (finish-output)
           (amiga.audio:play-sample (first channels) bell n
                                    :period (amiga.audio:period-for-rate rate))
           ;; 1.5 s of sound; the limit is for audio.device emulations
           ;; that never report a finished one-shot
           (setf ended (wait-quiet (first channels) 150))
           (list :channels (length channels) :played t :bell-ended ended))
      ;; the channels first: Paula must be off the samples before they go
      (mapc #'amiga.audio:close-audio channels)
      (when bell (amiga:free-chip bell))
      (when wave (amiga:free-chip wave)))))

(run)
