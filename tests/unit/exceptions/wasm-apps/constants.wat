;; An instance of it allocates for each kind of constant and of segment
(module
  (type $pair (struct (field i32)))
  (type $numbers (array (mut i32)))
  (memory 1)
  (table 2 funcref)
  (global (ref $pair) (struct.new $pair (i32.const 1)))
  (global (ref $numbers) (array.new_fixed $numbers 2 (i32.const 1) (i32.const 2)))
  (global (ref func) (ref.func $nothing))
  (elem (i32.const 0) $nothing)
  (elem $passive funcref (ref.func $nothing))
  (data (i32.const 0) "a")
  (func $nothing (export "nothing")))
