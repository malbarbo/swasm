;; Exports again the function cycle_b exports again from here
(module
  (import "cycle_b" "f" (func $f))
  (export "g" (func $f)))
