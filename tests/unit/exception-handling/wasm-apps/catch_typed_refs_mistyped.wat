;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; Not valid: the values of the tag are the params of the block type, and the
;; label of the clause takes its results, in the other order.
(module
  (type $a (struct (field i32)))
  (type $b (struct (field i64)))
  (type $swap (func (param (ref $a) (ref $b)) (result (ref $b) (ref $a))))
  (tag $e (param (ref $a) (ref $b)))
  (func (export "f")
    (struct.new $a (i32.const 1)) (struct.new $b (i64.const 2))
    (block $h (type $swap)
      (drop) (drop)
      (try_table (catch $e $h))
      (unreachable))
    (drop) (drop)))
