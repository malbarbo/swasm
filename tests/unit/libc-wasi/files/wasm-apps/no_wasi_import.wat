;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; _start is a function of the host
(module
  (import "env" "started" (func $started))
  (export "_start" (func $started))
)
