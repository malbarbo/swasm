;; Fixture of the native calls of wasm_runtime_reference_test.cc. `many` has
;; more integers and more floats than the registers of a call hold: the last
;; float of each size goes on the stack.
(module
  (import "host" "many" (func $many
    (param i64 i64 i64 i64 i64 i64 i64 f32 f32 f32 f32 f64 f64 f64 f64 f32 f64 externref)
    (result i64)))
  (import "host" "half" (func $half (param f32) (result f32)))
  (import "host" "twice" (func $twice (param f64) (result f64)))
  (import "host" "same" (func $same (param externref) (result externref)))
  (import "raw" "many" (func $raw_many
    (param i64 i64 i64 i64 i64 i64 i64 f32 f32 f32 f32 f64 f64 f64 f64 f32 f64)
    (result i64)))
  (import "raw" "half" (func $raw_half (param f32) (result f32)))
  (import "raw" "length" (func $raw_length (param i32 i32 i32) (result i32)))

  (memory 1)
  (data (i32.const 8) "abc\00")
  (data (i32.const 65533) "xyz")

  (func (export "many") (param externref) (result i64)
    (call $many
      (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
      (i64.const 6) (i64.const 0x700000000)
      (f32.const 8.5) (f32.const 9.5) (f32.const 10.5) (f32.const 11.5)
      (f64.const 12.25) (f64.const 13.25) (f64.const 14.25) (f64.const 15.25)
      (f32.const 16.5) (f64.const 17.25)
      (local.get 0)))
  (func (export "raw_many") (result i64)
    (call $raw_many
      (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5)
      (i64.const 6) (i64.const 0x700000000)
      (f32.const 8.5) (f32.const 9.5) (f32.const 10.5) (f32.const 11.5)
      (f64.const 12.25) (f64.const 13.25) (f64.const 14.25) (f64.const 15.25)
      (f32.const 16.5) (f64.const 17.25)))
  (func (export "half") (param f32) (result f32) (call $half (local.get 0)))
  (func (export "raw_half") (param f32) (result f32) (call $raw_half (local.get 0)))
  (func (export "twice") (param f64) (result f64) (call $twice (local.get 0)))
  (func (export "same") (param externref) (result externref) (call $same (local.get 0)))
  ;; a buffer, its length, and a string
  (func (export "raw_length") (param i32 i32 i32) (result i32)
    (call $raw_length (local.get 0) (local.get 1) (local.get 2)))
)
