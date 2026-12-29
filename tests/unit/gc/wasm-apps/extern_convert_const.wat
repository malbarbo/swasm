(module
  ;; `extern.convert_any` and `any.convert_extern` are constant expressions.
  ;; Each applies to a whole constant expression of its own -- a struct.new,
  ;; or the opposite conversion -- so the operand has to survive loading as an
  ;; expression rather than be flattened to the bare value it leaves behind.
  (type $inner (struct (field i32)))
  (type $s (struct (field externref) (field anyref)))

  (global $g1 externref (extern.convert_any (struct.new $inner (i32.const 55))))
  (global $g2 externref (extern.convert_any (ref.null any)))
  (global $g3 anyref
    (any.convert_extern (extern.convert_any (ref.i31 (i32.const 7)))))
  (global $g4 anyref (any.convert_extern (ref.null extern)))
  ;; nested inside a struct.new field, where the operand kinds live in a
  ;; separate array
  (global $g5 (ref $s)
    (struct.new $s
      (extern.convert_any (struct.new $inner (i32.const 21)))
      (any.convert_extern (extern.convert_any (ref.i31 (i32.const 6))))))

  ;; whole-table initializer, evaluated once for every slot
  (table $t 2 2 externref
    (extern.convert_any (struct.new $inner (i32.const 44))))
  ;; and as an element segment item
  (elem $e externref (item (extern.convert_any (ref.i31 (i32.const 1)))))

  ;; assert_return(invoke "global_struct"), 55)
  (func (export "global_struct") (result i32)
    (struct.get $inner 0
      (ref.cast (ref $inner) (any.convert_extern (global.get $g1)))))

  ;; assert_return(invoke "global_null_any_to_extern"), 1)
  (func (export "global_null_any_to_extern") (result i32)
    (ref.is_null (global.get $g2)))

  ;; assert_return(invoke "global_round_trip"), 7)
  (func (export "global_round_trip") (result i32)
    (i31.get_u (ref.cast (ref i31) (global.get $g3))))

  ;; assert_return(invoke "global_null_extern_to_any"), 1)
  (func (export "global_null_extern_to_any") (result i32)
    (ref.is_null (global.get $g4)))

  ;; assert_return(invoke "struct_field_extern"), 21)
  (func (export "struct_field_extern") (result i32)
    (struct.get $inner 0
      (ref.cast (ref $inner)
        (any.convert_extern (struct.get $s 0 (global.get $g5))))))

  ;; assert_return(invoke "struct_field_any"), 6)
  (func (export "struct_field_any") (result i32)
    (i31.get_u (ref.cast (ref i31) (struct.get $s 1 (global.get $g5)))))

  ;; assert_return(invoke "table_initializer"), 44)
  (func (export "table_initializer") (result i32)
    (struct.get $inner 0
      (ref.cast (ref $inner)
        (any.convert_extern (table.get $t (i32.const 1))))))

  ;; assert_return(invoke "elem_item"), 1)
  (func (export "elem_item") (result i32)
    (table.init $t $e (i32.const 0) (i32.const 0) (i32.const 1))
    (i31.get_u
      (ref.cast (ref i31) (any.convert_extern (table.get $t (i32.const 0))))))
)
