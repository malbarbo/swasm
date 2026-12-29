;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; A clause puts the values of its tag, of mixed sizes, in the cells of the
;; block that it goes to, with nothing below it or over an i32 that the function
;; computes. Each function counts the values that arrive right.
(module
  (tag $narrow_first (param i32 i64 f64 i64))
  (tag $wide_first (param i64 i32 i64))
  (global $zero (mut i32) (i32.const 0))
  (global $wide_zero (mut i64) (i64.const 0))

  (func (export "narrow_first") (result i32)
    (local $count i32) (local $a i32)
    (block $caught (result i32 i64 f64 i64)
      (try_table (catch $narrow_first $caught)
        (throw $narrow_first
          (i32.add (global.get $zero) (i32.const 1001))
          (i64.add (global.get $wide_zero) (i64.const 0x100000002))
          (f64.add (f64.convert_i32_u (global.get $zero)) (f64.const 3.5))
          (i64.add (global.get $wide_zero) (i64.const 0x300000004))))
      unreachable)
    (local.set $count (i64.eq (i64.const 0x300000004)))
    (local.set $count (i32.add (f64.eq (f64.const 3.5)) (local.get $count)))
    (local.set $count
      (i32.add (i64.eq (i64.const 0x100000002)) (local.get $count)))
    (local.set $count (i32.add (i32.eq (i32.const 1001)) (local.get $count)))
    (local.get $count))

  (func (export "wide_first") (result i32)
    (local $count i32) (local $a i32)
    (block $caught (result i64 i32 i64)
      (try_table (catch $wide_first $caught)
        (throw $wide_first
          (i64.add (global.get $wide_zero) (i64.const 0x500000006))
          (i32.add (global.get $zero) (i32.const 1007))
          (i64.add (global.get $wide_zero) (i64.const 0x800000009))))
      unreachable)
    (local.set $count (i64.eq (i64.const 0x800000009)))
    (local.set $count (i32.add (i32.eq (i32.const 1007)) (local.get $count)))
    (local.set $count
      (i32.add (i64.eq (i64.const 0x500000006)) (local.get $count)))
    (local.get $count))

  (func (export "narrow_first_over_i32") (result i32)
    (local $count i32) (local $a i32)
    (i32.add (global.get $zero) (i32.const 77))
    (block $caught (result i32 i64 f64 i64)
      (try_table (catch $narrow_first $caught)
        (throw $narrow_first
          (i32.add (global.get $zero) (i32.const 1001))
          (i64.add (global.get $wide_zero) (i64.const 0x100000002))
          (f64.add (f64.convert_i32_u (global.get $zero)) (f64.const 3.5))
          (i64.add (global.get $wide_zero) (i64.const 0x300000004))))
      unreachable)
    (local.set $count (i64.eq (i64.const 0x300000004)))
    (local.set $count (i32.add (f64.eq (f64.const 3.5)) (local.get $count)))
    (local.set $count
      (i32.add (i64.eq (i64.const 0x100000002)) (local.get $count)))
    (local.set $count (i32.add (i32.eq (i32.const 1001)) (local.get $count)))
    (local.set $a)
    (local.get $count)
    (i32.add (i32.eq (local.get $a) (i32.const 77))))

  (func (export "wide_first_over_i32") (result i32)
    (local $count i32) (local $a i32)
    (i32.add (global.get $zero) (i32.const 77))
    (block $caught (result i64 i32 i64)
      (try_table (catch $wide_first $caught)
        (throw $wide_first
          (i64.add (global.get $wide_zero) (i64.const 0x500000006))
          (i32.add (global.get $zero) (i32.const 1007))
          (i64.add (global.get $wide_zero) (i64.const 0x800000009))))
      unreachable)
    (local.set $count (i64.eq (i64.const 0x800000009)))
    (local.set $count (i32.add (i32.eq (i32.const 1007)) (local.get $count)))
    (local.set $count
      (i32.add (i64.eq (i64.const 0x500000006)) (local.get $count)))
    (local.set $a)
    (local.get $count)
    (i32.add (i32.eq (local.get $a) (i32.const 77))))
)
