;; Exports again the function cycle_a exports again from here
(module
  (import "cycle_a" "g" (func $g))
  (export "f" (func $g)))
