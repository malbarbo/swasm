;; `fill` keeps references to functions until the heap has no room for one. An
;; instance keeps the last reference to a function by the rest of its index by 64,
;; so the ones to functions 0 and 64 are new each time.
(module
  (table 100000 funcref)
  (elem declare func 0 64)
  (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func)
  (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func)
  (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func)
  (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func) (func)
  (func)
  (func (export "fill")
    (local $i i32)
    (loop $again
      (table.set (local.get $i) (ref.func 0))
      (table.set (i32.add (local.get $i) (i32.const 1)) (ref.func 64))
      (local.set $i (i32.add (local.get $i) (i32.const 2)))
      (br $again))))
