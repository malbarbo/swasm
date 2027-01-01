;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
(module
  (memory 1 4)
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 2048))
  ;; with GC, a global may start with the value of one before it
  (global $copy i32 (global.get $heap_base))
  (func (export "heap_base") (result i32) (global.get $heap_base))
  (func (export "copy") (result i32) (global.get $copy))
  ;; so that the memory keeps its size
  (func (export "grow") (result i32) (memory.grow (i32.const 1)))
)
