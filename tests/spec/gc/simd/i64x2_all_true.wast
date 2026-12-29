;; A lane with only its sign bit set is not zero, though as a double it is -0.0

(module
  (func (export "all_true") (param i64 i64) (result i32)
    (i64x2.all_true
      (i64x2.replace_lane 1 (i64x2.splat (local.get 0)) (local.get 1)))))

(assert_return (invoke "all_true" (i64.const 1) (i64.const 0x8000000000000000))
               (i32.const 1))
(assert_return (invoke "all_true" (i64.const 0x8000000000000000) (i64.const 1))
               (i32.const 1))
(assert_return (invoke "all_true" (i64.const 1) (i64.const 0)) (i32.const 0))
(assert_return (invoke "all_true" (i64.const 0) (i64.const 1)) (i32.const 0))
;; as doubles, not a number
(assert_return (invoke "all_true" (i64.const -1) (i64.const -1)) (i32.const 1))
