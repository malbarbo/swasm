;; Copyright (C) 2019 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; throw_in_other calls throw_inner of another instance of this module, which
;; has a GC heap of its own, and passes its exception on.
(module
  (type $s (struct (field i32)))
  (import "env" "throw_in_other" (func $throw_in_other))
  (tag $e (param (ref $s)))
  (global $kept (mut exnref) (ref.null exn))
  (func (export "throw_inner")
    (throw $e (struct.new $s (i32.const 7))))
  ;; an exnref of the other instance's exception would outlive its tag and
  ;; its struct
  (func (export "keep_from_other") (result i32)
    (global.set $kept
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (call $throw_in_other))
        (return (i32.const 0))))
    (i32.const 1))
  ;; without a reference to the exception there is nothing to keep
  (func (export "catch_from_other") (result i32)
    (block $h
      (try_table (catch_all $h) (call $throw_in_other))
      (return (i32.const 0)))
    (i32.const 1))
  (func (export "keep_own") (result i32)
    (global.set $kept
      (block $h (result exnref)
        (try_table (catch_all_ref $h)
          (throw $e (struct.new $s (i32.const 9))))
        (return (i32.const 0))))
    (block $h (result (ref $s))
      (try_table (catch $e $h) (throw_ref (global.get $kept)))
      (unreachable))
    (struct.get $s 0)))
