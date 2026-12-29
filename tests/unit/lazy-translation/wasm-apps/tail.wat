;; f calls g, which calls h by a tail call when its argument is not zero. h
;; takes no parameter, so the tail call allocates nothing before h's
;; translation.
(module
  (func $f (export "f") (param i32) (result i32)
    (i32.add (call $g (local.get 0)) (i32.const 1)))
  (func $g (param i32) (result i32)
    (if (i32.eqz (local.get 0)) (then (return (i32.const 0))))
    (return_call $h))
  (func $h (result i32)
    (i32.const 2)))
