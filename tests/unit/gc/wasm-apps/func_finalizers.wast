;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

(module
  (type $a (array i64))
  (import "env" "watch" (func $watch (param funcref)))
  (func $f (export "f"))
  (func (export "go") (result i32)
    (local $n i32)
    (call $watch (ref.func $f))
    (call $watch (ref.func $f))
    (loop $l
      (drop (array.new $a (i64.const -1) (i32.const 100)))
      (br_if $l
        (i32.lt_u
          (local.tee $n (i32.add (local.get $n) (i32.const 1)))
          (i32.const 10000))))
    (i32.const 1)))
