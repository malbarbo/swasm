;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
(module
  (import "env" "host" (func $host))
  (memory 1 1)
  ;; a growth that fails
  (func $grow (export "grow") (result i32)
    (memory.grow (i32.const 1)))
  (func (export "grow_after_host") (result i32)
    (call $host)
    (call $grow))
)
