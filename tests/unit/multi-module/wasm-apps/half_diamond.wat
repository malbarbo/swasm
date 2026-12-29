;; One of the modules that share counter fails to instantiate
(module
  (import "trap" "nothing" (func))
  (import "left" "add" (func (param i32) (result i32)))
  (import "counter" "add" (func (param i32) (result i32))))
