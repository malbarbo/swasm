;; Copyright (C) 2019 Intel Corporation. All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

(module
  (type $small (struct (field (ref null struct)) (field i64)))
  (type $large (struct (field (ref null struct)) (field i64) (field i64)))
  (global $list (mut (ref null struct)) (ref.null struct))

  ;; add n large objects to the list, each followed by a small one, which is
  ;; garbage or goes to the list too
  (func $add (param $n i32) (param $keep i32)
    (local $small (ref null struct))
    (loop $next
      (global.set $list
        (struct.new $large (global.get $list) (i64.const 0) (i64.const 0)))
      (local.set $small (struct.new $small (global.get $list) (i64.const 0)))
      (if (local.get $keep) (then (global.set $list (local.get $small))))
      (br_if $next
        (local.tee $n (i32.sub (local.get $n) (i32.const 1))))))

  ;; In a heap of 128 KB, the garbage of the first call leaves 38 KB of holes
  ;; with the size of a small object. The objects of the second call need
  ;; 65 KB, and there are only 45 KB outside the holes.
  (func (export "fill_holes") (result i32)
    (call $add (i32.const 1200) (i32.const 0))
    (call $add (i32.const 900) (i32.const 1))
    (i32.const 1)))
