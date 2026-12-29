(module
  (type $ft (func (result i32)))
  (func $f (type $ft) (i32.const 7))

  ;; Table 0 is deliberately not the table this segment feeds, and its element
  ;; type is deliberately incompatible with the segment's. A passive segment
  ;; belongs to no table, so instantiation must not check it against table 0;
  ;; `table.init` is what checks it, against the table its own operand names.
  (table $a 1 1 i31ref)
  (table $b 2 2 funcref)

  (elem $elem funcref (item (ref.func $f)))

  ;; assert_return(invoke "init_other_table"), 7)
  (func (export "init_other_table") (result i32)
    (table.init $b $elem (i32.const 1) (i32.const 0) (i32.const 1))
    (call_indirect $b (type $ft) (i32.const 1))
  )
)
