;; The module linked_third.wat imports: the runtime makes its instance, which
;; puts a function in the table of linked_first.wat
(module
  (type $f (func (result i32)))
  (import "linked_first" "table" (table 4 16 funcref))
  (global $value (mut i32) (i32.const 5))
  (elem (i32.const 2) $next)
  (func $next (export "next") (type $f)
    (global.set $value (i32.add (global.get $value) (i32.const 1)))
    (global.get $value)))
