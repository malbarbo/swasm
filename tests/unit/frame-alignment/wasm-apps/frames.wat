;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; Functions whose frames have an even and an odd count of cells; probe looks
;; at the frames of the calls
(module
  (import "env" "probe" (func $probe))
  (func (export "locals_1") (local i32)
    call $probe)
  (func (export "locals_2") (local i32 i32)
    call $probe)
  (func (export "locals_3") (local i32 i32 i32)
    call $probe)
  (func (export "locals_4") (local i32 i32 i32 i32)
    call $probe)
  (func (export "locals_5") (local i32 i32 i32 i32 i32)
    call $probe)
  (func (export "locals_6") (local i32 i32 i32 i32 i32 i32)
    call $probe)
  (func (export "locals_7") (local i32 i32 i32 i32 i32 i32 i32)
    call $probe)
  (func (export "locals_8") (local i32 i32 i32 i32 i32 i32 i32 i32)
    call $probe)
  ;; three constants of 4 bytes and one of 8
  (func (export "constants") (param i32) (result i64)
    call $probe
    local.get 0
    i32.const 1001
    i32.add
    i32.const 1002
    i32.mul
    i32.const 1003
    i32.xor
    i64.extend_i32_s
    i64.const 1004
    i64.add))
