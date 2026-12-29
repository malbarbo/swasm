;; Functions with constants: a caller writes the arguments after the
;; callee's constants, so how many there are matters before the callee runs
(module
  (type $t (func (param i32) (result i64)))
  (table 2 funcref)
  (elem (i32.const 0) $add $mul)
  (func $add (export "add") (type $t)
    (i64.add (i64.extend_i32_u (local.get 0)) (i64.const 0x123456789)))
  (func $mul (export "mul") (type $t)
    (i64.mul (i64.extend_i32_u (local.get 0)) (i64.const 0x987654321)))
  (func (export "add_via_call") (param i32) (result i64)
    (i64.add (call $add (local.get 0)) (i64.const 7)))
)
