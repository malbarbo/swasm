;; Puts an object of the host in the global of another module
(module
  (import "externref_lib" "object" (global $object (mut externref)))
  (func (export "keep") (param externref)
    (global.set $object (local.get 0))))
