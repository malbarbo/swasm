;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; Catch clauses to labels whose block type has references to defined types
;; both in its params and in its results, in another order: a block's label
;; takes the results, and a loop's the params.
(module
  (type $a (struct (field i32)))
  (type $b (struct (field i64)))
  (type $to_results (func (param (ref $b) i32 (ref $a))
                          (result i32 (ref $a) i64 (ref $b))))
  (type $to_params (func (param i32 (ref $a) i64 (ref $b))
                         (result (ref $b) i32 (ref $a))))
  (type $to_exnref (func (param (ref $b)) (result (ref $a) (ref exn))))
  (tag $e (param i32 (ref $a) i64 (ref $b)))
  (tag $one (param (ref $a)))
  (func $sum (param i32 (ref $a) i64 (ref $b)) (result i32)
    (i32.add
      (i32.add (local.get 0) (struct.get $a 0 (local.get 1)))
      (i32.wrap_i64
        (i64.add (local.get 2) (struct.get $b 0 (local.get 3))))))
  (func (export "to_block") (result i32)
    (struct.new $b (i64.const 5)) (i32.const 6) (struct.new $a (i32.const 7))
    (block $h (type $to_results)
      (drop) (drop) (drop)
      (try_table (catch $e $h)
        (throw $e (i32.const 1) (struct.new $a (i32.const 20))
                  (i64.const 300) (struct.new $b (i64.const 4000))))
      (unreachable))
    (call $sum))
  (func (export "to_loop") (result i32)
    (local $n i32) (local $a (ref null $a)) (local $i i64)
    (local $b (ref null $b))
    (i32.const 0) (struct.new $a (i32.const 5))
    (i64.const 6) (struct.new $b (i64.const 7))
    (loop $l (type $to_params)
      (local.set $b) (local.set $i) (local.set $a) (local.set $n)
      (if (i32.eqz (local.get $n))
        (then
          (try_table (catch $e $l)
            (throw $e (i32.const 2) (struct.new $a (i32.const 30))
                      (i64.const 400) (struct.new $b (i64.const 5000))))))
      (return
        (call $sum (local.get $n) (ref.as_non_null (local.get $a))
                   (local.get $i) (ref.as_non_null (local.get $b)))))
    (unreachable))
  (func (export "to_exnref") (result i32)
    (struct.new $b (i64.const 5))
    (block $h (type $to_exnref)
      (drop)
      (try_table (catch_ref $one $h)
        (throw $one (struct.new $a (i32.const 42))))
      (unreachable))
    (drop)
    (struct.get $a 0)))
