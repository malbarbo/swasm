# swasm

swasm is derived from [WAMR](https://github.com/bytecodealliance/wasm-micro-runtime),
the WebAssembly Micro Runtime of the Bytecode Alliance, at the commit
`198b8691` of its `main`. It is an independent project: it does not follow WAMR,
and the authors of WAMR do not answer for it.

It is a WebAssembly interpreter to embed in a Rust program, for languages that
compile to WebAssembly with garbage collection. It runs GC, exceptions, tail
calls and WASI preview 1, on Linux, macOS and Windows (x86_64, with `clang-cl`). The
interpreter also has multiple memories and SIMD, which the crate does not turn on.

A `Program` is one module that runs to its end. A `Session` runs modules one after
the other, each linked to what the ones before it export, as a REPL needs:

```rust
use swasm::{Error, HostFunction, Options, Program};

let print = HostFunction::new("host", "print", |_, (): &mut (), (n,): (i32,)| {
    println!("{n}");
    Ok(())
});
let options = Options::inherit_stdio()?;
let program = Program::new(std::fs::read("a.wasm")?, (), options, vec![print])?;
match program.run().0 {
    Ok(()) => {}
    Err(Error::Exit(code)) => std::process::exit(code),
    Err(error) => eprintln!("{error}"),
}
```

- `src/` is the crate, and `build.rs` compiles the interpreter with a C compiler.
- `c/` is the interpreter, in C.
- `tests/` has the unit tests, the harness that runs the suites of the
  WebAssembly specification, and the programs of real compilers.

There is no command line: `tests/runner` is a program for the tests only.

## Tests

The tools come from `flake.nix`:

    nix develop
    tests/check.py

`cargo test` runs only those of the crate.

## Licence

Apache-2.0 with the LLVM exception, but for the parts that `ATTRIBUTIONS.md`
lists, which are under BSD-2-Clause, CC0-1.0 and, only in the tests, MPL-2.0. A
program that contains swasm has to show the notices of that file.
