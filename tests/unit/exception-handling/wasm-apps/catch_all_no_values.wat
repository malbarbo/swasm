;; A catch_all whose label takes no values: the clause copies nothing.
(module
  (tag $e (param i32))
  (func (export "f") (result i32)
    (block $all
      (try_table (catch_all $all)
        (throw $e (i32.const 1))))
    (i32.const 42))
)
