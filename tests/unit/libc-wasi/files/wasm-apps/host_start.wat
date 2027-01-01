;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

;; A command that only calls the host
(module
  (import "env" "host" (func $host))
  (memory (export "memory") 1 1)
  (func (export "_start") (call $host)))
