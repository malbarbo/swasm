(module
  (import "env" "pthread_create"
    (func $pthread_create (param i32 i32 i32 i32) (result i32)))
  (import "env" "pthread_join"
    (func $pthread_join (param i32 i32) (result i32)))
  (import "env" "pthread_detach"
    (func $pthread_detach (param i32) (result i32)))
  (import "env" "pthread_cancel"
    (func $pthread_cancel (param i32) (result i32)))
  (memory (export "memory") 2 2 shared)
  (table 1 funcref)
  ;; aux stack info, as clang emits it, so pthread_create can allocate a stack
  (global (export "__data_end") i32 (i32.const 1024))
  (global (export "__heap_base") i32 (i32.const 65536))
  (global (export "__stack_pointer") (mut i32) (i32.const 65536))
  (elem (i32.const 0) $routine)

  ;; runs until the word at 20 is set, then sets the one at 28
  (func $routine (param i32) (result i32)
    (loop $wait
      (br_if $wait (i32.eqz (i32.load (i32.const 20)))))
    (i32.store (i32.const 28) (i32.const 1))
    (i32.add (local.get 0) (i32.const 1)))

  ;; the thread id is stored at 16
  (func (export "spawn") (param $arg i32) (result i32)
    (call $pthread_create (i32.const 16) (i32.const 0) (i32.const 0)
                          (local.get $arg)))
  ;; what the thread returned, or -1 if the join failed
  (func (export "join") (result i32)
    (if (result i32) (call $pthread_join (i32.load (i32.const 16))
                                         (i32.const 24))
      (then (i32.const -1))
      (else (i32.load (i32.const 24)))))
  (func (export "detach") (result i32)
    (call $pthread_detach (i32.load (i32.const 16))))
  (func (export "cancel") (result i32)
    (call $pthread_cancel (i32.load (i32.const 16))))
  ;; what a thread of the host calls
  (func (export "flag") (result i32)
    (i32.load (i32.const 28)))
)
