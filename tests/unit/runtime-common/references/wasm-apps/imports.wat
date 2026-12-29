;; Fixture of the type cases of wasm_runtime_reference_test.cc: an import of
;; every kind, each exported again. The module is only loaded. It grows its
;; memory because SHRUNK_MEMORY changes the limits of one that never grows.
(module
  (import "host" "f" (func $f (param i64 funcref externref) (result i64 f32 funcref externref)))
  (import "host" "g" (global $g (mut f64)))
  (import "host" "t" (table $t 3 5 externref))
  (import "host" "m" (memory $m 2 4))

  (func (drop (memory.grow (i32.const 1))))

  (export "f2" (func $f))
  (export "g2" (global $g))
  (export "t2" (table $t))
  (export "m2" (memory $m))
)
