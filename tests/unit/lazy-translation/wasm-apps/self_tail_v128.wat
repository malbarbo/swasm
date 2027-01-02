;; A tail call of a function to itself with parameters of one, two and four
;; cells, where those of each kind change places. Every export is (i32) -> i64.
(module
  (func $f (param $n i32) (param $a v128) (param $x i64) (param $b v128)
           (param $c v128) (param $y i64) (param $d v128) (result v128)
    (local $l v128)
    (if (i32.eqz (local.get $n))
      (then (return
        (i64x2.add
          (i64x2.add (i64x2.mul (local.get $a) (i64x2.splat (i64.const 1000)))
                     (i64x2.mul (local.get $b) (i64x2.splat (i64.const 100))))
          (i64x2.add
            (i64x2.add (i64x2.mul (local.get $c) (i64x2.splat (i64.const 10)))
                       (local.get $d))
            (i64x2.splat
              (i64.add (i64.mul (local.get $x) (i64.const 100000))
                       (i64.mul (local.get $y) (i64.const 10000)))))))))
    (local.set $l (i64x2.add (local.get $l) (v128.const i64x2 1 4)))
    (return_call $f (i32.sub (local.get $n) (i32.const 1))
      (local.get $b) (local.get $y) (local.get $c) (local.get $a)
      (local.get $x) (local.get $l)))
  (func $start (param $n i32) (result v128)
    (call $f (local.get $n) (v128.const i64x2 1 5) (i64.const 4)
      (v128.const i64x2 2 6) (v128.const i64x2 3 7) (i64.const 5)
      (v128.const i64x2 9 9)))
  (func (export "low") (param i32) (result i64)
    (i64x2.extract_lane 0 (call $start (local.get 0))))
  (func (export "high") (param i32) (result i64)
    (i64x2.extract_lane 1 (call $start (local.get 0)))))
