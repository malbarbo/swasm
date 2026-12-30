;; The initializer of a table makes one object, which all its elements share.

(module
  (type $s (struct (field $a (mut i32)) (field $b (mut i64))))
  (type $p (struct (field $s (ref $s)) (field $n i32)))
  (type $v (array (mut i32)))
  (type $r (array (ref $s)))

  ;; 666: the initializer comes before the globals of the module
  (import "spectest" "global_i32" (global $g i32))

  (table $new 3 (ref $s) (struct.new $s (i32.const 7) (i64.const -9)))
  (table $new_default 3 (ref null $s) (struct.new_default $s))
  (table $nested 2 anyref
    (struct.new $p (struct.new $s (i32.const 1) (i64.const 2)) (global.get $g)))
  (table $array 3 (ref $v) (array.new $v (i32.const 5) (global.get $g)))
  (table $array_default 3 arrayref (array.new_default $v (i32.const 4)))
  (table $array_fixed 3 (ref $r)
    (array.new_fixed $r 2 (struct.new $s (i32.const 10) (i64.const 0))
                          (struct.new $s (i32.const 20) (i64.const 0))))
  (table $empty 0 9 eqref (struct.new_default $s))

  (func (export "new") (param $i i32) (result i32 i64)
    (struct.get $s $a (table.get $new (local.get $i)))
    (struct.get $s $b (table.get $new (local.get $i))))
  (func (export "set") (param $i i32) (param $a i32)
    (struct.set $s $a (table.get $new (local.get $i)) (local.get $a)))
  (func (export "new_default") (param $i i32) (result i32 i64)
    (struct.get $s $a (table.get $new_default (local.get $i)))
    (struct.get $s $b (table.get $new_default (local.get $i))))
  (func (export "same") (result i32)
    (ref.eq (table.get $new_default (i32.const 0))
            (table.get $new_default (i32.const 2))))
  (func (export "nested") (param $i i32) (result i32 i32)
    (struct.get $s $a
      (struct.get $p $s (ref.cast (ref $p) (table.get $nested (local.get $i)))))
    (struct.get $p $n (ref.cast (ref $p) (table.get $nested (local.get $i)))))
  (func (export "array") (param $i i32) (param $j i32) (result i32)
    (array.get $v (table.get $array (local.get $i)) (local.get $j)))
  (func (export "array_default") (param $i i32) (result i32)
    (array.len (table.get $array_default (local.get $i))))
  (func (export "array_fixed") (param $i i32) (param $j i32) (result i32)
    (struct.get $s $a
      (array.get $r (table.get $array_fixed (local.get $i)) (local.get $j))))
  (func (export "empty_size") (result i32) (table.size $empty))
  ;; what the tables hold is in use after a collection
  (func (export "allocate") (param $n i32)
    (loop
      (drop (array.new_default $v (i32.const 1000)))
      (br_if 0 (local.tee $n (i32.sub (local.get $n) (i32.const 1)))))))

(assert_return (invoke "new" (i32.const 0)) (i32.const 7) (i64.const -9))
(assert_return (invoke "new" (i32.const 2)) (i32.const 7) (i64.const -9))
(assert_return (invoke "set" (i32.const 0) (i32.const 8)))
(assert_return (invoke "new" (i32.const 2)) (i32.const 8) (i64.const -9))
(assert_return (invoke "new_default" (i32.const 1)) (i32.const 0) (i64.const 0))
(assert_return (invoke "same") (i32.const 1))
(assert_return (invoke "allocate" (i32.const 20000)))
(assert_return (invoke "new" (i32.const 1)) (i32.const 8) (i64.const -9))
(assert_return (invoke "nested" (i32.const 1)) (i32.const 1) (i32.const 666))
(assert_return (invoke "array" (i32.const 2) (i32.const 665)) (i32.const 5))
(assert_trap (invoke "array" (i32.const 2) (i32.const 666)) "out of bounds array access")
(assert_return (invoke "array_default" (i32.const 1)) (i32.const 4))
(assert_return (invoke "array_fixed" (i32.const 0) (i32.const 0)) (i32.const 10))
(assert_return (invoke "array_fixed" (i32.const 2) (i32.const 1)) (i32.const 20))
(assert_return (invoke "empty_size") (i32.const 0))

;; An object of another type
(assert_invalid
  (module
    (type $s (struct))
    (type $v (array i32))
    (table 1 (ref $v) (struct.new $s)))
  "type mismatch")
