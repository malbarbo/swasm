;; What the start function is sure to call, which the load translates, and what
;; it may not call. Memory $b is the hot one of $hot and of $wide.
(module
  (memory $a 1)
  (memory $b 1)
  (global $g (mut i64) (i64.const 0))
  (func $add (param i64)
    (global.set $g (i64.add (global.get $g) (local.get 0))))

  ;; 1: before the start function, which calls it last
  (func $hot
    (i32.store $a (i32.const 0) (i32.const 1))
    (i32.store $b (i32.const 0) (i32.const 2))
    (i32.store $b (i32.const 4) (i32.const 3))
    (call $add (i64.extend_i32_u (i32.add (i32.load $b (i32.const 0))
                                          (i32.load $a (i32.const 0)))))
    ;; a function that is in the list already
    (br_if 0 (i32.const 1))
    (call $start))

  ;; 2
  (func $start
    (call $outer)
    (block (br_if 0 (i32.const 1)) (call $in_block))
    (call $wide)
    (call $hot)
    (return)
    (call $dead))
  (start $start)

  (func $outer (call $inner) (call $inner))
  (func $inner (call $add (i64.const 100)))
  (func $in_block (call $add (i64.const 1000)))
  (func $dead (call $add (i64.const 10000)))

  ;; 7: its code doesn't fit the buffer of the only traverse, which goes on as
  ;; the first of two
  (func $wide (local i32)
    (local.set 0 (i32.load $a (i32.const 8)))
    (i32.store $a (i32.const 8) (i32.const 10))
    (drop (block $one (result i32)
      (br_table
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one $one
        (i32.const 5) (i32.const 0))))
    (i32.store $b (i32.const 8) (i32.const 20))
    (i32.store $b (i32.const 12) (i32.const 30))
    (i32.store $b (i32.const 16) (i32.load $b (i32.const 12)))
    (call $add (i64.extend_i32_u (i32.add (i32.load $b (i32.const 16))
                                          (i32.load $a (i32.const 8))))))

  (func (export "get") (param i32) (result i64) (global.get $g)))
