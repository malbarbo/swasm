;; What the translation in one traverse relocates, and what makes it go on in
;; two. Every export is (i32) -> i64.
(module
  ;; each label of the br_table is a byte of wasm, and the 21 bytes of a branch
  ;; with a value in the compiled code
  (func (export "wide") (param i32) (result i64)
    (block $out (result i64)
      (block $one (result i64)
        (br_table $one $out
          $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one
          $one $one $one $one $one $one $one $one $one $one
          $out
          (i64.extend_i32_u (i32.mul (local.get 0) (i32.const 3)))
          (local.get 0)))
      (i64.add (i64.const 100))))

  ;; the operand under the block and the local.set is preserved after all the
  ;; others, which the first traverse has not seen yet. The many operands that
  ;; are the local itself take no cells in the frame.
  (func (export "preserve") (param i32) (result i64)
    (local.get 0)
    (block
      (br_if 0 (local.get 0))
      (return (i64.const 5)))
    (local.set 0 (i32.const 40))
    (i32.add (local.get 0))
    (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
    (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
    (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
    drop drop drop drop drop drop drop drop drop drop drop drop drop drop drop
    (i64.extend_i32_u))

  ;; more constants than the table starts with: the same bits as an i32 and as
  ;; an i64, doubles whose low bits are all 0, and repeated ones
  (func (export "consts") (param i32) (result i64)
    (local $s i64)
    (local.set $s (i64.extend_i32_u (local.get 0)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 1))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 2))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 3))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 4))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 5))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 6))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 7))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 1)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 2)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 3)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 4)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 5)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 6)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 7)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 0x100000001)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 0x7000000000000000)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 1))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 2))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 4))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 8))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 16))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 0.5))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.extend_i32_u (i32.const 3))) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.const 3)) (i64.const 1)))
    (local.set $s (i64.rotl (i64.xor (local.get $s) (i64.reinterpret_f64 (f64.const 4))) (i64.const 1)))
    (local.get $s))

  ;; backward and forward branches, in code that is relocated
  (func (export "loop") (param i32) (result i64)
    (local $s i64)
    (block $done
      (loop $next
        (br_if $done (i32.eqz (local.get 0)))
        (if (i32.and (local.get 0) (i32.const 1))
          (then (local.set $s (i64.add (local.get $s) (i64.const 10))))
          (else (local.set $s (i64.add (local.get $s) (i64.const 1)))))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (br $next)))
    (local.get $s))

  ;; the bounds and the targets of the EH tables are relocated too
  (tag $t (param i64))
  (func (export "catch") (param i32) (result i64)
    (block $h (result i64)
      (try_table (catch $t $h)
        (if (local.get 0)
          (then (throw $t (i64.extend_i32_u (local.get 0))))))
      (return (i64.const 1)))
    (i64.add (i64.const 20)))

  ;; more try_tables and clauses than the EH tables start with, so they move
  ;; while clauses wait for the end of their blocks: $h gets one from each
  ;; try_table, and the loop's is behind it
  (tag $a) (tag $b) (tag $c) (tag $d) (tag $e)
  (func (export "catches") (param i32) (result i64)
    (local $turn i64)
    (block $h (result i64)
      (block $all
        (loop $again
          (block $in_b
            (try_table (catch $t $h) (catch $a $again)
              (try_table (catch $t $h) (catch $b $in_b)
                (try_table (catch $t $h) (catch $c $all)
                  (try_table (catch $t $h) (catch $d $in_b)
                    (try_table (catch $t $h) (catch $e $all)
                      (local.set $turn (i64.add (local.get $turn) (i64.const 1)))
                      (block $0 (block $1 (block $2 (block $3 (block $4
                        (br_table $0 $1 $2 $3 $4
                          (i32.add (local.get 0)
                            (i32.wrap_i64 (local.get $turn)))))
                        (throw $t (i64.const 500)))
                        (throw $a))
                        (throw $b))
                        (throw $c))
                      (throw $t (local.get $turn))))))))
          (return (i64.add (local.get $turn) (i64.const 1000)))))
      (return (i64.add (local.get $turn) (i64.const 2000))))
    (i64.add (i64.const 20)))
)
