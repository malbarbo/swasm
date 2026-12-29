;; A wasm exception that carries a reference and is still pending while a
;; native function runs: "outer" calls the native "reenter", which calls
;; "throw_inner" (nothing there catches what it throws), then "churn" (which
;; allocates enough to collect), and then returns with the exception still
;; set, for "outer" to catch. The struct has to survive the collection, and
;; "throw_and_catch", called in place of "churn", must not replace it.
(module
  (type $s (struct (field i32)))
  (tag $e (param (ref null $s)))
  (import "env" "reenter" (func $reenter))

  (func (export "throw_inner")
    (throw $e (struct.new $s (i32.const 12345))))

  ;; garbage of the struct's size, with another value in its field
  (func (export "churn")
    (local $i i32)
    (loop $l
      (drop (struct.new $s (local.get $i)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (i32.const 50000)))))

  ;; throws and catches another exception of the same tag
  (func (export "throw_and_catch")
    (block $h (result (ref null $s))
      (try_table (catch $e $h) (throw $e (struct.new $s (i32.const 999))))
      (ref.null $s))
    (drop))

  (func (export "outer") (result i32)
    (block $h (result (ref null $s))
      (try_table (catch $e $h) (call $reenter))
      (ref.null $s))
    (struct.get $s 0))
)
