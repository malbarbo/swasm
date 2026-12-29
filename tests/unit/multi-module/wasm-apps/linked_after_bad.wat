;; Imports from linked_bad_start.wat after its instantiation failed once
(module
  (import "linked_bad_start" "seven" (func $seven (result i32)))
  (export "seven" (func $seven)))
