;; Its `_start` is not the one of a program of WASI
(module
  (import "wasi_snapshot_preview1" "sched_yield" (func (result i32)))
  (memory (export "memory") 1)
  (func (export "_start") (param i32)))
