;; try_table and throw from the standardized exception handling proposal,
;; without exnref: only `catch` and `catch_all` clauses.  swasm keeps this
;; suite because the try_table.wast of the proposal uses exnref in its own modules,
;; and because these cases pin the edges an interpreter without a runtime
;; control stack gets wrong: which instruction a frame was stopped at, what is
;; left on the operand stack below the try_table, and where a tail call ends.

(module
  (tag $e0)
  (tag $e1 (param i32))
  (tag $e2 (param i32 i64 f32 f64))
  (tag $eref (param externref))

  (func $throw-e0 (throw $e0))
  (func $throw-e1 (param i32) (throw $e1 (local.get 0)))
  (func $throw-e1-r (param i32) (result i32) (throw $e1 (local.get 0)))

  (func (export "throw-e0") (call $throw-e0))

  (func (export "catch-or-fall-through") (param i32) (result i32)
    (block $h
      (try_table (result i32) (catch $e0 $h)
        (if (i32.eqz (local.get 0)) (then (throw $e0)))
        (i32.const 42))
      (return))
    (i32.const 23))

  (func (export "catch-param") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e1 $h) (throw $e1 (local.get 0)))
      (i32.const -1)))

  (func (export "catch-params") (result i32 i64 f32 f64)
    (block $h (result i32 i64 f32 f64)
      (try_table (catch $e2 $h)
        (throw $e2 (i32.const 1) (i64.const 2) (f32.const 3.5) (f64.const 4.25)))
      (i32.const 0) (i64.const 0) (f32.const 0) (f64.const 0)))

  (func (export "catch-all") (result i32)
    (block $h
      (try_table (catch_all $h) (throw $e1 (i32.const 1)))
      (return (i32.const 0)))
    (i32.const 1))

  ;; The first clause that matches wins.
  (func (export "first-clause-catch") (result i32)
    (block $a (result i32)
      (block $b
        (try_table (catch $e1 $a) (catch_all $b) (throw $e1 (i32.const 5)))
        (unreachable))
      (i32.const 99)))

  (func (export "first-clause-catch-all") (result i32)
    (block $a (result i32)
      (block $b
        (try_table (catch_all $b) (catch $e1 $a) (throw $e1 (i32.const 5)))
        (unreachable))
      (i32.const 99)))

  ;; A clause for another tag lets the exception through to the outer block.
  (func (export "other-tag-passes") (result i32)
    (block $h (result i32)
      (try_table (catch $e1 $h)
        (block $g
          (try_table (catch $e0 $g) (throw $e1 (i32.const 6)))
          (unreachable))
        (unreachable))
      (unreachable)))

  ;; A handler can throw again; the outer try_table catches that.
  (func (export "rethrow-from-handler") (result i32)
    (block $outer (result i32)
      (try_table (result i32) (catch $e1 $outer)
        (block $inner (result i32)
          (try_table (catch $e1 $inner) (throw $e1 (i32.const 10)))
          (unreachable))
        (i32.const 1) (i32.add)
        (throw $e1))))

  (func $deep (param i32) (result i32)
    (if (result i32) (i32.eqz (local.get 0))
      (then (throw $e1 (i32.const 77)))
      (else (i32.add (call $deep (i32.sub (local.get 0) (i32.const 1)))
                     (i32.const 1)))))
  (func (export "catch-from-deep") (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e1 $h) (call $deep (local.get 0)))))

  ;; A call just before a try_table is not inside it.
  (func (export "call-before-try") (result i32)
    (block $outer (result i32)
      (try_table (result i32) (catch $e1 $outer)
        (call $throw-e1 (i32.const 7))
        (block $inner (result i32)
          (try_table (catch $e1 $inner) (nop))
          (i32.const 0))
        (i32.const 100) (i32.add))))

  ;; Nor is a call just after one.
  (func (export "call-after-try") (result i32)
    (block $outer (result i32)
      (try_table (result i32) (catch $e1 $outer)
        (block $inner (result i32)
          (try_table (catch $e1 $inner) (nop))
          (call $throw-e1 (i32.const 9))
          (i32.const 0))
        (i32.const 100) (i32.add))))

  ;; A call or a throw that is the last instruction of the body is inside it.
  (func (export "call-last") (result i32)
    (block $h (result i32)
      (try_table (catch $e1 $h) (call $throw-e1 (i32.const 8)))
      (i32.const -1)))
  ;; The handler's branch skips what follows the try_table inside its block.
  (func (export "catch-skips-rest") (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e1 $h)
        (call $throw-e1-r (local.get 0)))
      (i32.const 1000) (i32.add)))

  ;; A tail call leaves the try_table with the frame: the callee's exception
  ;; goes to whoever called the frame that made the tail call.
  (func $tail (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e1 $h)
        (return_call $throw-e1-r (local.get 0))))
    (i32.const 1000) (i32.add))
  (func (export "return-call") (param i32) (result i32)
    (block $h (result i32)
      (try_table (result i32) (catch $e1 $h) (call $tail (local.get 0)))))

  (func (export "try-params") (param i32) (result i32)
    (local.get 0)
    (try_table (param i32) (result i32) (i32.const 1) (i32.add)))

  (func (export "throw-block-param") (param i32) (result i32)
    (block $h (result i32)
      (local.get 0)
      (try_table (param i32) (catch $e1 $h) (throw $e1))
      (i32.const -1)))

  ;; What sits below the try_table on the operand stack, and the locals, are
  ;; still there when the handler runs.
  (func (export "stack-below") (param i32) (result i32)
    (local $l i32)
    (local.set $l (i32.const 1000))
    (i32.const 10)
    (block $h (result i32)
      (try_table (result i32) (catch $e1 $h)
        (i32.const 20)
        (call $throw-e1-r (local.get 0))
        (i32.add)))
    (i32.add)
    (local.get $l)
    (i32.add))

  (func (export "catch-to-loop") (result i32)
    (local $n i32)
    (i32.const 0)
    (loop $l (param i32) (result i32)
      (local.set $n)
      (try_table (catch $e1 $l)
        (if (i32.lt_u (local.get $n) (i32.const 5))
          (then (throw $e1 (i32.add (local.get $n) (i32.const 1))))))
      (local.get $n)))

  (func (export "throw-in-loop") (param i32) (result i32)
    (local $i i32) (local $sum i32)
    (block $done
      (loop $l
        (br_if $done (i32.ge_u (local.get $i) (local.get 0)))
        (block $h (result i32)
          (try_table (result i32) (catch $e1 $h)
            (call $throw-e1-r (local.get $i))))
        (local.set $sum (i32.add (local.get $sum)))
        (local.set $i (i32.add (local.get $i) (i32.const 1)))
        (br $l)))
    (local.get $sum))

  (func (export "br-out-of-try") (param i32) (result i32)
    (block $out (result i32)
      (block $h (result i32)
        (try_table (result i32) (catch $e1 $h)
          (br_if $out (i32.const 3) (local.get 0))
          (throw $e1 (i32.const 4))))
      (i32.const 10) (i32.add)))

  ;; After a branch out of the try_table, its handler no longer applies.
  (func (export "throw-after-br") (result i32)
    (block $outer (result i32)
      (try_table (result i32) (catch $e1 $outer)
        (block $inner (result i32)
          (block $skip
            (try_table (catch $e1 $inner) (br $skip))
            (unreachable))
          (throw $e1 (i32.const 12))))))

  (func (export "pass-ref") (param externref) (result externref)
    (block $h (result externref)
      (try_table (catch $eref $h) (throw $eref (local.get 0)))
      (ref.null extern)))

  (func (export "trap-not-caught") (result i32)
    (block $h
      (try_table (catch_all $h) (unreachable)))
    (i32.const 1))
)

(assert_exception (invoke "throw-e0"))
(assert_return (invoke "catch-or-fall-through" (i32.const 0)) (i32.const 23))
(assert_return (invoke "catch-or-fall-through" (i32.const 1)) (i32.const 42))
(assert_return (invoke "catch-param" (i32.const 17)) (i32.const 17))
(assert_return (invoke "catch-params")
  (i32.const 1) (i64.const 2) (f32.const 3.5) (f64.const 4.25))
(assert_return (invoke "catch-all") (i32.const 1))
(assert_return (invoke "first-clause-catch") (i32.const 5))
(assert_return (invoke "first-clause-catch-all") (i32.const 99))
(assert_return (invoke "other-tag-passes") (i32.const 6))
(assert_return (invoke "rethrow-from-handler") (i32.const 11))
(assert_return (invoke "catch-from-deep" (i32.const 0)) (i32.const 77))
(assert_return (invoke "catch-from-deep" (i32.const 50)) (i32.const 77))
(assert_return (invoke "call-before-try") (i32.const 7))
(assert_return (invoke "call-after-try") (i32.const 9))
(assert_return (invoke "call-last") (i32.const 8))
(assert_return (invoke "catch-skips-rest" (i32.const 2)) (i32.const 2))
(assert_return (invoke "return-call" (i32.const 3)) (i32.const 3))
(assert_return (invoke "try-params" (i32.const 3)) (i32.const 4))
(assert_return (invoke "throw-block-param" (i32.const 5)) (i32.const 5))
(assert_return (invoke "stack-below" (i32.const 2)) (i32.const 1012))
(assert_return (invoke "catch-to-loop") (i32.const 5))
(assert_return (invoke "throw-in-loop" (i32.const 1000)) (i32.const 499500))
(assert_return (invoke "br-out-of-try" (i32.const 1)) (i32.const 3))
(assert_return (invoke "br-out-of-try" (i32.const 0)) (i32.const 14))
(assert_return (invoke "throw-after-br") (i32.const 12))
(assert_return (invoke "pass-ref" (ref.extern 1)) (ref.extern 1))
(assert_return (invoke "pass-ref" (ref.null extern)) (ref.null extern))
(assert_trap (invoke "trap-not-caught") "unreachable")
;; An uncaught exception and a trap leave the instance usable.
(assert_exception (invoke "throw-e0"))
(assert_return (invoke "catch-param" (i32.const 18)) (i32.const 18))

(assert_invalid
  (module
    (tag $e (param i32))
    (func (block $h (result i64) (try_table (catch $e $h))) (drop)))
  "type mismatch")
(assert_invalid
  (module
    (func (result i32) (block $h (result i32) (try_table (catch_all $h)) (i32.const 0))))
  "type mismatch")
(assert_invalid
  (module (func (block $h (try_table (catch 0 $h)))))
  "unknown tag")
(assert_invalid
  (module (func (throw 0)))
  "unknown tag")
(assert_invalid
  (module (tag (param i32)) (func (throw 0)))
  "type mismatch")
