;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
(module
  (memory 1 4)
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 2048))
  (global $next i32 (i32.const 7))
  (func (export "heap_base") (result i32) (global.get $heap_base))
  (func (export "next") (result i32) (global.get $next))
  ;; so that the memory keeps its size
  (func (export "grow") (result i32) (memory.grow (i32.const 1)))
)
