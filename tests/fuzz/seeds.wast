;; Modules to start from, for what no module of the suites reaches in the loader

;; Imports of each kind, that the functions use
(module
  (type $f (func (param i32) (result i32)))
  (type $a (array (mut i8)))
  (import "env" "f" (func $f (type $f)))
  (import "env" "t" (table $t 1 10 funcref))
  (import "env" "g" (global $g i32))
  (import "env" "m" (memory 1 2))
  (import "env" "e" (tag $e (param i32 i64)))
  (import "env" "n" (tag $n))
  (elem declare func $f)
  (func (export "ref") (result (ref $f)) (ref.func $f))
  (func (export "grow") (result i32) (table.grow $t (ref.func $f) (i32.const 1)))
  (func (export "throw") (throw $e (global.get $g) (i64.const 2)))
  (func (export "catch") (result i32 i64)
    (block $h (result i32 i64)
      (block $r (result i32 i64 exnref)
        (try_table (catch $e $h) (catch_ref $e $r)
          (throw $n))
        (unreachable))
      (throw_ref))))

;; The same in the legacy exceptions
(module
  (import "env" "e" (tag $e (param i32)))
  (import "env" "n" (tag $n))
  (func $f (throw $e (i32.const 1)))
  (func (export "catch") (result i32)
    try $outer (result i32)
      try $l
        call $f
      catch $n
        rethrow $l
      catch_all
        throw $n
      end
      try
        call $f
      delegate $outer
      i32.const 0
    catch $e
    catch_all
      i32.const 2
    end))

;; A program of WASI from C, whose memory does not grow
(module
  (import "wasi_snapshot_preview1" "fd_write"
    (func $write (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
  (memory (export "memory") 2)
  (global $__stack_pointer (mut i32) (i32.const 66576))
  (global (export "__data_end") i32 (i32.const 1032))
  (global (export "__heap_base") i32 (i32.const 66576))
  (data (i32.const 1024) "hello\n")
  (func $__wasm_call_ctors)
  (func (export "_start")
    (local $l i32)
    (global.set $__stack_pointer
      (local.tee $l (i32.sub (global.get $__stack_pointer) (i32.const 16))))
    (call $__wasm_call_ctors)
    (i32.store (local.get $l) (i32.const 1024))
    (call $exit (call $write (i32.const 1) (local.get $l) (i32.const 1)
      (i32.add (local.get $l) (i32.const 8))))
    (global.set $__stack_pointer (i32.add (local.get $l) (i32.const 16)))))

;; A library of WASI, with the memory and what the linker gives imported
(module
  (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
  (import "env" "memory" (memory 2))
  (import "env" "__heap_base" (global $heap i32))
  (import "env" "__data_end" (global $data i32))
  (export "memory" (memory 0))
  (export "__heap_base" (global $heap))
  (export "__data_end" (global $data))
  (func (export "_initialize")))

(module
  (import "env" "memory" (memory 2))
  (global $__stack_pointer (mut i32) (i32.const 66576))
  (global (export "__data_end") i32 (i32.const 1032))
  (global (export "__heap_base") i32 (i32.const 66576))
  (func (export "f") (result i32)
    (global.set $__stack_pointer
      (i32.sub (global.get $__stack_pointer) (i32.const 16)))
    (global.get $__stack_pointer)))

;; Constant expressions with an operand that is not a constant
(module
  (type $s (struct (field i32) (field (ref null i31)) (field i64)))
  (type $a (array (ref null $s)))
  (import "env" "g" (global $g i32))
  (global $h i31ref (ref.i31 (global.get $g)))
  (global i31ref (ref.i31 (i32.add (global.get $g) (i32.const 1))))
  (global $s (ref $s) (struct.new $s (i32.mul (global.get $g) (i32.const 3))
    (ref.i31 (i32.sub (global.get $g) (i32.const 1)))
    (i64.add (i64.const 1) (i64.const 2))))
  (global (ref $a) (array.new $a (global.get $s) (i32.const 3)))
  (global (ref $a) (array.new_fixed $a 2 (global.get $s) (ref.null $s)))
  (global externref (extern.convert_any (global.get $h)))
  (table 1 i31ref (ref.i31 (global.get $g))))

;; The pairs of instructions that the fast interpreter makes one of
(module
  (type $a (array (mut i32)))
  (func (export "shift") (param $x i32) (param $y i32) (result i32)
    (i32.add
      (i32.and (i32.shr_u (local.get $x) (i32.const 5)) (local.get $y))
      (i32.add
        (i32.and (local.get $y) (i32.shr_u (local.get $x) (local.get $y)))
        (i32.and (i32.shr_u (local.get $x) (i32.const 3)) (i32.const 255)))))
  (func (export "bound") (param $a (ref $a)) (param $i i32) (result i32)
    (if (result i32)
      (i32.lt_u (local.get $i) (array.len (local.get $a)))
      (then (array.get $a (local.get $a) (local.get $i)))
      (else (i32.const 0))))
  (func (export "sum") (param $a (ref $a)) (result i32)
    (local $i i32) (local $s i32)
    (loop $l
      (if (i32.lt_u (local.get $i) (array.len (local.get $a)))
        (then
          (local.set $s (i32.add (local.get $s)
            (array.get $a (local.get $a) (local.get $i))))
          (local.set $i (i32.add (local.get $i) (i32.const 1)))
          (br $l))))
    (local.get $s))
  (func (export "table") (param i32 i64 f64) (result i64 f64 i64 f64)
    (block $a (result i64 f64 i64 f64)
      (block $b (result i64 f64 i64 f64)
        (br_table $a $b $a
          (local.get 1) (local.get 2) (local.get 1) (local.get 2)
          (local.get 0)))
      (br $a))))
