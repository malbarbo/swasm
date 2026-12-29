;; A try_table that catches, over and over, an exception that comes back
;; from a native function: "pass_on" calls "throw_inner" (nothing there
;; catches what it throws) and returns with the exception still set.
(module
  (tag $e (param i32))
  (import "env" "pass_on" (func $pass_on))

  (func (export "throw_inner")
    (throw $e (i32.const 1)))

  ;; the sum of the values caught in 10000 rounds
  (func (export "catch_many") (result i32)
    (local $i i32)
    (local $sum i32)
    (loop $l
      (block $h (result i32)
        (try_table (catch $e $h) (call $pass_on))
        (i32.const 0))
      (local.set $sum (i32.add (local.get $sum)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 10000))))
    (local.get $sum))
)
