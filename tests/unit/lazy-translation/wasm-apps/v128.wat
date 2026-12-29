;; All the lanes of a v128 among the parameters of a block, and of one chosen by
;; a typed select. Every export is (i32) -> i64.
(module
  (func (export "block") (param i32) (result i64)
    (v128.const i64x2 1 2)
    (local.get 0)
    (block (param v128 i32) (result i64)
      (drop)
      (i64x2.extract_lane 1)))
  (func (export "select") (param i32) (result i64) (local v128)
    (local.set 1 (v128.const i64x2 1 2))
    (i64x2.extract_lane 1
      (select (result v128) (local.get 1) (v128.const i64x2 3 4) (local.get 0)))))
