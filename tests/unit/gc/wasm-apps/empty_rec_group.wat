(module
  ;; The type section counts recursive-type *entries*, and an empty rec group
  ;; is an entry that defines no type. Taking that count as the number of
  ;; types leaves the tail of the array unfilled, and every one of those slots
  ;; is then reported as an unknown type -- so the empty groups below have to
  ;; not shift what $c, $d and $e mean.
  (rec)
  (rec (type $a (struct (field (ref null $b))))
       (type $b (struct (field (ref null $a)))))
  (rec)
  (rec)
  (type $c (func (result i32)))
  (rec (type $d (array (mut i32))))
  (rec)
  (type $e (struct (field $x i32)))

  ;; assert_return(invoke "array_len"), 5)
  (func (export "array_len") (type $c)
    (array.len (array.new_default $d (i32.const 5)))
  )

  ;; assert_return(invoke "struct_field"), 7)
  (func (export "struct_field") (result i32)
    (struct.get $e $x (struct.new $e (i32.const 7)))
  )

  ;; assert_return(invoke "rec_group_is_intact"), 1)
  (func (export "rec_group_is_intact") (result i32)
    (ref.is_null (struct.get 0 0 (struct.new $a (ref.null $b))))
  )
)
