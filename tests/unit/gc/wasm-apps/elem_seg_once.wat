;; An element segment's items are constant expressions, and instantiation
;; evaluates each of them exactly once: every later read of the segment hands
;; back the same reference. A segment is also spent -- active or declarative at
;; instantiation, passive at elem.drop -- and reads as empty from then on.
(module
  (type $arr (array (mut i32)))
  (type $earr (array (mut arrayref)))
  (type $holder (array (mut (ref null $arr))))

  (table $t 4 arrayref)
  (table $ft 4 funcref)

  (func $f (result i32) (i32.const 7))

  (elem $act (table $t) (i32.const 0) arrayref
    (item (array.new_default $earr (i32.const 1))))
  (elem $dec declare func $f)
  (elem $pas (ref $arr) (item (array.new $arr (i32.const 12345) (i32.const 4))))
  (elem $pas2 arrayref
    (item (array.new_default $earr (i32.const 1)))
    (item (ref.null array)))

  (func $churn (param $n i32)
    (local $i i32)
    (loop $l
      (drop (array.new_default $arr (i32.const 64)))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $l (i32.lt_u (local.get $i) (local.get $n)))))

  ;; two array.new_elem reads of the same item give the same object
  (func (export "new_elem_same") (result i32)
    (ref.eq
      (array.get $earr (array.new_elem $earr $pas2 (i32.const 0) (i32.const 1)) (i32.const 0))
      (array.get $earr (array.new_elem $earr $pas2 (i32.const 0) (i32.const 1)) (i32.const 0))))

  ;; so do two table.init reads
  (func (export "table_init_same") (result i32)
    (table.init $t $pas2 (i32.const 1) (i32.const 0) (i32.const 1))
    (table.init $t $pas2 (i32.const 2) (i32.const 0) (i32.const 1))
    (ref.eq (table.get $t (i32.const 1)) (table.get $t (i32.const 2))))

  ;; and so does array.init_elem
  (func (export "init_elem_same") (result i32)
    (local $a (ref null $earr))
    (local.set $a (array.new_default $earr (i32.const 2)))
    (array.init_elem $earr $pas2 (local.get $a) (i32.const 0) (i32.const 0) (i32.const 1))
    (array.init_elem $earr $pas2 (local.get $a) (i32.const 1) (i32.const 0) (i32.const 1))
    (ref.eq (array.get $earr (local.get $a) (i32.const 0))
            (array.get $earr (local.get $a) (i32.const 1))))

  ;; a null item stays null
  (func (export "null_item") (result i32)
    (ref.is_null
      (array.get $earr (array.new_elem $earr $pas2 (i32.const 1) (i32.const 1)) (i32.const 0))))

  ;; the segment is the object's only owner: it has to survive a collection
  (func (export "survives_gc") (result i32)
    (call $churn (i32.const 8000))
    (array.get $arr
      (array.get $holder (array.new_elem $holder $pas (i32.const 0) (i32.const 1)) (i32.const 0))
      (i32.const 2)))

  ;; an active segment was spent at instantiation ...
  (func (export "read_active") (result i32)
    (array.len (array.new_elem $earr $act (i32.const 0) (i32.const 1))))

  ;; ... and so was a declarative one
  (func (export "read_declarative") (result i32)
    (table.init $ft $dec (i32.const 0) (i32.const 0) (i32.const 1))
    (i32.const 0))

  ;; a passive one is spent by elem.drop
  (func (export "read_dropped") (result i32)
    (elem.drop $pas2)
    (array.len (array.new_elem $earr $pas2 (i32.const 0) (i32.const 1))))

  ;; what the active segment laid down is still there
  (func (export "active_landed") (result i32)
    (ref.is_null (table.get $t (i32.const 0))))
)
