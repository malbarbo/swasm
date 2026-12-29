;; The fast interpreter puts a return in place of a jump, or of a copy of a
;; result, that only leads to the function's end. These reach it in each way,
;; and in some that may not return the value the jump carries.

(module
  ;; each arm copies a local to the if's result
  (func (export "arms") (param i32 i32 i32) (result i32)
    (if (result i32) (local.get 0)
      (then (local.get 1))
      (else (local.get 2))))

  (func (export "arms64") (param i32 i64 i64) (result i64)
    (if (result i64) (local.get 0)
      (then (local.get 1))
      (else (local.get 2))))

  ;; the if's value is dropped, and a local returned, with no code between
  (func (export "dropped") (param i32 i32 i32) (result i32)
    (if (result i32) (local.get 0)
      (then (local.get 1))
      (else (local.get 2)))
    drop
    local.get 0)

  ;; the same with a return, and a value of another size
  (func (export "dropped64") (param i32 i64 i64) (result i32)
    (if (result i64) (local.get 0)
      (then (local.get 1))
      (else (local.get 2)))
    drop
    local.get 0
    return)

  ;; what is returned was on the stack before the block
  (func (export "under") (param i32 i32) (result i32)
    (i32.add (local.get 0) (i32.const 1))
    (if (result i32) (local.get 0)
      (then (local.get 1))
      (else (i32.const 7)))
    drop)

  ;; the outer block copies the result of the inner one again, as a value was
  ;; under it
  (func (export "nested") (param i32 i32 i32) (result i32)
    (block (result i32)
      (i32.mul (local.get 1) (i32.const 3))
      (block (param i32) (result i32)
        drop
        (if (result i32) (local.get 0)
          (then (local.get 1))
          (else (local.get 2))))))

  (func (export "nested_under") (param i32 i32 i32) (result i32)
    (i32.mul (local.get 1) (i32.const 3))
    (if (result i32) (local.get 0)
      (then (local.get 1))
      (else (local.get 2)))
    return)

  ;; a br to the function's label, and one out of two blocks
  (func (export "br") (param i32 i32 i32) (result i32)
    (block (result i32)
      (block
        (br_if 0 (i32.eqz (local.get 0)))
        (br 2 (local.get 1)))
      (block (result i32)
        (br 1 (local.get 2)))))

  ;; the value a br carries isn't the one returned
  (func (export "br_dropped") (param i32 i32) (result i32)
    (block (result i32)
      (if (local.get 0) (then (br 1 (local.get 1))))
      (br 0 (i32.const 5)))
    drop
    local.get 1)

  ;; no value at all
  (global $g (mut i32) (i32.const 0))
  (func $void (param i32)
    (if (local.get 0)
      (then (global.set $g (i32.const 1)) (br 0))
      (else (global.set $g (i32.const 2)))))
  (func (export "void") (param i32) (result i32)
    (call $void (local.get 0))
    (global.get $g))

  ;; a jump without a value, and one over code that returns a local
  (func (export "skip") (param i32 i32) (result i32)
    (if (local.get 0)
      (then (local.set 1 (i32.const 10)))
      (else (local.set 1 (i32.add (local.get 1) (i32.const 1)))))
    local.get 1)

  ;; the result is a copy of a local that was set since
  (func (export "preserved") (param i32 i32) (result i32)
    local.get 1
    (local.set 1 (i32.const 100))
    (if (param i32) (result i32) (local.get 0)
      (then)
      (else (drop) (local.get 1))))

  ;; the same for two sizes, with a block that sets the locals in between
  (func (export "preserved_mix") (param i32 i64 i32) (result i64)
    local.get 1
    local.get 2
    (if (local.get 0)
      (then
        (local.set 1 (i64.const 1000))
        (local.set 2 (i32.const 2000))))
    local.get 1
    local.get 2
    (local.set 1 (i64.const 5))
    (local.set 2 (i32.const 6))
    i64.extend_i32_s
    i64.add
    local.set 1
    i64.extend_i32_s
    i64.const 100000
    i64.mul
    i64.add
    (i64.add (i64.mul (local.get 1) (i64.const 10))))

  ;; a br with a value to a loop
  (func (export "loop") (param i32) (result i32)
    i32.const 0
    (loop (param i32) (result i32)
      (i32.add (local.get 0))
      (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))
      (if (param i32) (result i32) (then (br 1)))))

  ;; a loop that ends with a br to it, then a branch to the function's end
  (func $count (param i32)
    (block
      (loop
        (br_if 1 (i32.eqz (local.get 0)))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (global.set $g (i32.add (global.get $g) (i32.const 1)))
        (br 0)))
    (br_if 0 (global.get $g)))
  (func (export "count") (param i32) (result i32)
    (global.set $g (i32.const 0))
    (call $count (local.get 0))
    (global.get $g))
  (func (export "count_value") (param i32) (result i32)
    (block (result i32)
      (local.get 0)
      (loop (param i32) (result i32)
        (local.set 0)
        (drop (br_if 1 (i32.const 7) (i32.eqz (local.get 0))))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (br 0 (local.get 0))))
    (br_if 0 (local.get 0)))

  ;; two values
  (func (export "more") (param i32 i32 i32) (result i32 i32)
    (if (result i32 i32) (local.get 0)
      (then (local.get 1) (local.get 2))
      (else (local.get 2) (local.get 1))))

  ;; a reference
  (type $s (struct (field i32)))
  (func $ref (param i32 (ref null $s) (ref null $s)) (result (ref null $s))
    (block (result (ref null $s))
      (if (local.get 0) (then (br 1 (local.get 1))))
      (local.get 2)))
  (func (export "ref") (param i32) (result i32)
    (struct.get $s 0
      (call $ref (local.get 0) (struct.new $s (i32.const 11))
                 (struct.new $s (i32.const 22)))))
)

(assert_return (invoke "arms" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 2))
(assert_return (invoke "arms" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 3))
(assert_return (invoke "arms64" (i32.const 1) (i64.const 0x200000001) (i64.const 3)) (i64.const 0x200000001))
(assert_return (invoke "arms64" (i32.const 0) (i64.const 2) (i64.const 0x300000001)) (i64.const 0x300000001))
(assert_return (invoke "dropped" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 1))
(assert_return (invoke "dropped" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 0))
(assert_return (invoke "dropped64" (i32.const 1) (i64.const 2) (i64.const 3)) (i32.const 1))
(assert_return (invoke "dropped64" (i32.const 0) (i64.const 2) (i64.const 3)) (i32.const 0))
(assert_return (invoke "under" (i32.const 1) (i32.const 9)) (i32.const 2))
(assert_return (invoke "under" (i32.const 0) (i32.const 9)) (i32.const 1))
(assert_return (invoke "nested" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 2))
(assert_return (invoke "nested" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 3))
(assert_return (invoke "nested_under" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 2))
(assert_return (invoke "nested_under" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 3))
(assert_return (invoke "br" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 2))
(assert_return (invoke "br" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 3))
(assert_return (invoke "br_dropped" (i32.const 1) (i32.const 9)) (i32.const 9))
(assert_return (invoke "br_dropped" (i32.const 0) (i32.const 9)) (i32.const 9))
(assert_return (invoke "void" (i32.const 1)) (i32.const 1))
(assert_return (invoke "void" (i32.const 0)) (i32.const 2))
(assert_return (invoke "skip" (i32.const 1) (i32.const 4)) (i32.const 10))
(assert_return (invoke "skip" (i32.const 0) (i32.const 4)) (i32.const 5))
(assert_return (invoke "preserved" (i32.const 1) (i32.const 4)) (i32.const 4))
(assert_return (invoke "preserved" (i32.const 0) (i32.const 4)) (i32.const 100))
(assert_return (invoke "preserved_mix" (i32.const 0) (i64.const 3) (i32.const 4)) (i64.const 400073))
(assert_return (invoke "preserved_mix" (i32.const 1) (i64.const 3) (i32.const 4)) (i64.const 430003))
(assert_return (invoke "loop" (i32.const 4)) (i32.const 10))
(assert_return (invoke "count" (i32.const 5)) (i32.const 5))
(assert_return (invoke "count_value" (i32.const 5)) (i32.const 7))
(assert_return (invoke "more" (i32.const 1) (i32.const 2) (i32.const 3)) (i32.const 2) (i32.const 3))
(assert_return (invoke "more" (i32.const 0) (i32.const 2) (i32.const 3)) (i32.const 3) (i32.const 2))
(assert_return (invoke "ref" (i32.const 1)) (i32.const 11))
(assert_return (invoke "ref" (i32.const 0)) (i32.const 22))
