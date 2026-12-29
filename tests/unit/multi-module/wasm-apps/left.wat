(module
  (import "counter" "add" (func $add (param i32) (result i32)))
  (import "counter" "trap" (func $trap))
  (import "counter" "mem" (memory 1 4))
  (func (export "add") (param i32) (result i32) (call $add (local.get 0)))
  (func (export "trap") (call $trap))
  (func (export "load") (param i32) (result i32) (i32.load (local.get 0))))
