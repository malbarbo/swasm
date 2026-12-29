;; Its start function exits, after a segment put in the table of
;; linked_wasi_first.wat a function that reads the file
(module
  (import "wasi_snapshot_preview1" "fd_pread"
    (func $fd_pread (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "proc_exit" (func $proc_exit (param i32)))
  (import "linked_wasi_first" "fd" (global $fd (mut i32)))
  (import "linked_wasi_first" "table" (table 1 funcref))
  (memory (export "memory") 1)
  (data (i32.const 0) "\10\00\00\00\01\00\00\00")
  (elem (i32.const 0) $read)
  (func $read (result i32)
    (drop
      (call $fd_pread (global.get $fd) (i32.const 0) (i32.const 1)
        (i64.const 0) (i32.const 8)))
    (i32.load8_u (i32.const 16)))
  (func $start (call $proc_exit (i32.const 9)))
  (start $start))
