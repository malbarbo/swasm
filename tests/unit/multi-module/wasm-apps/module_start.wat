;; The start function is of another module
(module
  (import "counter" "add_seven" (func $start))
  (import "counter" "add" (func $add (param i32) (result i32)))
  (func (export "function") (result i32) (call $add (i32.const 0)))
  (start $start))
