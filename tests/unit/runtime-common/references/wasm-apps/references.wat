;; Fixture of the cases of wasm_runtime_reference_test.cc: functions that take
;; and return every type of value, and places that keep an externref after the
;; call that gave it.
(module
  (global $kept (mut externref) (ref.null extern))
  (table $slots 2 externref)

  (func (export "echo")
    (param i32 i64 f32 f64 funcref externref)
    (result i32 i64 f32 f64 funcref externref)
    local.get 0
    local.get 1
    local.get 2
    local.get 3
    local.get 4
    local.get 5
  )

  ;; nine arguments of 64 bits
  (func (export "first_and_last")
    (param i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (result i64 i64)
    local.get 0
    local.get 8
  )

  (func (export "forget") (param externref))

  (func (export "keep_in_global") (param externref)
    local.get 0
    global.set $kept
  )

  (func (export "keep_in_table") (param externref)
    i32.const 1
    local.get 0
    table.set $slots
  )
)
