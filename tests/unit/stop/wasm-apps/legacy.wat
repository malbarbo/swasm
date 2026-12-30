(module
  ;; The legacy exceptions, whose handlers go back with a br
  (import "env" "started" (func $started))
  (tag $e)
  (func (export "seven") (result i32) (i32.const 7))
  (func (export "catch") (result i32)
    (call $started)
    (loop $l (try (do (throw $e)) (catch $e (br $l))))
    unreachable)
  (func (export "rethrow") (result i32)
    (call $started)
    (loop $l
      (try
        (do (try (do (throw $e)) (catch $e (rethrow 0))))
        (catch_all (br $l))))
    unreachable)
  (func (export "delegate") (result i32)
    (call $started)
    (loop $l
      (try
        (do (try (do (throw $e)) (delegate 0)))
        (catch_all (br $l))))
    unreachable))
