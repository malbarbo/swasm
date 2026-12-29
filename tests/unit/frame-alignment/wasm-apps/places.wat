;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; An i64 over an i32 that the function computes: the result of a call and
;; of a block. The functions take one param and two, for their operands to start
;; at an odd cell and at an even one.
(module
  (import "env" "probe" (func $probe))
  (import "env" "probe_i64" (func $probe_i64 (result i64)))

  (func (export "call_odd") (param i32) (result i64)
    (i32.eqz (local.get 0))
    (call $probe_i64)
    drop
    drop
    (i64.const 1))

  (func (export "block_odd") (param i32) (result i64)
    (i32.eqz (local.get 0))
    (block (result i64)
      (i64.add (i64.extend_i32_u (local.get 0)) (i64.const 0x123456789abcdef0)))
    (call $probe)
    drop
    drop
    (i64.const 1))

  (func (export "call_even") (param i32 i32) (result i64)
    (i32.eqz (local.get 0))
    (call $probe_i64)
    drop
    drop
    (i64.const 1))

  (func (export "block_even") (param i32 i32) (result i64)
    (i32.eqz (local.get 0))
    (block (result i64)
      (i64.add (i64.extend_i32_u (local.get 0)) (i64.const 0x123456789abcdef0)))
    (call $probe)
    drop
    drop
    (i64.const 1))
)
