;; Tail calls that pass parameters. $loop's arguments are its own parameters
;; in another order, so none can be written before all are read. $small's
;; frame is smaller than the constants of $consts, so the parameters of
;; $consts go past the end of the frame they are read from.
(module
  (func (export "loop") (param i32) (result i64)
    (return_call $loop (local.get 0) (i64.const 1) (ref.i31 (i32.const 5))
                       (i64.const 100) (ref.null i31)))
  (func $loop (param $n i32) (param $a i64) (param $r i31ref) (param $b i64)
              (param $s i31ref) (result i64)
    (if (i32.eqz (local.get $n))
      (then
        (return
          (i64.add
            (i64.sub (local.get $a) (local.get $b))
            (i64.extend_i32_u (ref.is_null (local.get $r)))))))
    (return_call $loop (i32.sub (local.get $n) (i32.const 1))
                       (local.get $b) (local.get $s)
                       (local.get $a) (local.get $r)))

  (func $small (export "small") (param i32) (result i64)
    (return_call $consts (local.get 0) (local.get 0) (local.get 0)))
  (func $consts (param i32 i32 i32) (result i64)
    (local i64)
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x1000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x10000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x100000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x1000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x10000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x100000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x1000000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x10000000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x100000000000)))
    (local.set 3 (i64.xor (local.get 3) (i64.const 0x1000000000000)))
    (i64.add
      (local.get 3)
      (i64.extend_i32_u
        (i32.add (i32.mul (local.get 0) (i32.const 100))
                 (i32.add (i32.mul (local.get 1) (i32.const 10))
                          (local.get 2)))))))
