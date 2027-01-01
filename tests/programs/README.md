# Workloads of three WasmGC compilers

The same kinds of program (a parser, a word count, a sort, a numeric loop,
calls) in Java, Gleam and Python, compiled by jwonder, by the WebAssembly
backend of Gleam and by spython. An optimization of the interpreter should
help more than one of the three, and none should lose.

- `java.none` is the startup of a Java program, which the other Java times
  include.
- Gleam loops with `return_call` and has `Int` in 64 bits.
- Python has `int` in an `i31ref` or a box when the type is not exact, so it
  tests types often.

The runner (`tests/runner`) needs `SWASM_BUILD_GC=1`,
`SWASM_BUILD_EXCE_HANDLING=1`, `SWASM_BUILD_MULTI_MEMORY=1` and
`SWASM_BUILD_TAIL_CALL=1`.

    GLEAM=... SPYTHON=... ./run.py build /tmp/workloads
    ./run.py measure --cpus 0-7 /tmp/workloads before/runner after/runner

`JWONDER`, `GLEAM`, `GLEAM_STDLIB` and `SPYTHON` say where the compilers are.
`measure` checks what each program prints, and gives the least instructions
and milliseconds of its runs, all in user mode, with the cycles. `--cpus` pins
the runs, one at a time on each CPU of the list. On a CPU with two kinds of
core, give it CPUs of one kind.

The cycles depend on where the data is: a value that crosses the end of a page
makes a program slower with the same instructions. `--starts N` runs each
program with the wasm stack at N places of a page, and `measure` gives the
median of the places, and how much slower the worst one is and its place. A
place counts its least cycles of `--runs`. `stack_start.c`, a library for
`LD_PRELOAD`, moves the stack, so any build of the runner can be measured. Where
the code is also changes the time: compare more than one pair of builds, such as
the default ones, those with `-falign-functions=64` and with
`-falign-labels=32`, before you trust a difference under 5%.

## The test programs of the three projects

`accept.py` runs the tests of the three compilers in both interpreters, and
compares what each program prints and its exit code with a reference:

- jwonder: the fixtures in `All.wasm` and what V8 printed, which jwonder's own
  tests leave in `target/e2e`;
- spython: `compiler/tests/probes`, with wasmtime as the reference (its stderr
  is compared too, and a trap by its message);
- sgleam: `cli/tests/inputs` and `cli/tests/images` of the branch `wasm-gleam`,
  with the snapshots that sgleam keeps of them as the reference. sgleam runs
  its programs on a swasm of its own, so the build stops if it does not print
  the snapshot. `sgleam_keep_wasm.patch`, applied to a copy of the branch,
  makes it keep the module, and the calls that the program makes to the host in
  a file beside it, `.calls`. `wasm_try.c` has the functions that sgleam gives
  to its programs: `wasm_try`, for `failure.isolate`, and the ones that draw
  images and show worlds, which only give again what is in that file. So they
  do the same as in sgleam without its code, and so do the arguments, the clock
  and the random numbers of WASI. A call that is not the next one of the file,
  with the same arguments and the same memory, ends the program and fails the
  test. A stack overflow that ends the program is reported by sgleam, so there
  only the exit code and what came before are compared.

`build` keeps the programs and the references, and `run` builds the runner from
this tree and fails if any program differs:

    SPYTHON=... ./accept.py build /tmp/accept
    ./accept.py run /tmp/accept
    ./accept.py run /tmp/accept jwonder --interpreter fast --option=--lazy-validation

The interpreter `crate` is the fast one in the library that the crate links. It
does not run the programs of jwonder, which use more than one memory, and takes no
`--test-gc` and no `--option`, as it is what ships.

`--test-gc N` builds the runner with `SWASM_TEST_GC`, which collects on every N-th
allocation: an object that the collector fails to trace is then freed while
the program still uses it. With N=1 one jwonder program takes more than five
minutes.

A program that its compiler refuses is only counted: look at that number when
it changes. `JWONDER_E2E`, `SPYTHON_PROBES`, `SGLEAM_REPO` and
`SGLEAM_BRANCH` say where the tests are.
