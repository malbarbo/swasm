;; Types, and a function, for the host to make and inspect objects
(module
  (type $vec (sub (struct (field i32) (field (mut i64)))))
  (type $sub (sub $vec (struct (field i32) (field (mut i64))
                               (field (mut (ref null $vec))))))
  (type $bytes (array (mut i8)))
  (type $refs (array (ref null $vec)))
  (type $take (func (param i32 (ref null $vec)) (result (ref $sub))))
  (type $add (func (param i32 i32) (result i32)))
  (type $other (struct (field f32)))
  ;; the same type as $vec, in a group of its own
  (type $vec2 (sub (struct (field i32) (field (mut i64)))))
  (type $all (func
    (param i32 i64 f32 f64 funcref externref anyref eqref i31ref
           structref arrayref nullref nullfuncref nullexternref
           (ref func) (ref extern) (ref any) (ref eq) (ref i31)
           (ref struct) (ref array) (ref none) (ref nofunc) (ref noextern)
           (ref 3))))
  (type $last (sub final $sub (struct (field i32) (field (mut i64))
                                      (field (mut (ref null $vec)))
                                      (field (mut i16)))))

  (func $add_one_more (export "add") (type $add)
    (i32.add (i32.add (local.get 0) (local.get 1)) (i32.const 1))))
