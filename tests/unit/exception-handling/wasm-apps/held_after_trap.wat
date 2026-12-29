;; "outer" catches the exception that "hold" passes on: "hold" gets it from
;; "throw1", calls "trap_via_native" and sets it again. There "convert" gets
;; the exception of "throw2" and turns it into a trap, which must not take
;; the place of the one "hold" holds.
(module
  (tag $e (param i32))
  (import "env" "hold" (func $hold))
  (import "env" "convert" (func $convert))
  (func (export "throw1") (throw $e (i32.const 1)))
  (func (export "throw2") (throw $e (i32.const 2)))
  (func (export "trap_via_native") (call $convert))
  (func (export "outer") (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $hold))
      (i32.const -1))))
