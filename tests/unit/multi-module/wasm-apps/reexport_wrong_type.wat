;; Imports the native function reexport_lib exports with another type
(module
  (import "reexport_lib" "seven" (func $seven (result f32)))
  (func (export "seven") (result f32) (call $seven)))
