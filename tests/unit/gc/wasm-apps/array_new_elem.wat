;; array.new_elem builds an array out of an element segment's items, and an
;; item is any constant expression of reference type -- not just a function
;; index. The segment is spent the same way a data segment is, so a dropped
;; one has nothing left to read.
(module
  (type $s (sub (struct (field i32))))
  (type $a (array (mut (ref null $s))))
  (type $af (array (mut funcref)))
  (type $ft (func (result i32)))

  (func $f (result i32) (i32.const 99))

  (elem $e (ref null $s)
    (struct.new $s (i32.const 42))
    (ref.null $s)
    (struct.new $s (i32.const 7)))
  (elem $ef func $f)

  ;; a struct built by the segment's own constant expression
  (func (export "elem0") (result i32)
    (struct.get $s 0
      (array.get $a (array.new_elem $a $e (i32.const 0) (i32.const 3))
                    (i32.const 0))))

  ;; a null item stays null
  (func (export "elem1_is_null") (result i32)
    (ref.is_null
      (array.get $a (array.new_elem $a $e (i32.const 0) (i32.const 3))
                    (i32.const 1))))

  ;; reading from a non-zero offset into the segment
  (func (export "offset") (result i32)
    (struct.get $s 0
      (array.get $a (array.new_elem $a $e (i32.const 2) (i32.const 1))
                    (i32.const 0))))

  ;; the MVP shape of a segment, a list of function indexes
  (func (export "funcref_elem") (result i32)
    (call_ref $ft
      (ref.cast (ref $ft)
        (array.get $af (array.new_elem $af $ef (i32.const 0) (i32.const 1))
                       (i32.const 0)))))

  ;; zero length at the very end of the segment is in range
  (func (export "zero_len") (result i32)
    (array.len (array.new_elem $a $e (i32.const 3) (i32.const 0))))

  ;; past the end of the segment is not
  (func (export "oob") (result i32)
    (array.len (array.new_elem $a $e (i32.const 1) (i32.const 3))))

  ;; and a dropped segment has nothing left to offer
  (func (export "dropped") (result i32)
    (elem.drop $e)
    (array.len (array.new_elem $a $e (i32.const 0) (i32.const 1))))

  ;; which is enough for zero items
  (func (export "zero_len_dropped") (result i32)
    (elem.drop $e)
    (array.len (array.new_elem $a $e (i32.const 0) (i32.const 0))))
)
