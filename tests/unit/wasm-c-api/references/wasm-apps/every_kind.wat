;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;;
;; Imports of every kind, and functions, globals and tables of every type
;; that the C API passes.
(module
  (import "env" "mix" (func $mix
    (param i32 i64 f32 f64 externref) (result externref)))
  (import "env" "sum" (func $sum
    (param i64 i64 i64 i64 i64 i64 i64 i64 i64
           i64 i64 i64 i64 i64 i64 i64 i64)
    (result i64)))
  (import "env" "i32" (global $i32 i32))
  (import "env" "i64" (global $i64 i64))
  (import "env" "f32" (global $f32 f32))
  (import "env" "f64" (global $f64 f64))
  (import "env" "memory" (memory 1 2))
  (import "env" "table" (table $imported 3 5 funcref))

  (table $objects (export "objects") 2 4 externref)
  (export "memory" (memory 0))

  (global $object (export "object") (mut externref) (ref.null extern))
  (global (export "long") (mut i64) (i64.const 0x1234567890))
  (global (export "single") (mut f32) (f32.const 1.5))
  (global (export "double") (mut f64) (f64.const 2.5))

  (func (export "mix")
    (param i32 i64 f32 f64 externref) (result externref f64 f32 i64 i32)
    (call $mix (local.get 0) (local.get 1) (local.get 2) (local.get 3)
               (local.get 4))
    (local.get 3) (local.get 2) (local.get 1) (local.get 0))

  ;; the loader makes the memory no larger than it is when nothing grows it
  (func (export "grow") (result i32)
    (memory.grow (i32.const 1)))

  (func (export "sum")
    (param i64 i64 i64 i64 i64 i64 i64 i64 i64
           i64 i64 i64 i64 i64 i64 i64 i64)
    (result i64)
    (call $sum
      (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6) (local.get 7) (local.get 8) (local.get 9)
      (local.get 10) (local.get 11) (local.get 12) (local.get 13)
      (local.get 14) (local.get 15) (local.get 16)))

  (func (export "imported_globals") (result i32 i64 f32 f64)
    (global.get $i32) (global.get $i64) (global.get $f32) (global.get $f64))

  (func (export "object_at") (param i32) (result externref)
    (table.get $objects (local.get 0)))

  ;; whether what the host gave is null for the module
  (func (export "is_null") (param externref) (result i32)
    (ref.is_null (local.get 0)))
  (func (export "result_is_null") (param externref) (result i32)
    (ref.is_null
      (call $mix (i32.const 0) (i64.const 0) (f32.const 0) (f64.const 0)
                 (local.get 0))))
  (func (export "global_is_null") (result i32)
    (ref.is_null (global.get $object)))
  (func (export "slot_is_null") (param i32) (result i32)
    (ref.is_null (table.get $objects (local.get 0)))))
