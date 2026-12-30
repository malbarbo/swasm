# Fuzz the loader

Status: done, on 2026-12-29, from `3dce931` to `ceb5839`

The user approved it on 2026-12-29, with its two open decisions.

A subagent checked it against the code, with builds of its own. Because of it the
fuzzer translates the functions, unloads the module as the crate does, starts the
runtime again for each module and has an allocator that counts; the answers that
may differ have a list with a cause for each; the failed allocations moved to the
first step; and the long runs have a rule to stop.

## Goal

The loader reads bytes that nobody checked, and the interpreters trust what it
accepted. This plan adds a fuzzer of `c/interp/wasm_loader.c`, runs it until it
finds nothing new, and fixes what it finds. It looks for three things:

1. **An error while a module loads, is translated or unloads**: a read or a
   write out of place, an undefined behavior, an assertion, a leak, a hang, or
   memory out of proportion to the size of the module.
2. **A wrong answer**: a module that the loader accepts and the specification
   refuses, or the opposite. The first is the dangerous one, as the interpreters
   run that module with no more checks.
3. **Two answers**: a function that the load accepts and the lazy translation
   refuses, or the opposite.

Not here: to run the modules. A module that loads well and runs wrong needs a
generator of programs that end, and wasmtime to compare with. That is a plan of
its own, and an item of `PENDING.md` when this one closes.

## What a prototype showed

libFuzzer over the C with the definitions of `c/crate.txt`, the assertions, ASan
and UBSan, on a busy machine:

- From 12,000 to 18,000 modules a second in one process, with the translation
  and without the reference, and about 4,900 edges after 20 s.
- 95% of the modules that libFuzzer changes are refused, most of them early. The
  code of the functions needs modules that are nearly valid.
- wasmparser and the loader gave different answers to 14 of 4,779 modules, those
  of the spec suites and of the unit tests, and to 25 of 1,500 of `wasm-tools
  smith`. All are refusals of ours, with three causes: a 0 in a name, a table or
  a memory of a module called `spectest`, and a module with WASI that does not
  export its memory.
- Changed modules bring more causes, and not all are ours: "The answers that may
  differ" has them. So the comparison is usable, with a short list of
  exceptions.
- The load and the lazy translation gave the same answer to all of them.

## Options

**The engine.** libFuzzer, which comes with clang, runs in the process and takes
our own changes to a module. AFL++ needs one more tool and gives nothing that we
need more. Changing bytes with no coverage, as `lazy_translation_test.cc` does,
stays as a test, but does not go deep.

**The reference.** wasmparser, in the process: it is what wasmtime validates
with, and the crate already depends on it, without its feature `validate`. One
process of `wasm-tools validate` for each module would take most of the time.

**The modules to start from.** Those of the spec suites, of the unit tests, and
of `wasm-tools smith`, which the shell already has. The crate `wasm-smith`
inside the fuzzer would let the coverage guide the generator, for one more
dependency. It is left out, unless the coverage of step 3 shows the need.

**The compiler.** clang 21, in a shell of its own, `.#fuzz`, as the one of
aarch64: it takes 1.8 GB, and only the fuzzer needs it.

## Design

    tests/fuzz/fuzz_loader.c   what runs for each module
    tests/fuzz/reference/      a crate with one function, over wasmparser
    tests/fuzz/CMakeLists.txt  the build, with the C of the crate
    tests/fuzz/run.py          builds, makes the first modules, runs, reports

For each module, `fuzz_loader.c`:

1. Starts the runtime, with an allocator of its own.
2. Loads a copy of the module, in a block of its exact size, with the options of
   the crate: nothing is freed after the load, and the imports are resolved.
3. Translates each function with `wasm_loader_translate_function`. The load only
   validates them, but for those that the start function calls, so without this
   step the code that translates is almost not reached.
4. Unloads the module with `wasm_runtime_unload_registered_module`, as the crate
   does. With `WASM_ENABLE_MULTI_MODULE`, `wasm_runtime_unload` does nothing.
5. Loads it again with `lazy_validation`, translates each function until one is
   refused, and compares the answer with that of the first load. Their messages
   may differ: of a module with two errors, each load finds another one first.
6. Compares the answer of the first load with the one of the reference.
7. Ends the runtime, and checks that no block of the allocator is left.

The runtime starts and ends for each module because the types of the GC and the
registered modules are of the whole process. What one module leaves there
changes the allocations of the next, and a finding would not happen again alone.
ASan does not see a leak in those tables either, and the count of the allocator
does. It costs about a third of the speed.

The bytes of the module live until it is unloaded, as the loader writes to them
and the translation reads them. A load with `wasm_binary_freeable` is left out:
the crate does not use it.

**The allocator** fails the allocation that the input asks for, and refuses, as
a finding, one that makes a load hold more than 64 MiB. The most that a module
of the suites took is under 1 MiB.

**The first byte of the input** is not of the module: 0 is for no failure, and N
for the allocation N of the first load and its translation, so the ones past 255
are only reached in smaller modules. Steps 5 and 6 are only for 0. `run.py` puts
the byte in front of the modules to start from, each one twice: with a 0, and
with a number by chance, as libFuzzer seldom changes one given byte. It takes
the byte out of a finding, so that `wasm-tools` can read the module.

**The names.** The crate writes the imports and the exports again before the
load, and takes the name section out. The fuzzer does not: the loader gets the
module as it is, which reaches more, such as what the C does with `__heap_base`
and `_start`. The C API needs that right too. No module is registered with a
name, so the link to the exports of another module is not reached, and is left
out.

### The answers that may differ

The answers differ only where a function of `fuzz_loader.c` says so, with the
reason of each case. A case needs two things: the message, and what causes it in
the module, which the reference looks for and returns with its answer. The
message alone would hide a defect, as the loader uses one message for many
causes.

Refusals of ours:

- a 0 in a name, that of a custom section too;
- an import of a table or of a memory from `spectest`, which the loader knows;
- an import of a table whose references cannot be null;
- a module that imports from WASI and does not export its memory, or whose
  `_start` or `_initialize` is imported or has another type;
- a function that needs more cells than an offset of the fast interpreter
  reaches.

Refusals of wasmparser, for limits of its own and not of the specification, such
as 1,000 parameters, 50,000 locals, 100 tables and 63 super types. Only its
messages of a limit are in the list. It is not asked about an `array.new_fixed` of
over a million elements either, as it takes a step for each one in dead code.

Modules that wasmparser takes and should not: an import of the kind 0x20, of a
proposal that is off.

Any other module that we accept and the reference refuses is a finding. A new
case enters the list only with its reason, from the specification or from a
limit that the code states, in a commit of its own.

### The builds

The reference is a static library in Rust with its own `Cargo.toml` and lock
file, with the version of wasmparser of the crate. Its features are written by
hand from `c/crate.txt`: no SIMD, threads, memory64, multi-memory or stringref.
For the classic interpreter it also has the legacy exceptions, which the fast
one refuses. It needs `unsafe` for one function that C calls, so it enters
"Exceptions" of `AGENTS.md`. `tests/check.py` runs `cargo fmt` and `clippy` on
it too.

There are two builds: the fast interpreter, and the classic one, which has no
lazy translation, so steps 3 and 5 are not there. `CMakeLists.txt` compiles the
files of `c/sources.txt` with the definitions of `c/crate.txt`, as `build.rs`
does. It takes out `NDEBUG`, adds `BH_DEBUG=1`, which turns `bh_assert` on, and
for the classic one takes out `WASM_ENABLE_FAST_INTERP`. `cmake/runtime.cmake`
does not read `c/crate.txt`, and would need the features written again.

`run.py` keeps its builds, modules and findings in `build/fuzz`, which git
ignores. `--seconds` says for how long, `-j` with how many processes, and
`--case` runs one module and shows both answers. It uses `-fork` with
`-ignore_crashes`, `-ignore_ooms` and `-ignore_timeouts`, so that the first
finding does not end the run. It puts together the findings with the same
messages or the same place in the code, keeps the smallest of each, and fails if
there is one. `-max_len` is the size of the largest module to start from, as
libFuzzer cuts the longer ones.

## Findings

- A finding has to happen again alone, in a new process.
- It is made small with `-minimize_crash=1`. `wasm-tools shrink` serves only for
  a module that wasmparser accepts, as it refuses the others.
- Its fix comes with a test, seen failing before: in `tests/unit/loader-checks`,
  or in `tests/unit/lazy-translation` if it needs the translation.
- For a wrong answer, the specification says who is right, not wasmparser.
- A defect that crashes the runtime or goes out of its memory follows
  `SECURITY.md`: until its fix is published, it is in no commit message, plan or
  item of `PENDING.md` of a public branch.
- One commit for each defect. Defects with one cause are one defect, and the
  other places of the loader with the same mistake are looked for before the
  fix.

## Steps

1. **The fuzzer.** The shell `.#fuzz`, `fuzz_loader.c` for the first of the
   three things, with the allocator and the first byte, and `run.py`, with a run
   of a minute as its default. To see that it works, one check of the loader is
   taken out, and then one free after a failed allocation, and it has to find
   both.
2. **The comparison with the lazy translation, and with the reference.** Seen
   working in the same way: with a check of types taken out of both traverses,
   and with one taken out only of the one that translates.
3. **The long runs.** An hour on 20 processes for each of the two builds, again
   after the fixes, until one hour finds nothing. Then the coverage of
   `wasm_loader.c` by the modules that were kept is read, and the functions that
   no module reached get modules of their own to start from, and one more hour.
4. **The close.** `AGENTS.md` gets the command and when to run it: a minute
   after a change to the loader, and an hour at the end of a plan that changes
   it. `PENDING.md` loses its line. Then the checks of the end of a plan.

The findings of a step are fixed before the next one starts, as a defect that is
found all the time hides the others. The work stops and the user decides how to
go on if there are over 20 defects with different causes, or if the fourth hour
of a build still finds something.

## The coverage of the loader

Read before the first hour ended, with the modules to start from and those kept
by then: 87.6% of the lines of `wasm_loader.c` in the fast interpreter, and 86.0%
in the classic one. `tests/fuzz/seeds.wast` and `run.py` got modules for what a
module could reach and none did: imports that the functions use, programs of
WASI, constant expressions with an operand that is not a constant, the pairs of
instructions that the fast interpreter joins, and functions whose locals take
almost all the offsets. What is left:

- the link to the exports of another module, as the design says;
- `wasm_loader_find_block_addr`, which only an interpreter calls;
- a load from a list of sections, and a machine that is big-endian;
- the constants that the fast interpreter emits in the code, past 16,383 of them
  in one function: a module of over 60 KB would make every input slower;
- failures of an allocation, each of which a given module and byte reach.

## Decisions of the user

The `unsafe` of the reference is a new exception, and wasmparser with its feature
`validate` enters a second `Cargo.toml`, both only for the fuzzer.

## What landed

The fuzzer, in `tests/fuzz`, with its shell `.#fuzz`, and the comparisons with
wasmparser and with the lazy translation. Each kind of check was seen finding a
check of the loader that was taken out.

Fixed because of it, each with a test but for the atomic operations, which only a
build with clang reaches:

- modules that the loader took and should refuse: a get with a sign on a type that
  is not packed, a `ref.func` of an import that nothing else refers to, and in dead
  code a value of `br_on_null` used as a number;
- counts that were not checked before the room for their elements was allocated,
  and the segment of `array.new_elem`, found before its check;
- a module, and a sub-module, never freed when there was no memory to register it;
- 26 s to load an `array.new_fixed` of 4 Gi elements in dead code;
- loads that said that the instantiation had failed;
- the lazy translation, off in a build with clang and glibc, as the atomic
  operations were.

The count of the memories, the sub-module and one of the messages came from the
review at the end, as the fuzzer has no multi-memory and links no modules.

The long runs, with 18 processes for each build and not 20, as both ran at once:

- The first hour: 110.3 million modules in the classic interpreter and 62.2
  million in the fast one, with no finding.
- The second one, with the modules of "The coverage of the loader", was stopped
  after 9 minutes, as the review had changed the loader. Its one finding was a
  mistake of the fuzzer, which took the message of a first translation for a
  refusal.
- The hour over the final loader: 109.8 million and 51.9 million. The fast one had
  no finding. The classic one had two modules that took over 10 s, both in
  wasmparser, in the same `array.new_fixed` in dead code. The reference now leaves
  such modules out, and after that only runs of a minute were made, with no
  finding.

Not done, and in `PENDING.md`: to run the modules, and to fuzz the features that
are not in `c/crate.txt`.
