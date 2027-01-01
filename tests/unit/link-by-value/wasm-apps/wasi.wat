(module
  (import "wasi_snapshot_preview1" "sched_yield" (func $yield (result i32)))
  (global $calls (mut i32) (i32.const 0))
  (memory (export "memory") 1)
  (func (export "_initialize")
    (global.set $calls (i32.add (global.get $calls) (i32.const 1))))
  (func (export "calls") (result i32) (global.get $calls))
  (func (export "yield") (result i32) (call $yield)))
