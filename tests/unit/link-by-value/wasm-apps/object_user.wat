;; Imports the global of object_owner.wat
(module
  (type $s (struct (field i32)))
  (type $a (array (mut i64)))
  (import "owner" "object" (global $g (mut (ref null $s))))
  (import "owner" "forget" (func $forget))
  (import "env" "watch" (func $watch (param (ref null $s))))
  (export "forget" (func $forget))
  (func (export "watch") (call $watch (global.get $g)))
  ;; enough objects that the heap is collected
  (func (export "fill") (local $i i32)
    (loop $l
      (drop (array.new_default $a (i32.const 20000)))
      (br_if $l (i32.lt_u
        (local.tee $i (i32.add (local.get $i) (i32.const 1)))
        (i32.const 2000))))))
