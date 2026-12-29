;; Copyright (C) 2026 Intel Corporation.  All rights reserved.
;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; The native "call_other" runs "throw" or "pass" of another instance of this
;; module, whose tag this one doesn't have, and passes its exception on.
;; "f" of one calls "pass" of the other, which calls "throw" of the first: the
;; tag and the values survive the catch_all and the rethrow in between, and
;; another exception caught in the handler. "collect" has a collection in the
;; handler instead, and "collect_other" one while it holds an exception whose
;; struct is in the heap of the other instance.
(module
  (type $s (struct (field i32)))
  (import "env" "call_other" (func $call_other (param i32)))
  (tag $e (param i32 (ref null $s)))
  (func (export "throw")
    (throw $e (i32.const 100) (struct.new $s (i32.const 7))))
  (func $churn
    (local $i i32)
    (loop $l
      (drop (struct.new $s (local.get $i)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 50000)))))
  (func (export "pass")
    try
      (call $call_other (i32.const 0))
    catch_all
      try
        (call $call_other (i32.const 0))
      catch_all
        try
          rethrow 1
        catch_all
        end
      end
      rethrow 0
    end)
  (func (export "f") (result i32)
    (local $r (ref null $s))
    try (result i32)
      (call $call_other (i32.const 1))
      i32.const -1
    catch $e
      local.set $r
      (i32.add (struct.get $s 0 (local.get $r)))
    catch_all
      i32.const -2
    end)
  (func (export "collect") (result i32)
    (local $r (ref null $s))
    try (result i32)
      try
        (throw $e (i32.const 100) (struct.new $s (i32.const 7)))
      catch_all
        call $churn
        rethrow 0
      end
      i32.const -1
    catch $e
      local.set $r
      (i32.add (struct.get $s 0 (local.get $r)))
    end)
  (func (export "collect_other") (result i32)
    try
      (call $call_other (i32.const 0))
    catch_all
      call $churn
    end
    i32.const 107))
