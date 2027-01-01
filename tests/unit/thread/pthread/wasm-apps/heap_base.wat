;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
(module
  (import "env" "pthread_create"
    (func $pthread_create (param i32 i32 i32 i32) (result i32)))
  (import "env" "pthread_join"
    (func $pthread_join (param i32 i32) (result i32)))
  (memory (export "memory") 2 4 shared)
  (table 1 funcref)
  ;; aux stack info, as clang emits it, so pthread_create can allocate a stack
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 65536))
  (global (export "__stack_pointer") (mut i32) (i32.const 65536))
  (elem (i32.const 0) $routine)

  (func $routine (param i32) (result i32)
    (global.get $heap_base))

  (func (export "heap_base") (result i32)
    (global.get $heap_base))
  ;; with a memory that grows, the heap of the host is at __heap_base
  (func (export "grow") (result i32)
    (memory.grow (i32.const 1)))
  ;; the thread id is stored at 16
  (func (export "spawn") (result i32)
    (call $pthread_create (i32.const 16) (i32.const 0) (i32.const 0)
                          (i32.const 0)))
  ;; what the thread returned, or -1 if the join failed
  (func (export "join") (result i32)
    (if (result i32) (call $pthread_join (i32.load (i32.const 16))
                                         (i32.const 24))
      (then (i32.const -1))
      (else (i32.load (i32.const 24)))))
)
