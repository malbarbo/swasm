;; The condition of an if is the local itself, also when the block changes the
;; local, when the local is under the condition too, and when the block has a
;; parameter.
(module
  (func (export "const") (param i32) (result i64)
    (if (i32.const 1) (then (return (i64.const 3))))
    (i64.const 4))
  (func (export "local") (param i32) (result i64)
    (if (local.get 0) (then (return (i64.const 3))))
    (i64.const 4))
  (func (export "under") (param i32) (result i64)
    (local.get 0)
    (if (local.get 0) (then (local.set 0 (i32.const 50))))
    (i64.extend_i32_u (i32.add (local.get 0))))
  (func (export "param") (param i32) (result i64)
    (local.get 0)
    (if (param i32) (result i32) (local.get 0)
      (then (local.set 0 (i32.const 60)) (i32.add (local.get 0)))
      (else (local.set 0 (i32.const 70)) (i32.sub (local.get 0))))
    (i64.extend_i32_s)))
