;; Reads the file that linked_wasi_first.wat opened
(module
  (import "wasi_snapshot_preview1" "fd_pread"
    (func $fd_pread (param i32 i32 i32 i64 i32) (result i32)))
  (import "wasi_snapshot_preview1" "proc_exit" (func $proc_exit (param i32)))
  (import "linked_wasi_first" "fd" (global $fd (mut i32)))
  (memory (export "memory") 1)
  ;; a buffer of one byte at 16
  (data (i32.const 0) "\10\00\00\00\01\00\00\00")
  ;; the first byte of the file, or 1000 plus the error of WASI
  (func (export "read") (result i32) (local $error i32)
    (local.set $error
      (call $fd_pread (global.get $fd) (i32.const 0) (i32.const 1)
        (i64.const 0) (i32.const 8)))
    (if (result i32) (local.get $error)
      (then (i32.add (i32.const 1000) (local.get $error)))
      (else (i32.load8_u (i32.const 16)))))
  (func (export "exit") (result i32)
    (call $proc_exit (i32.const 9))
    (i32.const 0)))
