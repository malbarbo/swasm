;; array.new_fixed in a function, with elements of 2 and 8 bytes and with
;; references. Each function makes 1, 2 and 3, and returns 321: the element 0,
;; ten times the element 1 and a hundred times the element 2.
(module
  (type $s (struct (field i32)))
  (type $i16 (array (mut i16)))
  (type $i64 (array (mut i64)))
  (type $f64 (array (mut f64)))
  (type $i31ref (array (mut i31ref)))
  (type $structref (array (mut (ref $s))))
  (func (export "i16") (result i32) (local (ref $i16))
    (local.set 0 (array.new_fixed $i16 3
      (i32.const 1) (i32.const 2) (i32.const 3)))
    (i32.add (array.get_u $i16 (local.get 0) (i32.const 0))
      (i32.add
        (i32.mul (i32.const 10) (array.get_u $i16 (local.get 0) (i32.const 1)))
        (i32.mul (i32.const 100) (array.get_u $i16 (local.get 0) (i32.const 2))))))
  (func (export "i64") (result i32) (local (ref $i64))
    (local.set 0 (array.new_fixed $i64 3
      (i64.const 1) (i64.const 2) (i64.const 3)))
    (i32.add (i32.wrap_i64 (array.get $i64 (local.get 0) (i32.const 0)))
      (i32.add
        (i32.mul (i32.const 10) (i32.wrap_i64 (array.get $i64 (local.get 0) (i32.const 1))))
        (i32.mul (i32.const 100) (i32.wrap_i64 (array.get $i64 (local.get 0) (i32.const 2)))))))
  (func (export "f64") (result i32) (local (ref $f64))
    (local.set 0 (array.new_fixed $f64 3
      (f64.const 1) (f64.const 2) (f64.const 3)))
    (i32.add (i32.trunc_f64_s (array.get $f64 (local.get 0) (i32.const 0)))
      (i32.add
        (i32.mul (i32.const 10) (i32.trunc_f64_s (array.get $f64 (local.get 0) (i32.const 1))))
        (i32.mul (i32.const 100) (i32.trunc_f64_s (array.get $f64 (local.get 0) (i32.const 2)))))))
  (func (export "i31ref") (result i32) (local (ref $i31ref))
    (local.set 0 (array.new_fixed $i31ref 3
      (ref.i31 (i32.const 1)) (ref.i31 (i32.const 2)) (ref.i31 (i32.const 3))))
    (i32.add (i31.get_u (array.get $i31ref (local.get 0) (i32.const 0)))
      (i32.add
        (i32.mul (i32.const 10) (i31.get_u (array.get $i31ref (local.get 0) (i32.const 1))))
        (i32.mul (i32.const 100) (i31.get_u (array.get $i31ref (local.get 0) (i32.const 2)))))))
  (func (export "structref") (result i32) (local (ref $structref))
    (local.set 0 (array.new_fixed $structref 3
      (struct.new $s (i32.const 1)) (struct.new $s (i32.const 2)) (struct.new $s (i32.const 3))))
    (i32.add (struct.get $s 0 (array.get $structref (local.get 0) (i32.const 0)))
      (i32.add
        (i32.mul (i32.const 10) (struct.get $s 0 (array.get $structref (local.get 0) (i32.const 1))))
        (i32.mul (i32.const 100) (struct.get $s 0 (array.get $structref (local.get 0) (i32.const 2))))))))
