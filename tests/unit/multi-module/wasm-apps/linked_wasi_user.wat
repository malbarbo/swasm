;; The runtime makes the instance of linked_wasi_reader.wat
(module
  (import "linked_wasi_reader" "read" (func $read (result i32)))
  (export "read" (func $read)))
