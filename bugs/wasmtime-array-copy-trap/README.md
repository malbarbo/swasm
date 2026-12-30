# wasmtime: an `array.copy` from a null traps for the bounds

**Kind:** another trap than that of the specification. The module traps in any case.
**Component:** `wasmtime`, `array.copy`.
**Version:** 48.0.0 and 49.0.7 have it, and 45.0.2 does not. Those between were not tried.
**Reported:** no.
**Found:** by `tests/fuzz/run.py run`.

## Reproduce

```sh
wasmtime wast -W all-proposals=y array_copy_traps.wast
```

The first case copies from a null to a place out of the bounds of an array. The
specification looks at the two references first, and then at the bounds.

| | trap |
|---|---|
| `wasmtime` 48.0.0 and 49.0.7 | out of bounds array access |
| `wasmtime` 45.0.2 | null reference |
| the interpreter of the specification | null array reference |
| swasm, both interpreters | null array reference |

## What this repository does

`allow_order_of_traps`, in `tests/fuzz/fuzz_run.c`, takes the two traps as the same.
