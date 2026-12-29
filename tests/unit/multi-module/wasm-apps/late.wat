;; Calls the native function late_lib exports again
(module
  (import "late_lib" "seven" (func $seven (result i32)))
  (func (export "seven") (result i32) (call $seven)))
