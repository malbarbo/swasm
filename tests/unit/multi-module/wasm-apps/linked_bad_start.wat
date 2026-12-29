;; Its start function traps the first time that it runs next to linked_first.wat,
;; after it changed a global, and a segment put in the table of linked_first.wat a
;; function that returns 7 then
(module
  (import "linked_first" "next" (func $next (result i32)))
  (import "linked_first" "table" (table 4 16 funcref))
  (global $value (mut i32) (i32.const 5))
  (elem (i32.const 1) $seven)
  (func $seven (export "seven") (result i32)
    (i32.add (global.get $value) (i32.const 1)))
  (func $start
    (global.set $value (i32.const 6))
    (if (i32.eq (call $next) (i32.const 1)) (then (unreachable))))
  (start $start))
