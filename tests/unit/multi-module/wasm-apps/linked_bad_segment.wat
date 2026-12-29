;; Its second segment is out of bounds, after the first one put in the table of
;; linked_first.wat a function that returns 7
(module
  (import "linked_first" "table" (table 4 16 funcref))
  (global $value (mut i32) (i32.const 6))
  (elem (i32.const 1) $seven)
  (elem (i32.const 4) $seven)
  (func $seven (result i32)
    (i32.add (global.get $value) (i32.const 1))))
