;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; A command that exits with a code of its own
(module
  (import "wasi_snapshot_preview1" "proc_exit" (func $proc_exit (param i32)))
  (import "wasi_snapshot_preview1" "proc_raise"
    (func $proc_raise (param i32) (result i32)))
  (memory (export "memory") 1 1)
  (global (export "after_exit") (mut i32) (i32.const 0))
  (func (export "_start")
    i32.const 42
    call $proc_exit
    i32.const 1
    global.set 0)
  (func (export "raise") (param i32) (result i32)
    local.get 0
    call $proc_raise)
)
