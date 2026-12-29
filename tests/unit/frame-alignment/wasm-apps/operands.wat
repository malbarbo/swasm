;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; Values of mixed sizes that calls, blocks and branches put in the cells of the
;; operands. Each function runs with nothing below them, and over an i32 that it
;; computes, which moves them one cell; its result folds all the values.
(module
  (type $mixed (func (param i32 i64) (result i32 i64 f64 i32)))
  (global $h (mut i64) (i64.const 0))
  (table 1 funcref)
  (elem (i32.const 0) func $mixed)

  (func $fold_i64 (param i64)
    (global.set $h
      (i64.add (i64.mul (global.get $h) (i64.const 1000003)) (local.get 0))))
  (func $fold_i32 (param i32)
    (call $fold_i64 (i64.extend_i32_u (local.get 0))))
  (func $fold_f64 (param f64)
    (call $fold_i64 (i64.reinterpret_f64 (local.get 0))))

  (func $mixed (type $mixed)
    (i32.add (local.get 0) (i32.const 1))
    (i64.add (local.get 1) (i64.const 0x100000002))
    (f64.add (f64.convert_i32_u (local.get 0)) (f64.const 0.5))
    (i32.add (local.get 0) (i32.const 3)))

  (func (export "call") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (call $mixed (local.get $x) (i64.extend_i32_u (local.get $x)))
    call $fold_i32
    call $fold_f64
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "call_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (call $mixed (local.get $x) (i64.extend_i32_u (local.get $x)))
    call $fold_i32
    call $fold_f64
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))

  (func (export "call_indirect") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (call_indirect (type $mixed) (local.get $x)
      (i64.extend_i32_u (local.get $x)) (i32.const 0))
    call $fold_i32
    call $fold_f64
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "call_indirect_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (call_indirect (type $mixed) (local.get $x)
      (i64.extend_i32_u (local.get $x)) (i32.const 0))
    call $fold_i32
    call $fold_f64
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))

  (func (export "block") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x100000001))
    (i32.add (local.get $x) (i32.const 3))
    (block (param i64 i32) (result i32 i64 i32)
      call $fold_i32
      call $fold_i64
      (i32.add (local.get $x) (i32.const 4))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x200000005))
      (i32.add (local.get $x) (i32.const 6)))
    call $fold_i32
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "block_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x100000001))
    (i32.add (local.get $x) (i32.const 3))
    (block (param i64 i32) (result i32 i64 i32)
      call $fold_i32
      call $fold_i64
      (i32.add (local.get $x) (i32.const 4))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x200000005))
      (i32.add (local.get $x) (i32.const 6)))
    call $fold_i32
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))

  (func (export "block_wide_first") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (block (result i64 i32 i64)
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x300000007))
      (i32.add (local.get $x) (i32.const 8))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x400000009)))
    call $fold_i64
    call $fold_i32
    call $fold_i64
    (global.get $h))

  (func (export "block_wide_first_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (block (result i64 i32 i64)
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x300000007))
      (i32.add (local.get $x) (i32.const 8))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x400000009)))
    call $fold_i64
    call $fold_i32
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "loop") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 3))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x500000001))
    (local.set $n (i32.const 0))
    (loop $again (param i32 i64) (result i64 i32)
      (local.set $w (i64.add (i64.const 0x100000001)))
      (local.set $y (i32.add (i32.const 5)))
      (call $fold_i64 (local.get $w))
      (call $fold_i32 (local.get $y))
      (i32.add (local.get $y) (i32.const 1))
      (i64.add (local.get $w) (i64.const 2))
      (br_if $again
        (i32.lt_u (local.tee $n (i32.add (local.get $n) (i32.const 1)))
                  (i32.const 3)))
      (local.set $w)
      (local.set $y)
      (i64.add (local.get $w) (i64.const 7))
      (i32.add (local.get $y) (i32.const 8)))
    call $fold_i32
    call $fold_i64
    (global.get $h))

  (func (export "loop_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (i32.add (local.get $x) (i32.const 3))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x500000001))
    (local.set $n (i32.const 0))
    (loop $again (param i32 i64) (result i64 i32)
      (local.set $w (i64.add (i64.const 0x100000001)))
      (local.set $y (i32.add (i32.const 5)))
      (call $fold_i64 (local.get $w))
      (call $fold_i32 (local.get $y))
      (i32.add (local.get $y) (i32.const 1))
      (i64.add (local.get $w) (i64.const 2))
      (br_if $again
        (i32.lt_u (local.tee $n (i32.add (local.get $n) (i32.const 1)))
                  (i32.const 3)))
      (local.set $w)
      (local.set $y)
      (i64.add (local.get $w) (i64.const 7))
      (i32.add (local.get $y) (i32.const 8)))
    call $fold_i32
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "loop_wide_first") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x600000001))
    (i32.add (local.get $x) (i32.const 3))
    (local.set $n (i32.const 0))
    (loop $again (param i64 i32)
      (local.set $y (i32.add (i32.const 5)))
      (local.set $w (i64.add (i64.const 0x100000001)))
      (call $fold_i64 (local.get $w))
      (call $fold_i32 (local.get $y))
      (i64.add (local.get $w) (i64.const 2))
      (i32.add (local.get $y) (i32.const 1))
      (br_if $again
        (i32.lt_u (local.tee $n (i32.add (local.get $n) (i32.const 1)))
                  (i32.const 3)))
      call $fold_i32
      call $fold_i64)
    (global.get $h))

  (func (export "loop_wide_first_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x600000001))
    (i32.add (local.get $x) (i32.const 3))
    (local.set $n (i32.const 0))
    (loop $again (param i64 i32)
      (local.set $y (i32.add (i32.const 5)))
      (local.set $w (i64.add (i64.const 0x100000001)))
      (call $fold_i64 (local.get $w))
      (call $fold_i32 (local.get $y))
      (i64.add (local.get $w) (i64.const 2))
      (i32.add (local.get $y) (i32.const 1))
      (br_if $again
        (i32.lt_u (local.tee $n (i32.add (local.get $n) (i32.const 1)))
                  (i32.const 3)))
      call $fold_i32
      call $fold_i64)
    call $fold_i32
    (global.get $h))

  (func (export "if") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x700000001))
    (i32.add (local.get $x) (i32.const 3))
    (i32.and (local.get $x) (i32.const 1))
    (if (param i64 i32) (result i32 i64)
      (then
        (local.set $y)
        (local.set $w)
        (i32.add (local.get $y) (i32.const 1))
        (i64.add (local.get $w) (i64.const 1)))
      (else
        (local.set $y)
        (local.set $w)
        (i32.add (local.get $y) (i32.const 2))
        (i64.add (local.get $w) (i64.const 0x100000002))))
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "if_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x700000001))
    (i32.add (local.get $x) (i32.const 3))
    (i32.and (local.get $x) (i32.const 1))
    (if (param i64 i32) (result i32 i64)
      (then
        (local.set $y)
        (local.set $w)
        (i32.add (local.get $y) (i32.const 1))
        (i64.add (local.get $w) (i64.const 1)))
      (else
        (local.set $y)
        (local.set $w)
        (i32.add (local.get $y) (i32.const 2))
        (i64.add (local.get $w) (i64.const 0x100000002))))
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))

  (func (export "br_table") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (block $a (result i32 i64)
      (block $b (result i32 i64)
        (block $c (result i32 i64)
          (i32.add (local.get $x) (i32.const 11))
          (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x800000001))
          (br_table $c $b $a (i32.and (local.get $x) (i32.const 3))))
        (call $fold_i64 (i64.add (i64.const 1)))
        (i32.add (i32.const 1))
        (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x900000001)))
      (call $fold_i64 (i64.add (i64.const 2)))
      (i32.add (i32.const 2))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xa00000001)))
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "br_table_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (block $a (result i32 i64)
      (block $b (result i32 i64)
        (block $c (result i32 i64)
          (i32.add (local.get $x) (i32.const 11))
          (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x800000001))
          (br_table $c $b $a (i32.and (local.get $x) (i32.const 3))))
        (call $fold_i64 (i64.add (i64.const 1)))
        (i32.add (i32.const 1))
        (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x900000001)))
      (call $fold_i64 (i64.add (i64.const 2)))
      (i32.add (i32.const 2))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xa00000001)))
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))

  (func (export "br_if") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (block $a (result i64 i32 i64)
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xb00000001))
      (i32.add (local.get $x) (i32.const 13))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xc00000001))
      (br_if $a (i32.and (local.get $x) (i32.const 1)))
      call $fold_i64
      call $fold_i32
      call $fold_i64
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xd00000001))
      (i32.add (local.get $x) (i32.const 14))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xe00000001)))
    call $fold_i64
    call $fold_i32
    call $fold_i64
    (global.get $h))

  (func (export "br_if_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (block $a (result i64 i32 i64)
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xb00000001))
      (i32.add (local.get $x) (i32.const 13))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xc00000001))
      (br_if $a (i32.and (local.get $x) (i32.const 1)))
      call $fold_i64
      call $fold_i32
      call $fold_i64
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xd00000001))
      (i32.add (local.get $x) (i32.const 14))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xe00000001)))
    call $fold_i64
    call $fold_i32
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "set_and_tee") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (local.set $w (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xf00000001)))
    (i64.mul (local.get $w) (i64.const 3))
    (local.set $w (i64.xor (local.get $w) (i64.const 0x5500000055)))
    (local.tee $w (i64.add (local.get $w) (i64.const 7)))
    (i32.add (local.get $x) (i32.const 15))
    call $fold_i32
    call $fold_i64
    call $fold_i64
    (call $fold_i64 (local.get $w))
    (global.get $h))

  (func (export "set_and_tee_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (local.set $w (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0xf00000001)))
    (i64.mul (local.get $w) (i64.const 3))
    (local.set $w (i64.xor (local.get $w) (i64.const 0x5500000055)))
    (local.tee $w (i64.add (local.get $w) (i64.const 7)))
    (i32.add (local.get $x) (i32.const 15))
    call $fold_i32
    call $fold_i64
    call $fold_i64
    (call $fold_i64 (local.get $w))
    call $fold_i32
    (global.get $h))

  (func (export "dead_code") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (block $a (result i32 i64)
      (i32.add (local.get $x) (i32.const 16))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x1100000001))
      (br $a)
      i64.add
      drop
      (i32.const 1)
      (i64.add (i64.const 2) (i64.const 3))
      (br_if $a (i32.const 1))
      unreachable)
    call $fold_i64
    call $fold_i32
    (global.get $h))

  (func (export "dead_code_over_i32") (param $x i32) (result i64)
    (local $w i64) (local $y i32) (local $n i32)
    (global.set $h (i64.const 17))
    (i32.add (local.get $x) (i32.const 21))
    (block $a (result i32 i64)
      (i32.add (local.get $x) (i32.const 16))
      (i64.add (i64.extend_i32_u (local.get $x)) (i64.const 0x1100000001))
      (br $a)
      i64.add
      drop
      (i32.const 1)
      (i64.add (i64.const 2) (i64.const 3))
      (br_if $a (i32.const 1))
      unreachable)
    call $fold_i64
    call $fold_i32
    call $fold_i32
    (global.get $h))
)
