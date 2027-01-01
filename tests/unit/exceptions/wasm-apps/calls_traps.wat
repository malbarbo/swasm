;; Each function calls the one of another instance
(module
  (import "traps" "WASM_EXCE_UNREACHABLE" (func $unreachable))
  (import "traps" "WASM_EXCE_UNCAUGHT" (func $uncaught))
  (import "traps" "WASM_EXCE_HOST" (func $host))
  (import "traps" "WASM_EXCE_UNLINKED_FUNCTION" (func $unlinked))
  (func (export "WASM_EXCE_UNREACHABLE") (call $unreachable))
  (func (export "WASM_EXCE_UNCAUGHT") (call $uncaught))
  (func (export "WASM_EXCE_HOST") (call $host))
  (func (export "WASM_EXCE_UNLINKED_FUNCTION") (call $unlinked)))
