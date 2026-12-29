;; Imports counter after a module that imports it too
(module
  (import "left" "add" (func $left_add (param i32) (result i32)))
  (import "counter" "add" (func $add (param i32) (result i32)))
  (import "counter" "grow" (func $grow (result i32)))
  (func (export "add") (param i32) (result i32)
    (drop (call $left_add (local.get 0)))
    (call $add (local.get 0)))
  (func (export "grow") (result i32) (call $grow)))
