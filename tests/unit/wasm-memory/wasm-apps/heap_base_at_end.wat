;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; the module has to grow the memory to use its heap
(module
  (memory 1 4)
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 65536))
  (func (export "heap_base") (result i32) (global.get $heap_base))
  (func (export "grow") (result i32) (memory.grow (i32.const 1)))
)
