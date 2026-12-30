# Run generated modules and compare the results

Status: draft

The number 002 is taken by a plan of another branch.

## Goal

The fuzzer of the loader (`plans/done/001-fuzz-the-loader.md`) runs no module, so
a module that loads well and runs wrong passes it. This plan adds a second fuzzer,
which makes modules that end, runs them and compares what they do. It looks for:

1. **A difference between the two interpreters**: a result, a trap, or the memory
   and the globals at the end. The fast one translates and joins instructions, and
   the classic one does not.
2. **A difference from wasmtime**: a mistake that both interpreters have, as in the
   loader, the collector and the instructions of the GC, which they share.
3. **An error while a module runs**: one of the sanitizers, an assertion, a leak.

It complements `accept.py` and does not replace it: a generated module does not
look like what a compiler makes.

Not here: functions of the host, a link between modules, WASI, SIMD, threads,
more than one memory, and the legacy exceptions, which `wasm-smith` does not make
and the fast interpreter refuses.

## What a prototype showed

Modules of `wasm-smith` 0.263, from 3,000 bytes each, with the features of
`c/crate.txt`, run in one thread of a busy machine. The C was built with `-O2` and
no sanitizer. Microseconds for a module, with the load, the instantiation, a call
of each export and the end:

| | load | instantiate | run | total |
|---|---|---|---|---|
| to generate it | | | | 119 to 162 |
| fast | 16 | 5 | 49 | 70 |
| classic | 15 | 6 | 40 | 60 |
| fast, with a collection at each allocation | 16 | 18 | 168 | 202 |
| wasmtime 49, with no optimization | 685 | 13 | 57 | 754 |
| wasmtime 49, optimized | 878 | 14 | 57 | 949 |
| V8, only Liftoff | 24 | 2,286 | 31 | 2,341 |

The V8 line is of 200 modules, and the others of 2,000. The wasmtime lines are with
its null collector and a small heap: with the default collector a module took
14,400 us, almost all in the instantiation. V8 took 3,900 us before its guard
regions were turned off. Neither was studied further.

- Two shared libraries, one of each interpreter, run in one process.
- In 4,000 modules, the only two differences between the interpreters were a stack
  overflow that one had and the other did not. So the comparison is usable.
- Of the differences from wasmtime in the same modules, all those listed were
  refusals of the loader: a 0 in a name, which is known, and an initializer of a
  table that makes a struct or an array, which is a defect (`PENDING.md`).
- **Most calls say little**: 1,669 of 2,172 trapped, and 131 gave a result to
  compare. With `disallow_traps` and more functions, 6,626 of 7,959 trapped and 497
  gave a result. The fuel of `ensure_termination` is one global for the whole
  module, which no call fills again; how many of the traps are of it was not
  counted.

## Options

**The reference.** wasmtime, as a crate in the process. V8 was expected to be
faster, as Liftoff compiles in less time, but its instantiation costs more than all
that wasmtime does. It is also a much larger dependency, and hides the bits of
references and exceptions behind JavaScript. The interpreter of the specification,
in OCaml, is another process for each module, and serves to say who is right when
there is a difference.

**When to ask the reference.** It costs about six times the two interpreters
together, without sanitizers. So the fuzzer compares only the interpreters, and
`run.py` gives to wasmtime, at the end of the run, the modules that libFuzzer kept,
which are those that reached something new.

**The generator.** The crate `wasm-smith` in the process, so that the coverage
guides it: the input of libFuzzer is the choices of the generator. `wasm-tools
smith` would be one process for each module. To change the bytes of modules, as the
fuzzer of the loader does, gives few valid ones, and none that surely ends.

**The two interpreters.** Which one is built is a definition of the C, so each is a
shared library with only its entry visible. One process for each interpreter would
need to pass the answers between them.

## Design

    tests/fuzz/fuzz_run.c      what libFuzzer runs for each input
    tests/fuzz/engine.c        one interpreter: runs a module, returns what it did
    tests/fuzz/reference/      gets the generator, and wasmtime for run.py
    tests/fuzz/run.py          gets the mode: loader, which it has, or run

For each input, `fuzz_run.c` makes the module, runs it in the two libraries and
compares the two records. A record is a text with a line for each event:

- how the load and the instantiation ended;
- for each exported function, in order, its results or its trap. The arguments
  come from the position of each parameter, and a reference is null. A function
  with a parameter that can not be null, or with an `exnref`, is not called;
- the exported globals, and the size and a hash of the memory.

A number is written by its bits, and any NaN as `nan`; `canonicalize_nans` keeps
their bits out of the memory. A reference is written as null, the value of an i31,
or its kind, with the length of an array and the fields that are numbers. A trap is
written as one of a fixed list of kinds, as each engine has its own messages.

### What may differ

As in the fuzzer of the loader, a difference is allowed only in a function that
says so, with its reason:

- the stack: when an engine has an overflow, the comparison of that module ends
  there, as their frames have different sizes;
- the memory: an allocation that is refused, the same way. The limits of memories,
  tables and arrays are small in the generator, to make it rare;
- the refusals of the loader that `fuzz_loader.c` lists.

`run.py` prints how many modules each reason took out, so that a rule that hides
too much is seen.

### Calls that say something

The first step measures why the calls trap, and changes the configuration of the
generator until at least half of the calls end with no trap. Fuel for each call, and
not for the module, is the first thing to try. If half is not reached, the work stops
and the user decides.

### The collector

A second build of the two libraries collects at each allocation
(`GC_IN_EVERY_ALLOCATION`). `--test-gc` uses it, against the same comparisons. An
object that is lost shows in a result, or in an error of the sanitizers where the
heap is not a pool.

### Dependencies

All only for the fuzzer, in `tests/fuzz/reference/Cargo.toml`, with no default
features: `wasm-smith`, `arbitrary`, which it takes its choices from, and
`wasmtime`, with `cranelift`, `runtime`, `gc`, `gc-null` and `std`. The crate of the
root gets none. The functions that C calls need `unsafe`, as the one there now, and
"Exceptions" of `AGENTS.md` gets to say so in the plural.

## Findings

The rules of the plan 001: a finding has to happen again alone, is made small, gets
a test seen failing before its fix, and one commit. The test is a `.wast` in
`tests/spec` or a unit test. When the engines differ, the specification says who is
right, read or run in its interpreter. A defect that crashes the runtime or goes out
of its memory follows `SECURITY.md`: it is in no public text before its fix is.

`-minimize_crash` works on the choices of the generator. `wasm-tools shrink` works on
the module, with `run.py run --case` as its test.

## Steps

1. **The refused table.** The initializer of a table that makes a struct or an array
   is accepted and works, with tests. It comes first as it takes out 5% of the
   generated modules.
2. **The two interpreters.** The generator, `engine.c`, `fuzz_run.c` and `run.py run`,
   with the sanitizers, and the calls that say something. To see that it works, one
   instruction of the fast interpreter is changed, and one joined pair, and it has to
   find both.
3. **wasmtime.** The modules that were kept are compared with it. To see that it
   works, one instruction is changed in both interpreters.
4. **The collector.** `--test-gc`. To see that it works, one root is taken out.
5. **The long runs.** An hour for each of the two builds, again after the fixes,
   until one hour finds nothing. Then the coverage of the two interpreters and of
   `c/gc/` is read, and what no module reached is written here.
6. **The close.** `AGENTS.md` gets the command and when to run it: a minute after a
   change to an interpreter or to the GC, and an hour at the end of a plan that
   changes them. `PENDING.md` loses its line. Then the checks of the end of a plan.

The findings of a step are fixed before the next one starts. The work stops and the
user decides how to go on if there are over 20 defects with different causes, or if
the fourth hour of a build still finds something.

## Decisions of the user

- `wasm-smith`, `arbitrary` and `wasmtime` enter the crate of the fuzzer.
- The `unsafe` of its functions that C calls.
