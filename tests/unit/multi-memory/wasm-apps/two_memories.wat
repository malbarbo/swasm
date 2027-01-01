;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; The growths fail
(module
  (memory $first 1 1)
  (memory $second 2 2)
  (func (export "grow_first") (result i32)
    (memory.grow $first (i32.const 1)))
  (func (export "grow_second") (result i32)
    (memory.grow $second (i32.const 1)))
)
