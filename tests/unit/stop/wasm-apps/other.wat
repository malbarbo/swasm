(module
  (type $none (func (result i32)))
  (table $table (export "table") 1 funcref)
  (func (export "br") (result i32) (loop $l (br $l)) unreachable)
  (func (export "leaf") (result i32) (i32.const 1))
  (func (export "back") (result i32)
    (return_call_indirect $table (type $none) (i32.const 0))))
