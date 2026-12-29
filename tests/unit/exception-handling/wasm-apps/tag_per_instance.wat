;; Each instance of a module has tags of its own. "catch_from_other" calls
;; the native "throw_in_other", which runs "throw_inner" of another instance
;; of this module and passes its exception on: the catch of $e here must
;; not take it, only the catch_all.
(module
  (tag $e (param i32))
  (import "env" "throw_in_other" (func $throw_in_other))

  (func (export "throw_inner")
    (throw $e (i32.const 1)))

  ;; 99 if the catch_all takes the exception
  (func (export "catch_from_other") (result i32)
    (block $all
      (block $h (result i32)
        (try_table (catch $e $h) (catch_all $all) (call $throw_in_other))
        (i32.const -1))
      (return))
    (i32.const 99))
)
