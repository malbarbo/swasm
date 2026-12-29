;; Calls the native function of the host through the modules that export it
;; again
(module
  (import "reexport_lib" "seven" (func $lib_seven (result i32)))
  (import "reexport_mid" "seven" (func $mid_seven (result i32)))
  (func (export "lib_seven") (result i32) (call $lib_seven))
  (func (export "mid_seven") (result i32) (call $mid_seven)))
