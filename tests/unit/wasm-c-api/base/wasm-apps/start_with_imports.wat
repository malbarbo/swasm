;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; an import of each kind that the host gives as an object of the C API, and a
;; start function that lets the host delete them
(module
  (import "env" "f" (func $f))
  (import "env" "memory" (memory 1))
  (import "env" "table" (table 1 funcref))
  (import "env" "p" (func $p))
  (func $start (call $f))
  (func (export "call") (call $f))
  (start $start))
