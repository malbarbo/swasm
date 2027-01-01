;; Exports a global with an object, and a function that takes the object from it
(module
  (type $s (struct (field i32)))
  (global $g (export "object") (mut (ref null $s)) (struct.new $s (i32.const 5)))
  (func (export "forget") (global.set $g (ref.null $s))))
