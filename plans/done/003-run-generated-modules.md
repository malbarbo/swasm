# Run generated modules and compare the results

Status: done, on 2026-12-30, from `0f9f6bd` to `96de102`

The user approved it on 2026-12-29, with its two open decisions.

A subagent checked it against the code, with a build of the whole design. Because of
it the libraries have a version script of the linker, and a check that they are two;
the fuel is filled for each call, and the input chooses the kinds of instructions;
the exceptions are tighter, with a refused allocation allowed only against wasmtime;
and the tests of each step ask only for what the generator makes.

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
| to generate it | | | | 118 to 162 |
| fast | 16 | 5 | 49 | 70 |
| classic | 15 | 6 | 40 | 60 |
| fast, with a collection at each allocation | 16 | 18 | 168 | 202 |
| wasmtime 49, with no optimization | 685 | 13 | 57 | 754 |
| wasmtime 49, optimized | 878 | 14 | 57 | 949 |
| V8, only Liftoff | 24 | 2,286 | 31 | 2,341 |

The V8 line is of 200 modules, and the others of 2,000. The wasmtime lines are with
its null collector and a small heap: with the default ones a module took 14,500 us,
almost all in the instantiation. In two runs before it V8 took 3,900 us, and it was
not studied further.

A second prototype ran the design below in libFuzzer, with ASan, UBSan and the
assertions, on a busier machine. Microseconds for a module, over 1,871 of them:

| | in all |
|---|---|
| to generate it | 370 |
| fast | 1,550 |
| classic | 1,240 |
| wasmtime 49, with no optimization, in the same process | 4,320 |
| fast, with a collection at each allocation | 3,030 |
| classic, with a collection at each allocation | 2,790 |

- **Two shared libraries, one of each interpreter, run in one process**, with the
  coverage of both and the sanitizers. But they need a version script of the linker.
  Without it, and also with only `-fvisibility=hidden`, as the C API asks for the
  default visibility, the second library calls the functions of the first: the same
  300 modules reached 5,680 edges and not 9,868, and nothing says that one
  interpreter was compared with itself.
- The two interpreters gave the same answer to about 37,000 modules, and wasmtime the
  same as they to about 29,000, with the exceptions of "What may differ". So the
  comparison is usable.
- In the first prototype, with 4,000 modules and a stack of 1 MB, two calls had a
  stack overflow in the classic interpreter and not in the fast one. With 8 MB there
  was none in 1,871 modules.

### Why most calls trap

In the first prototype 1,669 of 2,172 calls trapped. Of the 1,949 calls that swasm
made, 1,016 ran out of fuel, 24 reached an `unreachable` of the generator, and 463 had
another trap. The fuel of `ensure_termination` is one global for the whole module,
which no call fills again, so one endless loop takes it from all the calls after it.
The calls that end, in the fast interpreter, over 2,000 modules each:

| | calls | that end |
|---|---|---|
| as in the first prototype | 1,949 | 23% |
| with the fuel filled for each call | 1,949 | 33% |
| with `disallow_traps` and 8 to 20 functions | 7,256 | 16% |
| the same, with the fuel filled for each call | 7,256 | 51% |
| the same, with 100,000 of fuel and not 1,000 | 7,256 | 51% |

More fuel does not help: what is left are loops and recursions with no end. A call
that runs out of fuel is not lost, as what it left in the memory and the globals is
compared.

### What the generator seldom makes

The number of calls that end is not enough to say that a run is good: inputs of 1,000
bytes give 95%, as most functions are then empty. In 20,000 modules of about 570
instructions there were 7 `array.set`, 116 `array.get` of any kind, 76
`call_indirect`, no `array.copy`, and an `i32.shr_u` before an `i32.and`, which the
fast interpreter joins, twice.

When the input also says which kinds of instructions a module may have, there are
over three times as many gets of structs and arrays, and 61% of the calls end. With
a root of each stack map taken out, 40 to 45 s in 6 processes found it with this, and
35 s did not without it.

## Options

**The reference.** wasmtime, as a crate in the process. V8 was expected to be
faster, as Liftoff compiles in less time, but its instantiation costs more than all
that wasmtime does. It is also a much larger dependency, and hides the bits of
references and exceptions behind JavaScript. The interpreter of the specification,
in OCaml, is another process for each module, and serves to say who is right when
there is a difference.

**When to ask the reference.** During the run, about one module in 8, and at the end
about those that libFuzzer kept, which reached something new. With the sanitizers it
costs more than all the rest together: in 40 s, 6 processes ran 30,300 modules
without it and 13,700 with it. With an `i32.rotl` changed in both interpreters, 2 of
the 1,810 modules kept in 30 s showed it, and 1 of 7,083 when each one was compared.
The modules that are kept are few, about one in 13 of a short run, and a wrong value
seldom reaches new code, so they alone are not enough: "Step 3" below.

**The generator.** The crate `wasm-smith` in the process, so that the coverage
guides it: the input of libFuzzer is the choices of the generator. `wasm-tools
smith` would be one process for each module. To change the bytes of modules, as the
fuzzer of the loader does, gives few valid ones, and none that surely ends.

**The two interpreters.** Which one is built is a definition of the C, so each is a
shared library with only its entry visible. One process for each interpreter would
need to pass the answers between them.

**The fuel of each call.** The generator exports the global of the fuel, and each
engine fills it before a call. A new instance for each call would need no export, but
no call would see what another one left.

## Design

    tests/fuzz/fuzz_run.c      what libFuzzer runs for each input
    tests/fuzz/engine.c        one interpreter: runs a module, returns what it did
    tests/fuzz/runtime.c       the runtime of one input, which the loader uses too
    tests/fuzz/reference.c     the refusals of the loader that are allowed, for both
    tests/fuzz/reference/      gets the generator, and wasmtime
    tests/fuzz/run.py          gets one more fuzzer, `run`, beside `fast` and `classic`

For each input, `fuzz_run.c` makes the module, runs it in the two libraries and
compares the two records. It compares them with wasmtime too for one module in 8,
chosen by its bytes, and for all with an option of ours: `run.py` runs the same
program again over the modules that were kept, so a difference is reported, made small
and run alone in one way. wasmtime is told not to
use signals, which the sanitizers and libFuzzer take.

A record is a text with a line for each event:

- how the load and the instantiation ended;
- for each exported function, in order, its results or its trap. The arguments
  come from the position of each parameter, and a reference is null. A function
  with a parameter that can not be null is not called;
- after all the calls, the exported globals, the size and a hash of the memory, and
  the size and the first elements of the table.

As in the fuzzer of the loader, the runtime starts and ends for each module, with an
allocator that counts, so that a finding happens again alone and a leak is seen. At
its start, `fuzz_run.c` loads a module with a legacy `try`, which only the classic
interpreter takes, and fails if the two libraries give the same answer.

A number is written by its bits, and any NaN as `nan`; `canonicalize_nans` keeps most
of their bits out of the memory, but not those of `f32.demote_f64` and
`f64.promote_f32`, which the specification leaves open. A reference is written as
null, the value of an i31, or its kind, with the length of an array and the fields
that are numbers. A trap is written as one of a fixed list of kinds, as each engine
has its own messages, and so have the two interpreters: "null array reference" in one
is "null reference" in the other. An access out of a table and an undefined element
are one kind, as in wasmtime.

### What may differ

As in the fuzzer of the loader, a difference is allowed only in a function that
says so, with its reason:

- the stack: when an engine has an overflow, the comparison of that module ends
  there, as their frames have different sizes. The stack has 8 MB, and 4 MB in
  wasmtime, which uses the one of the process; 1,000 of fuel seldom fill them;
- the memory, only against wasmtime: when an engine refuses an allocation, the
  comparison ends there. The interpreters have the same heap, and between them it is
  a finding. It was 1.4% of the modules, most of them an array of a constant
  expression, whose size `wasm-smith` has no option to limit;
- the refusals of the loader that `fuzz_loader.c` lists, by the message and the
  cause, with the same function. Only the fast interpreter has those of the offsets.

A `memory.grow` or a `table.grow` that an engine refuses gives -1, and not a trap.
The generator limits memories to 16 pages and tables to 1,000 elements, which all
the engines can give.

`run.py` prints how many modules each reason took out, so that a rule that hides
too much is seen.

### The modules

- From 8 to 20 functions, and 1,000 of fuel for each call.
- The first bytes of the input choose the options: `disallow_traps` in three of four
  modules, as without the fourth no load, division or cast would trap; a start
  function in half of them; and the kinds of instructions.
- The fuel is the last export, with a name that the module does not have. libFuzzer
  learns a fixed name from the comparisons, and makes a second export with it.
- `run.py` starts from inputs of 3,000 bytes by chance, with `-len_control=0`. From
  nothing, libFuzzer was still at inputs of 8 bytes after 10 s.

At least half of the calls end with no trap, which `run.py` prints. The prototype has
61%.

### The collector

A second build of the two libraries collects at each allocation
(`GC_IN_EVERY_ALLOCATION`). The fuzzer `run-gc` uses it, with the same comparisons. An
object that is lost shows in a result, an assertion or a bad pointer: ASan does not see
it, as the heap of the GC is one block. What the two interpreters share, such as the
roots, may fail in the same way in both, so its kept modules go to wasmtime too.

### Dependencies

All only for the fuzzer, in `tests/fuzz/reference/Cargo.toml`, with no default
features: `wasm-smith`, `arbitrary`, which it takes its choices from, and
`wasmtime`, with `cranelift`, `runtime`, `gc`, `gc-null` and `std`. The crate of the
root gets none. `tests/check.py` runs `clippy` on this crate, so it compiles wasmtime
too, once for each `target`: a release build took 48 s with 6 jobs. The functions
that C calls need `unsafe`, as the one there now, and "Exceptions" of `AGENTS.md`
gets to say so in the plural.

## Findings

The rules of the plan 001: a finding has to happen again alone, is made small, gets
a test seen failing before its fix, and one commit. The test is a `.wast` in
`tests/spec` or a unit test. When the engines differ, the specification says who is
right, read or run in its interpreter. A defect that crashes the runtime or goes out
of its memory follows `SECURITY.md`: it is in no public text before its fix is.

An input is a list of choices, which means another module after an update of
`wasm-smith` or a change of the options. So each finding keeps its module, and `run.py
run --case` takes a module, by an option of the program and not by its first bytes,
which libFuzzer would learn. A new version of either starts with an empty corpus.

`-minimize_crash` works on the choices of the generator. `wasm-tools shrink` works on
the module, with `run.py run --case` as its test.

## Steps

1. **The refused table.** The initializer of a table that makes a struct or an array
   is accepted and works, with tests. It comes first as it takes out 5% of the
   generated modules.
2. **The two interpreters.** The generator, `engine.c`, `fuzz_run.c` and `run.py run`,
   with the sanitizers. After a run of a minute, the coverage of the two interpreters
   is read, and which joined pairs were made: those that neither the generator nor
   `tests/spec` reaches get a test there, which runs in both. To see
   that it works, one common instruction of the fast interpreter is changed, one
   joined pair that is reached, and one free is taken out, and it has to find the
   three. The prototype found a changed `i32.rotl` in 35 s with 6 processes, and not a
   changed `i32.shr_u` with `i32.and`.
3. **wasmtime.** The modules that were kept are compared with it. To see that it
   works, one common instruction is changed in both interpreters. A rare one is not
   found in a minute: the prototype missed the sign of the gets of 16 bits.
4. **The collector.** `run-gc`. To see that it works, one root of each stack map is
   taken out.
5. **The long runs.** An hour for each of the two builds, again after the fixes,
   until one hour finds nothing. Then the coverage of the two interpreters and of
   `c/gc/` is read, and what no module reached is written here.
6. **The close.** `AGENTS.md` gets the command and when to run it: a minute after a
   change to an interpreter or to the GC, and an hour at the end of a plan that
   changes them. `PENDING.md` loses its line. Then the checks of the end of a plan.

The findings of a step are fixed before the next one starts. The work stops and the
user decides how to go on if there are over 20 defects with different causes, or if
the fourth hour of a build still finds something.

## What the steps showed

**Step 2.** On this machine, with 14 processes, 45 s run about 38,000 modules. Of the
calls of the modules that were kept, 58% end.

The first run found that a global with a `ref.func`, read by the constant expression
of another global, gave the index of the function in the place of a reference. It is
fixed, with a test in `tests/spec/gc/global_ref_func.wast`.

A copy of the fast interpreter that notes each instruction that runs showed which
ones are reached. Of the pairs that it joins with a branch or a load, about 70 were
reached by neither the generator nor `tests/spec`, and `tests/spec/gc/joined_pairs.wast`
has them now, so that each of them runs in one of the three.

Changed on purpose, in 30 to 35 s with 5 to 8 processes: `i32.rotl` was found, the
branch of `i32.eqz` was found, and the branch of `i32.le_u` was not, though
`joined_pairs.wast` fails with it. A free taken out ends the first module, and so does
the lack of the version script, which ASan sees too.

**Step 3.** With `i32.rotl` changed in both interpreters, 30 s with 8 processes did not
find it when wasmtime ran only the 1,946 modules that were kept. With one module in 8
too, 36 s found it in 7 modules, 4 of them during the run. Without a change, 2,682
modules that were kept gave no difference, and 107 of them were not compared to
their end, as an engine had no memory for an object.

**Step 4.** The collection at each allocation is a fuzzer of its own, `run-gc`, with
its own build and corpus. With the first root of each stack map taken out, 34 s with
14 processes found it in 9 modules, in the sweep of the heap and in wrong values.
Without a change, 38 s and 1,350 modules that were kept gave no difference.

**Step 5.** The first hour of `run`, with 8 processes, ran 3,976,331 modules and found
a `memory.fill` of 0 bytes in a memory without pages, which gave a null pointer to
`memset`. It is fixed, with a test in `tests/unit/linear-memory`. The first hour of
`run-gc` found the same.

One difference with wasmtime is allowed: an `array.copy` from a null to a place out of
bounds. The specification looks at the null first, as its interpreter does, and
wasmtime 49 at the bounds.

In 27 modules `run-gc` passed the 10 s of an input. They end, in up to 67 s: one made
42,000 collections, and each looks at the frames of up to 1,000 calls. So `run-gc` has
100 of fuel, and not 1,000, with which they take from 0.5 to 4.3 s. It still finds the
root that is taken out, in 33 s with 8 processes.

The second hour, with 8 processes for each, ran 2,933,445 modules in `run`, which found
nothing, and 3,378,177 in `run-gc`, which found one thing that is not a defect of the
crate. libFuzzer learned the name `__post_instantiate` from a comparison, and the C
calls an export with that name by itself. The crate gives the C no such name
(`src/relink.rs`), so the generator now makes no module with one.

The third hour, over the final runtime, ran 3,348,725 modules in `run`, which found
nothing, and 3,918,408 in `run-gc`, which found only that name again, as its generator
was still the old one. With the new one, a minute of each found nothing.

The modules that the two hours kept run 79% of the lines of `wasm_interp_fast.c`, 84%
of `wasm_interp_classic.c`, 76% of `gc_object.c` and 68% of `ems_gc.c`. The
instructions that none of them reaches in an interpreter are those that the loader
does not emit, and those of what is off or left out: the auxiliary stack, v128, the
atomics, and the legacy exceptions, which only classic has. In `c/gc/`, they do not
reach:

- `wasm_array_obj_copy`, as no `array.copy` had two arrays and a length over 0. The
  suite has it, in `array_copy.wast`;
- the objects of the host, `externref` and `anyref`, the finalizers, and what only the
  C API calls;
- `rollback_mark`, when the collector has no memory for its list.

## Decisions of the user

`wasm-smith`, `arbitrary` and `wasmtime` enter the crate of the fuzzer, and
`tests/check.py` compiles them to check it. The functions of that crate that C calls
may be `unsafe`, each with its reason.

## What landed

The fuzzers `run` and `run-gc`, in `tests/fuzz`: wasm-smith makes a module, the fast
and the classic interpreter run it with the sanitizers, and wasmtime runs one in 8 of
them and all that are kept. Each kind of check was seen finding an instruction, a
free or a root that was changed on purpose. The branch of a rare joined pair is not
found in a minute, so `tests/spec/gc/joined_pairs.wast` has those pairs.

Fixed because of it, each with a test:

- a table whose initializer makes a struct or an array was refused;
- a global that copies a global with a `ref.func` got the index of the function in the
  place of a reference. The initializer of each global is now evaluated in one way;
- a `memory.fill` of 0 bytes in a memory without pages gave a null pointer to `memset`;
- the import of a table whose elements can not be null was refused with the message of
  a module that is not valid. The fuzzer of the loader found it, in the run below.

One defect is of wasmtime, the order of the traps of `array.copy`
(`bugs/wasmtime-array-copy-trap`), and is not reported yet.

The long runs, with 8 processes for each build, are in "What the steps showed": in
three hours, 10.3 million modules in `run` and, in the two hours counted there, 7.3
million in `run-gc`. The last hour found no defect. As the plan changed the loader,
its fuzzer ran for an hour too, with 6 processes for each build: 311.6 million modules
in the classic interpreter, with no finding, and 146.1 million in the fast one, which
found the message above. After that fix only runs of a minute were made, with no
finding.

Not done, and in `PENDING.md`: the features that are not in `c/crate.txt`, and the
report to wasmtime.
