;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; _start is not the one of WASI, and main runs
(module
  (global (export "ran") (mut i32) (i32.const 0))
  (func (export "_start") (param i32))
  (func (export "main")
    i32.const 1
    global.set 0)
)
