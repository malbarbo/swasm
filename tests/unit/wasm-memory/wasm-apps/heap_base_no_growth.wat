;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; the code never grows the memory, and may use all of it
(module
  (memory 1 4)
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 2044))
  (func (export "heap_base") (result i32) (global.get $heap_base))
  (func (export "last_word") (result i32)
    (i32.store (i32.const 65532) (i32.const 42))
    (i32.load (i32.const 65532)))
)
