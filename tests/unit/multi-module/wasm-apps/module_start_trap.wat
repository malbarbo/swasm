;; The start function is of another module, and traps
(module
  (import "counter" "trap" (func $start))
  (start $start))
