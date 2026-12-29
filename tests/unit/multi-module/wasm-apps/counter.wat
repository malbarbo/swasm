;; Its importers share one instance, so its start function runs once
(module
  (import "env" "started" (func $started))
  (memory (export "mem") 1 4)
  (global $n (export "n") (mut i32) (i32.const 0))
  (func (export "add") (param i32) (result i32)
    (global.set $n (i32.add (global.get $n) (local.get 0)))
    (global.get $n))
  (func (export "add_seven")
    (global.set $n (i32.add (global.get $n) (i32.const 7))))
  (func (export "trap") (unreachable))
  (func (export "grow") (result i32) (memory.grow (i32.const 1)))
  (func $start (call $started))
  (start $start))
