# AGENTS.md

## This file

This file holds what an agent needs to work on the project today: no
history, no counts that a run changes, no log of a session. Those live in a
plan, in `PENDING.md`, or in git. Reference material, such as a schema or a
protocol, lives in `docs/`, and "Project" points to it. Keep "Project" under
about 150 lines.

## Dependencies

A dependency has a comment next to its entry that says why the project
needs it. Turn off the default features you do not use.

## Types

Make invalid states unrepresentable. If a value the type allows makes no
sense, change the type.

- An enum with data, not flags or `Option` fields of which only some
  combinations make sense.
- A newtype for a value with a rule of its own, such as an id, a non-empty
  list, or a checked path. Its constructor checks the rule once, and the rest
  of the code trusts the type.
- Parse, don't validate. Turn raw input into a typed value at the edge, and
  pass the typed value inward.
- No strings for what has a fixed set of values.

`unsafe` is used only in the areas listed under "Exceptions", such as an
FFI module, each with its reason.

## Functions

Prefer pure functions: a function takes what it needs as arguments and
returns the result. I/O, the clock, the environment, and global state stay
at the edges of the program, out of the logic in the middle. A pure
function is tested without setup.

Before you write logic the code already has, call the function that has it,
and move it to a shared place if you need to.

## Errors

A failure says what failed and stops. No error is swallowed, and no fallback
hides it. Input the program does not support is refused with a message,
never ignored. Code that is not done yet fails with a message that names
what is missing, such as `todo!("...")`. Do not write code for a case
nothing uses yet: no speculative parameter, field, or shim.

## Comments

A comment says why, not what the code already says. Never tell history in a
comment.

## Build and test

The project has a `flake.nix` that makes the build reproducible: it gives
the toolchain and every tool and system library that the build and the
checks need, and `flake.lock` is committed. The build and the checks do not
depend on anything installed on the machine outside the flake. A new tool
goes into the flake in the same commit that starts to use it, and an update
of `flake.lock` is a commit of its own.

Before you call a change done, run the checks of its language. If the
project has a target that wraps them, such as `make check`, use it. Extra
commands, such as for wasm or Windows, are listed under "Project".

Rust:

```sh
cargo fmt
cargo clippy --all-targets -- -D warnings
cargo test
```

New code that runs in a browser or under Deno is TypeScript, not
JavaScript. A file that a tool requires in JavaScript, such as a Gleam FFI
`.mjs`, stays JavaScript and is listed under "Exceptions".

```sh
deno fmt
deno lint
deno check
```

Python code has type annotations, and `ty` checks them:

```sh
ruff format
ruff check
ty check
```

A warning is an error, and so is code that a formatter would change, even
when it was there before your change. Fix such old problems in a commit of
their own, before the change. If the fix is large or changes behavior, add
it to `PENDING.md` and tell the user instead; then you may commit with only
those old warnings failing, and the commit message says so.

The project's lints live in `[lints]` of `Cargo.toml`. To silence a lint for
some code, put the `#[allow]` or `#[expect]` on the item, with a comment
that says why; the same holds for `# type: ignore`, `noqa` and
`deno-lint-ignore`. Never on a whole module or crate. An old `#![allow]` on
a module or crate goes to `PENDING.md`; it is not removed as part of another
change.

A unit test lives in a `#[cfg(test)]` module in the file it tests, and may
use private items. An integration test lives in `tests/` and uses only the
public API of the crate or its binary.

The default test command, the one you run after each change, finishes in
under a minute. Slow tests, such as integration tests, a corpus or image
snapshots, stay out of it, behind `--ignored`, a feature or a target of
their own. "Project" says how to run them, how long they take, and when,
such as at the end of a plan. If the default command takes more than a
minute, say so, and add an item to `PENDING.md` to move the slow tests out.

The default test command, without the slow tests, reaches the minimum line
coverage set under "Project". Coverage is measured by a command of its own,
also listed there, which runs the same tests and fails below the minimum.
Run it at the end of a plan or a wave, and, outside a plan, after a change
that adds code. When it fails, write the missing tests; never lower the
minimum or exclude code to make it pass.

A project that existed before this rule may start with a lower minimum: the
coverage it has when it adopts the rule. That minimum is listed under
"Exceptions", with an item in `PENDING.md` to reach the standard one. It
only goes up.

New behavior gets its tests in the same commit. A bug fix starts with a
failing test, when one can be written. Write the test first and see it fail,
then write the fix; the test and the fix go in the same commit.

A new test or assertion must be seen failing before you trust it: run it
against the code without the fix, or break the code on purpose. After you
add tests, check that the count of tests that ran went up.

Never make a failing test pass by weakening its assertion, deleting it, or
ignoring it. Fix the code, or list the test as a known failure with the
reason. A listed test that starts to pass fails the run.

A test that needs a missing tool or file fails, or prints that it skipped.
It never passes in silence.

A test that fails only some of the time is a bug. Never hide it with a
sleep, a retry, or a longer timeout. Run it alone once to tell a flaky test
from a broken one, and put a flaky one in `PENDING.md` with the output of
the failure.

When a test fails, find the cause and look for its other effects before you
patch the one case that failed.

When a reference program exists, such as the original of a port, CPython or
the JVM, the expected result of a test comes from running it, not from
writing it by hand.

A change made for speed is measured before and after, with the same build
and flags, and the numbers go in the commit message.

## Generated and vendored files

Never edit a generated file or a snapshot by hand. Change its source,
regenerate it with the project's command in the same commit, and read the
diff of what was regenerated. Do not edit a vendored copy of another project
either: updating it is a commit of its own, and formatters and lints stay
off it. "Project" lists the generated and vendored paths and the command
that regenerates each.

## Plans

Something new, such as a feature, starts with a plan in `plans/NNN-slug.md`,
numbered in the order the plans are written. A plan is one file, and the
options it weighed are its "Options" section. There is no `changelog/`: the
reason for a decision lives in the plan or in the commit message. The
first paragraph after the title is the status line:

- `Status: draft`
- `Status: reviewed`, with each reviewer (the user, or a subagent), what each
  one checked, and what changed because of it
- `Status: in progress, from <commit>`, the commit the work starts from
- `Status: done`, with the date and the last commit of the work
- `Status: dropped`, with the reason

When the work is done, close the plan. It gets a last section, "What
landed", and what was left out goes to `PENDING.md`. The same commit sets
the status to done and moves the plan to `plans/done/` with `git mv`.

## Commits

An agent commits on its own once a change is done and its checks pass,
inside a plan or outside one. One change per commit. Write the subject
before you start; if it does not fit in one concrete line, split the
change. A refactor and the fix it prepares are two commits. A change that
makes `AGENTS.md`, the README, or a doc untrue updates it in the same
commit.

The subject says what the change does to the code:

- A prefix for the part of the tree, then a lowercase sentence:
  `cli: say that a directory is not a module`. The prefixes are listed
  under "Project"; a small project with no parts may drop the prefix.
- Imperative mood, active voice.
- Name the concrete thing that changed and what happened to it, such as a
  function, a command, a flag or a message, so the reader knows what to
  look for in the diff.
- No rhetorical contrast, no metaphor, no joke.
- Under about 65 characters, no period at the end.

The body is optional. Write one when the subject leaves something out,
which is usually why. Say what was wrong, then what the change does, in two
to four sentences, one paragraph, wrapped at 72 columns. No bullet lists, no
list of files, no narration of the process (`also`, `while at it`,
`cleaned up`).

No trailers in a commit message or in the description of a pull request:
no `Co-Authored-By`, no `Signed-off-by`, no `Generated with`, no session
link. This rule overrides the default attribution of any tool.

Never commit a credential, a personal address, the name of a machine, or an
absolute path from your machine. Never rewrite a commit that was pushed.

## Pending and bugs

`PENDING.md` is the index of what is open: a bug, a problem found on the
way, something a session could not finish, and something the user put off.
One line per item, with where its detail lives: a plan, `bugs/`, or the line
itself. The line goes in the commit that puts the work off, or in a commit
of its own, and the commit that closes the item deletes the line.

A bug found in another project, such as an upstream or a dependency, gets a
directory of its own in `bugs/`, listed in `bugs/README.md`. The directory
holds a `README.md` with the kind, the component, the version, whether it
was reported, and how to reproduce it, and the files the reproduction needs.
If the bug affects this project, it also gets a line in `PENDING.md`.

## Language

Everything in the repository is in English, whatever the language of the
conversation: names in the code, comments, messages of the program, commit
messages, docs, and the files of the agent (`AGENTS.md`, `PENDING.md`,
`plans/`, `bugs/`). Documentation for the users of the program may be in
their language, as "Project" says.

## Project

swasm is a WebAssembly interpreter in C to embed in a Rust program, for the
languages that compile to WasmGC. It came from WAMR, whose name appears only to
say so, and does not follow it. It must always be right: a rare case is no
excuse, and no known failure is left. The result to compare with is the one of
wasmtime or V8.

### Layout

- `src/`: the crate. `session.rs` and `program.rs` are its two modes, `relink.rs`
  the change of the imports of a module to those of the instances, `run.rs` the
  functions of the host, the frames and the stop, `ffi.rs` the C.
- `build.rs`: compiles the C with the definitions of `c/crate.txt`.
- `c/interp/`: the loader and the two interpreters, `wasm_interp_classic.c` and
  `wasm_interp_fast.c`. The classic one checks the fast one.
- `c/runtime/`, `c/gc/`, `c/capi/`: what is common, the collector, and the C API.
- `c/wasi/`, `c/threads/`, `c/platform/`, `c/util/`: WASI, the thread manager, the
  system and the allocator.
- `c/sources.txt`: the files to compile, each with the system and the feature that
  need it.
- `cmake/`: the build of the C for the tests.
- `tests/api/`, `tests/memory.rs`: the tests of the crate.
- `examples/speed.rs`: the time of a call, a loop, an object and an instantiation, on
  any system.
- `tests/unit/`: the unit tests of the C, in C++ with GoogleTest (`README.md` there).
- `tests/spec/`: `run.py`, which runs the suites of the specification and ours.
- `tests/programs/`: the programs of three compilers, with `accept.py` (they all
  pass) and `run.py` (their speed).
- `bugs/`: the defects found in other projects, listed in `bugs/README.md`.
- `tests/fuzz/`: the fuzzers, which `run.py` builds and runs. `fuzz_loader.c` loads
  modules, and `fuzz_run.c` compares what the two interpreters and wasmtime do with
  modules that are generated. `reference/` is what they ask of Rust: the answer of
  wasmparser, the generator, and wasmtime.
- `tests/runner/`: the program that the tests run. `tests/libs/`: the native
  libraries that only the tests use. `tests/crate_library.py` makes the library of
  `build.rs`, which the runner of the run and of the interpreter `crate` links.

Generated: the `.wasm` beside a `.wat` in `tests/unit`, with `wasm-tools parse`.
Make it again in the commit that changes the `.wat`.

### Commands

Every command runs in the shell of `flake.nix`, `nix develop -i -k HOME -k TERM`.
After an update of `flake.lock`, build in new directories.

    cargo test                  # the crate, in seconds
    tests/check.py              # the quick tests, after each change
    tests/check.py --slow       # all the tests, in some minutes
    tests/check.py --coverage   # the quick ones: fails under 80% of c/ or src/
    tests/check.py --sanitize   # the C with ASan, with its leak check, and UBSan
    tests/analyze.py            # the analyzer of GCC over the C, in check.py --slow
    tests/spec/run.py --help    # one suite, or one case
    tests/programs/accept.py    # see the README there

The quick tests are the harness, the crate with glibc, the unit tests but for
`memory_8GB`, and the spec runs `classic-gc-try-table`, `fast-gc-try-table` and
`fast-simd`. After a change to what they leave out, run its spec run too, such as
`tests/spec/run.py fast-threads`: threads, multi-memory, linked modules, the legacy
exceptions, or a build with no GC.

In the shell `.#aarch64`, `cargo test --target aarch64-unknown-linux-musl --tests`
runs the crate for that system, under qemu. On a Mac, `cargo test` needs Rust and
the clang of Apple, and not the flake.

In the shell `.#windows`, `cargo test --target x86_64-pc-windows-gnu --tests` runs the
crate in Wine, with the GCC of MinGW. The releases are for MSVC, with clang-cl. Run it
after a change to `c/platform`, `c/wasi` or `build.rs`. `WINEPREFIX` says where Wine
keeps its files, which are in the home directory without it.

The fuzzers are for campaigns of their own: run them only when the user asks, and not
after a change or at the end of a plan. In the shell `.#fuzz`, `tests/fuzz/run.py fast`
and `tests/fuzz/run.py classic` look for a module that breaks the loader, or that it
and wasmparser do not agree on. `tests/fuzz/run.py run` looks for a module that the two
interpreters, or wasmtime, do not run in the same way, and `tests/fuzz/run.py run-gc`
does the same with a collection at each allocation. `--seconds` says for how long, a
minute by default, `-j` with how many processes, and `--case` runs one module.

ASan does not see an access past a block inside a memory pool or the GC heap.

Format and lint: `cargo fmt` and `clippy`, `clang-format-21` on the C and C++, `ruff` and `ty` on the
Python, and `nixfmt --check flake.nix`. The `.wat` and what is in a `wasm-apps`
directory are left as they are.

A new entry in `DEFINE_GOTO_TABLE` (`wasm_opcode.h`) takes a short macro name: a
longer line makes clang-format realign the whole table.

At the end of a plan, or of a step of a plan, run `/code-review` and `/simplify`
on its commits, then `check.py --slow`, `--coverage` and `--sanitize`, and
`accept.py run` on its three interpreters. A change to the GC or its roots also runs
`accept.py run --test-gc 97`.

### Conventions in the code

A defect that lets a module crash the runtime, or read or write out of its memory,
is not described in a public place before its fix is published (`SECURITY.md`).

A change for speed is measured with `tests/programs/run.py`, on its Java, Gleam
and Python loads. A difference under 5% counts only over several starts of the
wasm stack (`--starts 16`) and builds that place the code apart, such as with
`-falign-functions=64` and `-falign-labels=32`. In the classic interpreter, a
variable live across the whole loop can make GCC take `frame_ip` out of its
register: check in `objdump` for loads from `(%rsp)` before the `jmp *%rax` of
the dispatch.

### Commits

The prefix is the part of the tree: `crate:` for `src/`, `fast:`, `classic:`, `loader:`, `gc:`,
`wasi:`, `threads:`, `capi:`, `tests:`, `build:`, `docs:`, `plans:`, `pending:`.

### Exceptions

- `unsafe` is in the modules that call the C or that it calls: `ffi.rs`,
  `process.rs`, `instance.rs`, `run.rs` and `session.rs`, and in the functions
  that the fuzzers call, in `tests/fuzz/reference/src/lib.rs`.
- The C code has its tests in `tests/`, not in the file it tests.
- The workflow of GitHub, `.github/workflows/ci.yaml`, does not use the flake, which is
  only for x86_64 Linux. It takes the version of Rust from `flake.nix`, and the C
  compiler from the machine that runs it. It runs `cargo test` on Linux with musl and
  on macOS, on x86_64 and arm64, and on Windows on x86_64.
- `accept.py` and `run.py` take the compilers of the three languages from their
  own checkouts.
