;; The start function is of the host
(module
  (import "env" "started" (func $start))
  (start $start))
