;; What the validation at load finds out, and LoadArgs.lazy_validation leaves
;; for the first call. Every export is (i32) -> i64.
(module
  (memory $a 1 3)
  (memory $b 1)
  (table $t 1 3 funcref)

  ;; a module without memory.grow gets a memory that cannot grow
  (func (export "grow") (param i32) (result i64)
    (drop (memory.grow $a (local.get 0)))
    (i32.store $a (i32.const 65536) (i32.const 40))
    (i64.extend_i32_u
      (i32.add (memory.size $a) (i32.load $a (i32.const 65536)))))

  ;; the memory it accesses most is not the first one
  (func (export "second") (param i32) (result i64)
    (i64.store $b (i32.const 8) (i64.extend_i32_u (local.get 0)))
    (i64.store $b (i32.const 16) (i64.load $b (i32.const 8)))
    (i64.store $a (i32.const 16) (i64.const 100))
    (i64.add (i64.load $b (i32.const 16)) (i64.load $a (i32.const 16))))

  ;; types that no other part of the module has
  (type $s (struct (field (mut i32))))
  (func (export "types") (param i32) (result i64)
    (block $null
      (br_on_null $null (struct.new $s (local.get 0)))
      (struct.get $s 0)
      (return (i64.extend_i32_u)))
    (i64.const 1))

  ;; the reference type of a result is numbered after the params, of the
  ;; block's type in a branch and of each function's in a tail call
  (func $branch (param i32) (result (ref null $s))
    (return (struct.new $s (local.get 0)))
    (br 0))
  (func $tail (result (ref null $s))
    (return_call $branch (i32.const 33)))
  (func (export "results") (param i32) (result i64)
    (i64.extend_i32_u (struct.get $s 0 (call $tail))))

  ;; an instance keeps no room for a table without table.grow
  (func (export "grow_table") (param i32) (result i64)
    (i32.add (table.grow $t (ref.null func) (local.get 0)) (table.size $t))
    (table.set $t (i32.const 2) (ref.null func))
    (i64.extend_i32_u))
)
