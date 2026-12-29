;; Its data segment is out of bounds, but its elements are laid before the data,
;; so its function gets to the table of linked_first.wat
(module
  (import "linked_first" "table" (table 4 16 funcref))
  (memory 1)
  (elem (i32.const 1) $seven)
  (data (i32.const 65536) "x")
  (func $seven (result i32) (i32.const 7)))
