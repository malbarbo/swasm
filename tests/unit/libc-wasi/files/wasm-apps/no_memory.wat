;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; A command of WASI must export its memory
(module
  (import "wasi_snapshot_preview1" "sched_yield" (func (result i32)))
  (func (export "_start"))
)
