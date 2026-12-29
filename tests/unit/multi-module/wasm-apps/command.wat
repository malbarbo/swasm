;; A command, though it imports nothing from WASI
(module
  (func (export "_start"))
  (func (export "f")))
