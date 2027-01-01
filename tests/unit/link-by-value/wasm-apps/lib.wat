;; What the other modules import, under names that they do not use
(module
  (import "env" "host" (func $host (result i32)))
  (global (export "lib global") (mut i32) (i32.const 7))
  (table (export "lib table") 2 4 funcref)
  (elem (i32.const 1) $seven)
  (memory (export "lib memory") 1 2)
  (data (i32.const 0) "\07")
  (tag $tag (export "lib tag") (param i32))
  (func $seven (export "lib seven") (result i32) (i32.const 7))
  (func (export "lib nine") (result i32) (i32.const 9))
  (func (export "lib throw") (throw $tag (i32.const 7)))
  (export "lib host" (func $host)))
