;; fast-interp translates a function on its first call: an exception thrown
;; by such a function, and one that passes through it, reaches its catch.

(module
  (tag $e (param i64))
  (func $thrower (param i64 i32)
    (throw $e (i64.add (local.get 0)
                       (i64.extend_i32_u (i32.add (local.get 1)
                                                  (i32.const 0x3300))))))
  (func $middle (param i64 i32) (result i64)
    (call $thrower (i64.add (local.get 0) (i64.const 0x110000))
                   (local.get 1))
    (i64.const 0x4444))
  (func (export "catch") (param i64) (result i64)
    (block $h (result i64)
      (try_table (catch $e $h)
        (drop (call $middle (local.get 0) (i32.const 0x22))))
      (i64.const -1)))
)

(assert_return (invoke "catch" (i64.const 1)) (i64.const 0x113323))
