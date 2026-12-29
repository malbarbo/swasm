;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; An endless loop without a branch instruction
(module
  (tag $e)
  (import "env" "started" (func $started))
  (func (export "f")
    (call $started)
    (loop $l
      (try_table (catch $e $l) (throw $e)))))
