;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; A program that imports nothing from WASI and has no memory
(module
  (global (export "ran") (mut i32) (i32.const 0))
  (func (export "_start")
    i32.const 1
    global.set 0)
  (func (export "_initialize") (param i32))
)
