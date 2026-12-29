;; Not in diamond.wat because AOT does not link an imported global
(module
  (import "counter" "n" (global $n (mut i32)))
  (import "right" "add" (func $right_add (param i32) (result i32)))
  (func (export "global") (result i32)
    (global.set $n (i32.const 3))
    (drop (call $right_add (i32.const 2)))
    (global.get $n)))
