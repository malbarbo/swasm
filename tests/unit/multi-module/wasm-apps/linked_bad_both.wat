;; Neither its elements nor its data fit: the elements come first
(module
  (import "linked_first" "table" (table 4 16 funcref))
  (memory 1)
  (elem (i32.const 16) $seven)
  (data (i32.const 65536) "x")
  (func $seven (result i32) (i32.const 7)))
