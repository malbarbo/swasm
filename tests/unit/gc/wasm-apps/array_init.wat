;; array.init_data and array.init_elem write into an array that already
;; exists: the destination offset, the segment offset and the length are all
;; checked, the segment offset counts bytes for a data segment and items for
;; an element segment, and an item is any constant expression of reference
;; type.
(module
  (type $a8 (array (mut i8)))
  (type $a32 (array (mut i32)))
  (type $s (sub (struct (field i32))))
  (type $ar (array (mut (ref null $s))))
  (type $aa (array (mut anyref)))

  (data $d "hello world")
  (data $d32 "\01\00\00\00\02\00\00\00")
  (elem $e (ref null $s)
    (struct.new $s (i32.const 42))
    (ref.null $s)
    (struct.new $s (i32.const 7)))
  (elem $ei31 anyref (ref.i31 (i32.const 5)) (ref.i31 (i32.const 6)))

  ;; three bytes into the middle of the array, leaving the rest alone
  (func (export "data_middle") (result i32)
    (local $arr (ref $a8))
    (local.set $arr (array.new_default $a8 (i32.const 8)))
    (array.init_data $a8 $d (local.get $arr)
                     (i32.const 2) (i32.const 1) (i32.const 3))
    (i32.add (i32.mul (i32.const 1000)
                      (array.get_u $a8 (local.get $arr) (i32.const 3)))
             (array.get_u $a8 (local.get $arr) (i32.const 1))))

  ;; the segment offset is in bytes, the length in elements
  (func (export "data_i32_elems") (result i32)
    (local $arr (ref $a32))
    (local.set $arr (array.new_default $a32 (i32.const 2)))
    (array.init_data $a32 $d32 (local.get $arr)
                     (i32.const 0) (i32.const 4) (i32.const 1))
    (array.get $a32 (local.get $arr) (i32.const 0)))

  ;; a zero length at the end of both is in range
  (func (export "data_zero_len") (result i32)
    (local $arr (ref $a8))
    (local.set $arr (array.new_default $a8 (i32.const 4)))
    (array.init_data $a8 $d (local.get $arr)
                     (i32.const 4) (i32.const 11) (i32.const 0))
    (i32.const 1))

  ;; an item built by the segment's own constant expression
  (func (export "elem_middle") (result i32)
    (local $arr (ref $ar))
    (local.set $arr (array.new_default $ar (i32.const 4)))
    (array.init_elem $ar $e (local.get $arr)
                     (i32.const 1) (i32.const 2) (i32.const 1))
    (struct.get $s 0 (array.get $ar (local.get $arr) (i32.const 1))))

  ;; an i31, which is not a heap object at all
  (func (export "elem_i31_item") (result i32)
    (local $arr (ref $aa))
    (local.set $arr (array.new_default $aa (i32.const 2)))
    (array.init_elem $aa $ei31 (local.get $arr)
                     (i32.const 0) (i32.const 1) (i32.const 1))
    (i31.get_u
      (ref.cast (ref i31) (array.get $aa (local.get $arr) (i32.const 0)))))

  ;; a null item stays null, and the slot after the range is untouched
  (func (export "elem_null_item") (result i32)
    (local $arr (ref $ar))
    (local.set $arr (array.new_default $ar (i32.const 4)))
    (array.init_elem $ar $e (local.get $arr)
                     (i32.const 0) (i32.const 0) (i32.const 2))
    (i32.add (i32.mul (i32.const 10)
                      (ref.is_null
                        (array.get $ar (local.get $arr) (i32.const 1))))
             (struct.get $s 0 (array.get $ar (local.get $arr) (i32.const 0)))))

  ;; past the end of the array
  (func (export "oob_array") (result i32)
    (local $arr (ref $a8))
    (local.set $arr (array.new_default $a8 (i32.const 4)))
    (array.init_data $a8 $d (local.get $arr)
                     (i32.const 2) (i32.const 0) (i32.const 3))
    (i32.const 1))

  ;; past the end of the data segment
  (func (export "oob_data") (result i32)
    (local $arr (ref $a8))
    (local.set $arr (array.new_default $a8 (i32.const 16)))
    (array.init_data $a8 $d (local.get $arr)
                     (i32.const 0) (i32.const 9) (i32.const 4))
    (i32.const 1))

  ;; past the end of the element segment
  (func (export "oob_elem") (result i32)
    (local $arr (ref $ar))
    (local.set $arr (array.new_default $ar (i32.const 8)))
    (array.init_elem $ar $e (local.get $arr)
                     (i32.const 0) (i32.const 2) (i32.const 2))
    (i32.const 1))

  ;; a dropped data segment has nothing left to copy
  (func (export "data_dropped") (result i32)
    (local $arr (ref $a8))
    (local.set $arr (array.new_default $a8 (i32.const 4)))
    (data.drop $d)
    (array.init_data $a8 $d (local.get $arr)
                     (i32.const 0) (i32.const 0) (i32.const 1))
    (i32.const 1))

  ;; and neither has a dropped element segment
  (func (export "elem_dropped") (result i32)
    (local $arr (ref $ar))
    (local.set $arr (array.new_default $ar (i32.const 4)))
    (elem.drop $e)
    (array.init_elem $ar $e (local.get $arr)
                     (i32.const 0) (i32.const 0) (i32.const 1))
    (i32.const 1))

  ;; a null array traps before any bound is looked at
  (func (export "null_array") (result i32)
    (array.init_data $a8 $d (ref.null $a8)
                     (i32.const 0) (i32.const 0) (i32.const 0))
    (i32.const 1))
)
