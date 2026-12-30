(module
  (type $a (array (mut i8)))
  (func (export "null_src") (array.copy $a $a (array.new_default $a (i32.const 1)) (i32.const 9) (ref.null $a) (i32.const 0) (i32.const 0)))
  (func (export "null_dst") (array.copy $a $a (ref.null $a) (i32.const 0) (array.new_default $a (i32.const 1)) (i32.const 9) (i32.const 0))))
(assert_trap (invoke "null_src") "null array reference")
(assert_trap (invoke "null_dst") "null array reference")
