;; Fails to instantiate, after counter
(module
  (import "counter" "add" (func $add (param i32) (result i32)))
  (func $start (drop (call $add (i32.const 1))) (unreachable))
  (func (export "nothing"))
  (start $start))
