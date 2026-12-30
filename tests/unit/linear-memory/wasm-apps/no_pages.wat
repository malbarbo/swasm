;; The bulk instructions on a memory without pages, which get the length.
(module
  (memory 0)
  (data $d "a")
  (func (export "fill") (param $length i32)
    (memory.fill (i32.const 0) (i32.const 1) (local.get $length)))
  (func (export "copy") (param $length i32)
    (memory.copy (i32.const 0) (i32.const 0) (local.get $length)))
  (func (export "init") (param $length i32)
    (memory.init $d (i32.const 0) (i32.const 0) (local.get $length))))
