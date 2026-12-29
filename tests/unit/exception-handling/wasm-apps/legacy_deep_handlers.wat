;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; Calls itself from a handler, each with an exception of 800 bytes
(module
  (tag $e (param
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
  ))
  (func $throw
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    i64.const 1 i64.const 1 i64.const 1 i64.const 1 i64.const 1
    throw $e)
  (func $deep (export "deep") (param $n i32) (result i32)
    try
      call $throw
    catch_all
      local.get $n
      if
        (drop (call $deep (i32.sub (local.get $n) (i32.const 1))))
      end
    end
    i32.const 107))
