;; Exports the native function it imports
(module
  (import "env" "seven" (func $seven (result i32)))
  (export "seven" (func $seven)))
