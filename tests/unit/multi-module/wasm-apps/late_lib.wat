;; Exports a native function the host registers after the load
(module
  (import "host_late" "seven" (func $seven (result i32)))
  (export "seven" (func $seven)))
