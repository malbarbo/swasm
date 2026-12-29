;; Its start function writes to the standard output
(module
  (import "wasi_snapshot_preview1" "fd_write"
    (func $fd_write (param i32 i32 i32 i32) (result i32)))
  (memory (export "memory") 1)
  (data (i32.const 0) "\10\00\00\00\07\00\00\00")
  (data (i32.const 16) "started")
  (global (export "error") (mut i32) (i32.const -1))
  (func $start
    (global.set 0
      (call $fd_write (i32.const 1) (i32.const 0) (i32.const 1)
        (i32.const 8))))
  (start $start))
