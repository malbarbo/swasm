;; Exports a global of an object of the host
(module
  (global (export "object") (mut externref) (ref.null extern)))
