;; SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
;; A type in each place where a module has one
(module
  (type $pair (sub (struct (field i32) (field (mut i64)))))
  (type $bytes (array (mut i8)))
  (type $f (func (param i32) (result (ref null $pair))))
  (type (sub final $pair (struct (field i32) (field (mut i64)))))
  (import "m" "table" (table 1 funcref))
  (import "m" "global" (global (ref null $pair)))
  (table 1 (ref null $pair))
  (global (mut f64) (f64.const 0))
  (global (ref null $bytes) (ref.null $bytes))
  (func (type $f) (local i64 (ref null $bytes))
    (ref.null $pair)))
