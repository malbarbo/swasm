;; Linked after linked_second.wat, whose function it calls
(module
  (import "linked_second" "set_global" (func $set_global (result i32)))
  (import "linked_lib" "next" (func $next (result i32)))
  (export "function" (func $set_global))
  (export "next" (func $next)))
