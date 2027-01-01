;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; the loader ends this memory at __heap_base, aligned to 8 bytes
(module
  (memory 1 4)
  (global (export "__data_end") i32 (i32.const 1024))
  (global $heap_base (export "__heap_base") i32 (i32.const 2044))
  (func (export "heap_base") (result i32) (global.get $heap_base))
)
