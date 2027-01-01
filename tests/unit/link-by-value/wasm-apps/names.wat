;; Each name that the runtime gives a meaning to, in a module with no WASI
(module
  (global $calls (mut i32) (i32.const 0))
  (global (export "__data_end") i32 (i32.const 1024))
  (global (export "__heap_base") i32 (i32.const 4096))
  (memory (export "memory") 2)
  (func $call (global.set $calls (i32.add (global.get $calls) (i32.const 1))))
  (func (export "__post_instantiate") (call $call))
  (func (export "__wasm_call_ctors") (call $call))
  (func (export "malloc") (param i32) (result i32) (i32.const 64))
  (func (export "free") (param i32))
  (func (export "calls") (result i32) (global.get $calls)))
