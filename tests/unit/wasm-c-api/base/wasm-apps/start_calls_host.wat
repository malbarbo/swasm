(module
  (import "env" "start" (func $host))
  (func $start (call $host))
  (start $start))
