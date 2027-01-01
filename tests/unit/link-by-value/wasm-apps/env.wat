;; Imports from modules whose names the runtime knows. By its names, the table
;; and the memory are the ones of the suite of the specification.
(module
  (import "spectest" "table" (table 2 4 funcref))
  (import "spectest" "memory" (memory 1 2))
  (import "env" "x" (global $global (mut i32)))
  (import "" "" (func $seven (result i32)))
  (import "wasi_unstable" "x" (func $nine (result i32)))
  (type $f (func (result i32)))
  (func (export "table") (result i32)
    (call_indirect (type $f) (i32.const 1)))
  (func (export "memory") (result i32) (i32.load8_u (i32.const 0)))
  (func (export "global") (result i32) (global.get $global))
  (func (export "seven") (result i32) (call $seven))
  (func (export "nine") (result i32) (call $nine)))
