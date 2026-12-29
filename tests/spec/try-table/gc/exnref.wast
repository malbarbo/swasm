;; exnref as a value, and the GC. catch_ref allocates the object of the
;; exception, so the loops here make the GC run many times over.

(module
  (tag $e)
  (tag $i (param i32))
  (tag $chain (param i32 exnref))
  (tag $many (param exnref i64 exnref f64 i32))

  (table $t 4 exnref)
  (global $g (mut exnref) (ref.null exn))

  (func $make (param i32) (result exnref)
    (block $h (result i32 exnref)
      (try_table (catch_ref $i $h) (throw $i (local.get 0)))
      (unreachable))
    (return))

  ;; as $make, but the exception goes through a call
  (func $throw_i (param i32) (throw $i (local.get 0)))
  (func $make_call (param i32) (result exnref)
    (block $h (result i32 exnref)
      (try_table (catch_ref $i $h) (call $throw_i (local.get 0)))
      (unreachable))
    (return))

  (func $make_chain (param i32 exnref) (result exnref)
    (block $h (result i32 exnref exnref)
      (try_table (catch_ref $chain $h)
        (throw $chain (local.get 0) (local.get 1)))
      (unreachable))
    (return))

  (func $garbage (param i32)
    (loop $l
      (drop (call $make_call (local.get 0)))
      (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))))

  (func $value (param exnref) (result i32)
    (block $h (result i32)
      (try_table (catch $i $h) (throw_ref (local.get 0)))
      (unreachable)))

  (func (export "null") (throw_ref (ref.null exn)))
  (func (export "null-caught") (result i32)
    (block $h (try_table (catch_all $h) (throw_ref (ref.null exn))))
    (i32.const 1))
  (func (export "is-null") (param i32) (result i32)
    (ref.is_null
      (if (result exnref) (local.get 0)
        (then (ref.null exn)) (else (call $make (i32.const 1))))))

  (func (export "local") (result i32) (local $x exnref)
    (local.set $x (call $make (i32.const 11)))
    (call $garbage (i32.const 100000))
    (call $value (local.get $x)))

  (func (export "global") (result i32)
    (global.set $g (call $make (i32.const 12)))
    (call $garbage (i32.const 100000))
    (call $value (global.get $g)))

  (func (export "table") (result i32)
    (table.set $t (i32.const 3) (call $make (i32.const 13)))
    (call $garbage (i32.const 100000))
    (call $value (table.get $t (i32.const 3))))

  ;; on the operand stack below the try_table, while catch_ref allocates: the
  ;; exception of a throw, and the one of a call
  (func (export "operand-throw") (param $n i32) (result i32)
    (local $sum i32)
    (loop $l
      (call $make (local.get $n))
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (throw $e))
        (unreachable))
      (drop)
      (call $value)
      (local.set $sum (i32.add (local.get $sum)))
      (br_if $l (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (local.get $sum))

  (func (export "operand-call") (param $n i32) (result i32)
    (local $sum i32)
    (loop $l
      (call $make (local.get $n))
      (block $h (result exnref)
        (try_table (catch_all_ref $h) (call $throw_i (i32.const 5)))
        (unreachable))
      (drop)
      (call $value)
      (local.set $sum (i32.add (local.get $sum)))
      (br_if $l (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (local.get $sum))

  (func (export "operand-throw_ref") (param $n i32) (result i32)
    (local $sum i32)
    (loop $l
      (call $make (local.get $n))
      (block $h (result exnref)
        (try_table (catch_all_ref $h)
          (throw_ref (call $make_call (i32.const 5))))
        (unreachable))
      (drop)
      (call $value)
      (local.set $sum (i32.add (local.get $sum)))
      (br_if $l (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (local.get $sum))

  ;; an exception whose value is an exception, 1000 deep
  (func (export "chain") (result i32)
    (local $n i32) (local $sum i32) (local $x exnref)
    (local.set $n (i32.const 1000))
    (loop $l
      (local.set $x (call $make_chain (local.get $n) (local.get $x)))
      (br_if $l (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))
    (call $garbage (i32.const 100000))
    (loop $l
      (block $h (result i32 exnref)
        (try_table (catch $chain $h) (throw_ref (local.get $x)))
        (unreachable))
      (local.set $x)
      (local.set $sum (i32.add (local.get $sum)))
      (br_if $l (i32.eqz (ref.is_null (local.get $x)))))
    (local.get $sum))

  ;; references among numbers: all of them come back in their place
  (func (export "many") (result i32 i64 i32 f64 i32)
    (local $x exnref) (local $a exnref) (local $b exnref)
    (local $l i64) (local $d f64) (local $n i32)
    (block $h (result exnref)
      (try_table (catch_all_ref $h)
        (throw $many (call $make (i32.const 1)) (i64.const 2)
                     (call $make (i32.const 3)) (f64.const 4) (i32.const 5)))
      (unreachable))
    (local.set $x)
    (call $garbage (i32.const 100000))
    (block $h (result exnref i64 exnref f64 i32)
      (try_table (catch $many $h) (throw_ref (local.get $x)))
      (unreachable))
    (local.set $n) (local.set $d) (local.set $b) (local.set $l) (local.set $a)
    (call $value (local.get $a)) (local.get $l)
    (call $value (local.get $b)) (local.get $d) (local.get $n))

  ;; the same reference is thrown twice, and passes a clause of another tag
  (func (export "twice") (result i32) (local $x exnref)
    (local.set $x (call $make (i32.const 21)))
    (i32.add (call $value (local.get $x))
      (block $h (result i32)
        (try_table (catch $i $h)
          (block $no
            (try_table (catch $e $no) (throw_ref (local.get $x)))))
        (unreachable))))

  ;; what Gleam does: catch its own tag, clean up and let any other go on
  (func $cleanup (param i32)
    (block $mine (result i32)
      (block $other (result exnref)
        (try_table (catch $i $mine) (catch_all_ref $other)
          (if (local.get 0)
            (then (throw $i (i32.const 1))) (else (throw $e))))
        (unreachable))
      (global.set $g (ref.null exn))
      (throw_ref))
    (drop))
  (func (export "cleanup") (param i32) (result i32)
    (global.set $g (call $make (i32.const 1)))
    (block $h
      (try_table (catch $e $h)
        (call $cleanup (local.get 0))
        (return (i32.const 1))))
    (i32.add (i32.const 2) (ref.is_null (global.get $g))))

  ;; the label of the clause is a loop
  (func (export "loop") (result i32) (local $n i32)
    (ref.null exn)
    (loop $l (param exnref)
      (drop)
      (local.set $n (i32.add (local.get $n) (i32.const 1)))
      (if (i32.lt_u (local.get $n) (i32.const 10))
        (then (try_table (catch_all_ref $l) (throw $e)))))
    (local.get $n))

  ;; the clause goes to the function's own label
  (func $to_function (result i32 exnref)
    (try_table (catch_ref $i 0) (throw $i (i32.const 31)))
    (unreachable))
  (func (export "function-label") (result i32)
    (call $to_function)
    (call $value)
    (i32.add))

  ;; a throw_ref in dead code
  (func (export "dead") (result i32)
    (return (i32.const 7))
    (throw_ref))
)

(assert_trap (invoke "null") "null exception reference")
(assert_trap (invoke "null-caught") "null exception reference")
(assert_return (invoke "is-null" (i32.const 0)) (i32.const 0))
(assert_return (invoke "is-null" (i32.const 1)) (i32.const 1))
(assert_return (invoke "local") (i32.const 11))
(assert_return (invoke "global") (i32.const 12))
(assert_return (invoke "table") (i32.const 13))
(assert_return (invoke "operand-throw" (i32.const 20000)) (i32.const 200010000))
(assert_return (invoke "operand-call" (i32.const 20000)) (i32.const 200010000))
(assert_return (invoke "operand-throw_ref" (i32.const 20000)) (i32.const 200010000))
(assert_return (invoke "chain") (i32.const 500500))
(assert_return (invoke "many") (i32.const 1) (i64.const 2) (i32.const 3) (f64.const 4) (i32.const 5))
(assert_return (invoke "twice") (i32.const 42))
(assert_return (invoke "cleanup" (i32.const 1)) (i32.const 1))
(assert_return (invoke "cleanup" (i32.const 0)) (i32.const 3))
(assert_return (invoke "loop") (i32.const 10))
(assert_return (invoke "function-label") (i32.const 62))
(assert_return (invoke "dead") (i32.const 7))

(assert_invalid (module (func (throw_ref (ref.null extern)))) "type mismatch")
(assert_invalid (module (func (throw_ref (i32.const 0)))) "type mismatch")
(assert_invalid (module (func (result externref) (ref.null exn))) "type mismatch")
(assert_invalid (module (func (result exnref) (ref.null func))) "type mismatch")
(assert_invalid
  (module (func (result externref)
    (try_table (catch_all_ref 0)) (unreachable)))
  "type mismatch")
