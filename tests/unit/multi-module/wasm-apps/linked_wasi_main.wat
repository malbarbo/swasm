;; The runtime makes the instance of linked_wasi_writer.wat before the context
;; of WASI of this one is needed
(module
  (import "linked_wasi_writer" "error" (global $error (mut i32)))
  (func (export "error") (result i32) (global.get $error)))
