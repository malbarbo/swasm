(module
  ;; Code that only a stop ends. Each export has a way back, or calls, of its own.
  (type $s (struct))
  (type $int (func (param i32) (result i32)))
  (type $none (func (result i32)))
  (import "env" "started" (func $started))
  (import "env" "nested" (func $nested (param i32) (result i32)))
  (import "other" "br" (func $other_br (result i32)))
  (import "other" "leaf" (func $leaf (result i32)))
  (import "other" "back" (func $back (result i32)))
  (import "other" "table" (table $shared 1 funcref))
  (tag $e)
  (table $own funcref (elem $fib_indirect $tail_indirect))
  (elem (table $shared) (i32.const 0) func $to_other)
  (elem declare func $fib_ref $tail_ref)
  (func $throws (throw $e))
  (func $fib (type $int) (param i32) (result i32)
    (if (result i32) (i32.lt_u (local.get 0) (i32.const 2))
      (then (i32.const 1))
      (else (i32.add
        (call $fib (i32.sub (local.get 0) (i32.const 1)))
        (call $fib (i32.sub (local.get 0) (i32.const 2)))))))
  (func $fib_indirect (type $int) (param i32) (result i32)
    (if (result i32) (i32.lt_u (local.get 0) (i32.const 2))
      (then (i32.const 1))
      (else (i32.add
        (call_indirect $own (type $int) (i32.sub (local.get 0) (i32.const 1)) (i32.const 0))
        (call_indirect $own (type $int) (i32.sub (local.get 0) (i32.const 2)) (i32.const 0))))))
  (func $fib_ref (type $int) (param i32) (result i32)
    (if (result i32) (i32.lt_u (local.get 0) (i32.const 2))
      (then (i32.const 1))
      (else (i32.add
        (call_ref $int (i32.sub (local.get 0) (i32.const 1)) (ref.func $fib_ref))
        (call_ref $int (i32.sub (local.get 0) (i32.const 2)) (ref.func $fib_ref))))))
  (func $tail (result i32) (return_call $tail))
  (func $tail_indirect (type $none)
    (return_call_indirect $own (type $none) (i32.const 1)))
  (func $tail_ref (type $none) (return_call_ref $none (ref.func $tail_ref)))
  (func $to_other (type $none) (return_call $back))
  ;; What the host calls
  (func (export "spin") (result i32) (call $started) (loop $l (br $l)) unreachable)
  (func (export "throws") (result i32) (throw $e))
  (func (export "seven") (result i32) (i32.const 7))
  ;; A br to a loop: with no value, with one of 32 and of 64 bits, and with two
  (func (export "br") (result i32)
    (call $started)
    (loop $l (br $l))
    unreachable)
  (func (export "br_i32") (result i32)
    (call $started)
    (i32.const 1)
    (loop $l (param i32) (i32.add (i32.const 1)) (br $l))
    unreachable)
  (func (export "br_i64") (result i32)
    (call $started)
    (i64.const 1)
    (loop $l (param i64) (i64.add (i64.const 1)) (br $l))
    unreachable)
  (func (export "br_two") (result i32)
    (call $started)
    (i64.const 1) (i32.const 1)
    (loop $l (param i64 i32) (br $l))
    unreachable)
  ;; A br_if: alone, joined with a comparison, and with a value
  (func (export "br_if") (result i32)
    (call $started)
    (loop $l (br_if $l (i32.const 1)))
    (i32.const 3))
  (func (export "br_if_eqz") (result i32) (local $i i32)
    (call $started)
    (loop $l (br_if $l (i32.eqz (local.get $i))))
    (i32.const 3))
  (func (export "br_if_i32") (result i32) (local $i i32)
    (call $started)
    (loop $l (br_if $l (i32.lt_u (local.get $i) (i32.const 9))))
    (i32.const 3))
  (func (export "br_if_i64") (result i32) (local $i i64)
    (call $started)
    (loop $l (br_if $l (i64.lt_u (local.get $i) (i64.const 9))))
    (i32.const 3))
  (func (export "br_if_and") (result i32) (local $i i32)
    (call $started)
    (loop $l (br_if $l (i32.eqz (i32.and (local.get $i) (i32.const 4)))))
    (i32.const 3))
  (func (export "br_if_value") (result i32)
    (call $started)
    (i32.const 1)
    (loop $l (param i32) (result i32) (br_if $l (i32.const 1))))
  (func (export "br_if_value_i32") (result i32) (local $i i32)
    (call $started)
    (i32.const 1)
    (loop $l (param i32) (result i32) (br_if $l (i32.lt_u (local.get $i) (i32.const 9)))))
  (func (export "br_if_ref_test") (result i32)
    (call $started)
    (loop $l (br_if $l (ref.test (ref $s) (struct.new $s))))
    (i32.const 3))
  ;; A br_table, also with a depth over 255
  (func (export "br_table") (result i32)
    (call $started)
    (loop $l (br_table $l $l (i32.const 0)))
    unreachable)
  (func (export "br_table_deep") (result i32)
    (call $started)
    loop $l
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      block block block block block block block block block block block block block block block block
      i32.const 0
      br_table $l $l
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
      end end end end end end end end end end end end end end end end
    end
    unreachable)
  ;; The branches of the references
  (func (export "br_on_null") (result i32)
    (call $started)
    (loop $l (drop (br_on_null $l (ref.null any))))
    unreachable)
  (func (export "br_on_non_null") (result i32)
    (call $started)
    (ref.i31 (i32.const 1))
    (loop $l (param (ref i31)) (br_on_non_null $l))
    unreachable)
  (func (export "br_on_cast_abstract") (result i32)
    (call $started)
    (ref.i31 (i32.const 1))
    (loop $l (param anyref) (br_on_cast $l anyref (ref i31)) (drop))
    unreachable)
  (func (export "br_on_cast_struct") (result i32)
    (call $started)
    (struct.new $s)
    (loop $l (param anyref) (br_on_cast $l anyref (ref $s)) (drop))
    unreachable)
  (func (export "br_on_cast_fail_abstract") (result i32)
    (call $started)
    (ref.i31 (i32.const 1))
    (loop $l (param anyref) (br_on_cast_fail $l anyref (ref struct)) (drop))
    unreachable)
  (func (export "br_on_cast_fail_struct") (result i32)
    (call $started)
    (ref.i31 (i32.const 1))
    (loop $l (param anyref) (br_on_cast_fail $l anyref (ref $s)) (drop))
    unreachable)
  ;; A catch that is the loop
  (func (export "throw") (result i32)
    (call $started)
    (loop $l (try_table (catch $e $l) (throw $e)))
    unreachable)
  (func (export "throw_ref") (result i32) (local $x exnref)
    (call $started)
    (local.set $x
      (block $h (result exnref) (try_table (catch_all_ref $h) (throw $e)) unreachable))
    (loop $l (try_table (catch_all $l) (throw_ref (local.get $x))))
    unreachable)
  (func (export "throw_of_callee") (result i32)
    (call $started)
    (loop $l (try_table (catch_all $l) (call $throws)))
    unreachable)
  (func (export "throw_under_host") (result i32)
    (call $started)
    (loop $l (try_table (catch_all $l) (drop (call $nested (i32.const 1)))))
    unreachable)
  ;; Calls with no loop
  (func (export "call") (result i32)
    (call $started)
    (call $fib (i32.const 70)))
  (func (export "call_indirect") (result i32)
    (call $started)
    (call $fib_indirect (i32.const 70)))
  (func (export "call_ref") (result i32)
    (call $started)
    (call $fib_ref (i32.const 70)))
  (func (export "return_call") (result i32)
    (call $started)
    (call $tail))
  (func (export "return_call_indirect") (result i32)
    (call $started)
    (call $tail_indirect))
  (func (export "return_call_ref") (result i32)
    (call $started)
    (call $tail_ref))
  ;; In and between two instances
  (func (export "other_br") (result i32)
    (call $started)
    (i32.add (call $other_br) (i32.const 3)))
  (func (export "other_calls") (result i32)
    (call $started)
    (loop $l (drop (call $leaf)) (br $l))
    unreachable)
  (func (export "other_return_call") (result i32)
    (call $started)
    (call $to_other))
  ;; Under a function of the host
  (func (export "under_host") (result i32)
    (call $started)
    (i32.add (call $nested (i32.const 0)) (i32.const 5)))
)
