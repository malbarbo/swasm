;; Exports again the native function reexport_lib exports
(module
  (import "reexport_lib" "seven" (func $seven (result i32)))
  (export "seven" (func $seven)))
