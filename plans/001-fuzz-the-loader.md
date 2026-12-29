# Fuzz the loader

Status: draft

## Goal

The loader reads bytes that nobody checked, and the interpreters trust what it
accepted. This plan adds a fuzzer of `c/interp/wasm_loader.c`, runs it until it
finds nothing new, and fixes what it finds. It looks for three things:

1. **An error while a module loads or unloads**: a read or a write out of place, an
   undefined behavior, an assertion, a leak, a hang, or memory out of proportion
   to the size of the module.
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

- About 1,400 modules a second with three processes, and 4,710 edges after 45 s.
- 95% of the modules that libFuzzer changes are refused, most of them early. The
  code of the functions needs modules that are nearly valid.
- wasmparser and the loader gave different answers to 14 of 4,779 modules, those
  of the spec suites and of the unit tests, and to 25 of 1,500 of
  `wasm-tools smith`. They have three causes, all of them refusals of ours: a 0 in
  a name, an import that the host does not have, and a module with WASI that does
  not export its memory. So the comparison is usable, with a short list of
  exceptions.

## Options

**The engine.** libFuzzer, which comes with clang, runs in the process and takes
our own changes to a module. AFL++ needs one more tool and gives nothing that we
need more. Changing bytes with no coverage, as `lazy_translation_test.cc` does,
stays as a test, but does not go deep.

**The reference.** wasmparser, in the process: it is what wasmtime validates with,
and the crate already depends on it. One process of `wasm-tools validate` for each
module would take most of the time.

**The modules to start from.** Those of the spec suites, of the unit tests, and of
`wasm-tools smith`, which the shell already has. The crate `wasm-smith` inside the
fuzzer would let the coverage guide the generator, for one more dependency. It is
left out, unless the coverage of step 4 shows the need.

**The compiler.** clang 21, in a shell of its own, `.#fuzz`, as the one of aarch64:
it takes 1.8 GB, and only the fuzzer needs it.

## Design

    tests/fuzz/fuzz_loader.c   what runs for each module
    tests/fuzz/reference/      a crate with one function, over wasmparser
    tests/fuzz/run.py          builds, makes the first modules, runs, reports

`fuzz_loader.c` loads a copy of the module in a block of its exact size, unloads
it, and compares the answer with the one of the reference. It then loads it again
with `lazy_validation`, translates each function, and compares. The first byte of
the input is not of the module: it says which allocation fails, or none, and a
load with a failed allocation is not compared.

The answers differ only where a function of `fuzz_loader.c` says so. It has the
three causes above, each with the message of the loader and the reason. An
exception is only for a refusal of ours, never for a module that we accept and
the reference refuses.

The reference is a static library in Rust with its own `Cargo.toml` and lock file.
Its features of wasmparser are those of `c/crate.txt`. It needs `unsafe` for one
function that C calls, so it enters "Exceptions" of `AGENTS.md`.

There are two builds: the fast interpreter with the definitions of the crate, and
the classic one with the same features, which has no lazy translation.

`run.py` keeps its builds, modules and findings in `build/fuzz`, which git
ignores. `--seconds` says for how long, `-j` with how many processes, and `--case`
runs one module and shows both answers. It fails if there is a finding.

## Findings

- A finding has to happen again alone, in a new process.
- It is made small with `-minimize_crash` or `wasm-tools shrink`, and its fix
  comes with a test in `tests/unit/loader-checks`, seen failing before.
- A defect that crashes the runtime or goes out of its memory follows
  `SECURITY.md`: until its fix is published, it is in no commit message, plan or
  item of `PENDING.md` of a public branch.
- One commit for each defect. Defects with one cause are one defect, and the other
  places of the loader with the same mistake are looked for before the fix.

## Steps

1. **The fuzzer.** The shell `.#fuzz`, `fuzz_loader.c` for the first of the three
   things, and `run.py`, with a run of a minute as its default. To see that it
   works, one check of the loader is taken out, and it has to find it.
2. **The comparison with the reference**, and with the lazy translation. Seen
   working in the same way: with a check of types taken out, and with one that only
   the lazy translation has.
3. **The allocations that fail.**
4. **The long runs.** An hour on 20 processes for each of the two builds, again
   after the fixes, until one hour finds nothing. Then the coverage of
   `wasm_loader.c` by the modules that were kept is read, and the functions that no
   module reached get modules of their own to start from, and one more hour.
5. **The close.** `AGENTS.md` gets the command and when to run it: a minute after
   a change to the loader, and an hour at the end of a plan that changes it.
   `PENDING.md` loses its line. Then the checks of the end of a plan.

If an hour gives more defects than fit here, such as over 20 with different causes,
the work stops and the user decides how to go on.

## Open decisions

None that stops the start.
