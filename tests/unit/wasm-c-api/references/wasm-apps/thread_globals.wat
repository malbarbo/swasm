;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;;
;; A global of the host and one of the runtime. A module needs a stack in its
;; memory, which these exports show, for a thread to be made.
(module
  (import "env" "given" (global $given i32))
  (import "global" "Infinity" (global $infinity f64))
  (memory (export "memory") 2 2)
  (global $stack_top (mut i32) (i32.const 70000))
  (global (export "__data_end") i32 (i32.const 1024))
  (global (export "__heap_base") i32 (i32.const 70000))
  (func (export "read") (result i32 f64)
    (global.get $given) (global.get $infinity)))
