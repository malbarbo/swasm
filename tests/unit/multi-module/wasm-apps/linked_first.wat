;; The first of the instances that linked_tests.h links
(module
  (type $f (func (result i32)))
  (global $counter (export "counter") (mut i32) (i32.const 0))
  (global (export "const") i32 (i32.const 5))
  (table $table (export "table") 4 16 funcref)
  (memory (export "memory") 1 2)
  (elem (i32.const 0) $next)
  (func $next (export "next") (result i32)
    (global.set $counter (i32.add (global.get $counter) (i32.const 1)))
    (global.get $counter))
  (func (export "call1") (result i32) (call_indirect (type $f) (i32.const 1)))
  (func (export "call2") (result i32) (call_indirect (type $f) (i32.const 2)))
  (func (export "load") (result i32) (i32.load8_u (i32.const 65536))))
