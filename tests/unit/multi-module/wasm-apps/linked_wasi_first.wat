;; The first of the instances that linked_wasi_tests.h links. It opens the file
;; that the others read.
(module
  (type $f (func (result i32)))
  (import "wasi_snapshot_preview1" "path_open"
    (func $path_open
      (param i32 i32 i32 i32 i32 i64 i64 i32 i32) (result i32)))
  (memory (export "memory") 1)
  (data (i32.const 0) "file")
  (global $fd (export "fd") (mut i32) (i32.const -1))
  (table (export "table") 1 funcref)
  ;; the error of WASI
  (func (export "open") (result i32) (local $error i32)
    (local.set $error
      (call $path_open (i32.const 3) (i32.const 0) (i32.const 0) (i32.const 4)
        (i32.const 0) (i64.const 6) (i64.const 0) (i32.const 0)
        (i32.const 8)))
    (global.set $fd (i32.load (i32.const 8)))
    (local.get $error))
  (func (export "call0") (result i32) (call_indirect (type $f) (i32.const 0))))
