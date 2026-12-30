;; A global with a ref.func, read by the constant expressions after it.

(module
  (type $f (func (result i32)))
  (type $s (struct (field (ref $f)) (field funcref)))
  (type $a (array (ref null $f)))

  (func $seven (type $f) (i32.const 7))
  (func $eight (type $f) (i32.const 8))

  (global $g (ref $f) (ref.func $eight))
  (global $any funcref (ref.func $seven))
  (global $copy (ref null $f) (global.get $g))
  (global $copy_of_copy (mut funcref) (global.get $copy))
  (global $in_struct (ref $s) (struct.new $s (global.get $g) (global.get $any)))
  (global $in_array (ref $a)
    (array.new_fixed $a 2 (global.get $copy) (ref.func $seven)))
  (table $t 2 funcref)
  (elem (table $t) (i32.const 1) (ref null $f) (global.get $copy))

  (func (export "copy") (result i32) (call_ref $f (global.get $copy)))
  (func (export "copy_of_copy") (result i32)
    (call_ref $f (ref.cast (ref $f) (global.get $copy_of_copy))))
  (func (export "in_struct") (result i32 i32)
    (call_ref $f (struct.get $s 0 (global.get $in_struct)))
    (call_ref $f (ref.cast (ref $f) (struct.get $s 1 (global.get $in_struct)))))
  (func (export "in_array") (param $i i32) (result i32)
    (call_ref $f (array.get $a (global.get $in_array) (local.get $i))))
  (func (export "in_table") (result i32)
    (call_indirect $t (type $f) (i32.const 1))))

(assert_return (invoke "copy") (i32.const 8))
(assert_return (invoke "copy_of_copy") (i32.const 8))
(assert_return (invoke "in_struct") (i32.const 8) (i32.const 7))
(assert_return (invoke "in_array" (i32.const 0)) (i32.const 8))
(assert_return (invoke "in_array" (i32.const 1)) (i32.const 7))
(assert_return (invoke "in_table") (i32.const 8))
