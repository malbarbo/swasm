# The crate on macOS and Windows

Status: draft

## Goal

The crate builds and passes its tests on the five targets that sgleam and spython
release: `x86_64-unknown-linux-musl`, `aarch64-unknown-linux-musl`,
`x86_64-apple-darwin`, `aarch64-apple-darwin` and `x86_64-pc-windows-msvc`. A
workflow of GitHub proves it at each push. Then srepl, whose default is swasm, has
the same default on all of them.

Not here: Windows on arm64, the C API and the C unit tests on the two systems, and
the runner of `tests/`.

## What an experiment showed

On 2026-12-29, over `3ba452e`. The code is in the local branch
`macos-windows-experiment`, to read and not to merge.

**macOS 15.7 on x86_64**, on a real machine, with the clang of Apple:

- 71 of the 72 tests of the crate passed, with one of the doc. The other,
  `tests/memory.rs`, reads `/proc`.
- Over it srepl passed 85 of 87 tests, with both runtimes. The two that failed
  open `/proc` and `/dev/full`.
- For arm64 the C was only compiled, on the same machine. Nothing ran.
- What was missing is mostly what swasm took out of WAMR: the end of the stack of
  a thread, `pwritev`, `fdatasync`, `posix_fallocate`, the names of the times in
  `struct stat`, and the clock of a condition variable. New: `os_mremap` with no
  `mremap`, and `MAP_32BIT`, which the SDK hides from an old system.
- `cc` compiled the C for the version of the SDK (15.5), and Rust for 10.12. The
  linker warns, and the C could use what an old system does not have.
- **A call was slow.** Each `Session::call` takes its stack, 64 MiB, from `malloc`,
  and the `free` of macOS calls `madvise` on the block. The tests of `tests/api`
  took from 10 to 14 s, and 1.8 s with a stack from `mmap`. On Linux they take
  0.6 s.

**Windows**, as `x86_64-pc-windows-gnu` in Wine 10, with the GCC of MinGW and the
files of WAMR for Windows. No real Windows and no MSVC ran:

- With the files as they are, 55 of the 59 tests of `tests/api` passed. The four
  others opened a file or wrote to a pipe.
- With the changes in "The files on Windows" all the 59 passed, and so did all the
  tests of srepl that run on Windows, with swasm alone.
- `tests/memory.rs` of srepl passed only because Wine has a `/proc`.

**The dispatch.** MSVC has no labels as values, so the interpreter falls back to a
`switch`. The least of 7 runs, in two rounds, on Linux, on a busy machine:

| | labels, GCC 14 | switch, GCC 14 | labels, clang 19 | switch, clang 19 |
| --- | --- | --- | --- | --- |
| `fib(32)` | 38 ms | 58 ms | 37 ms | 56 ms |
| a loop of 20 million turns | 60 ms | 70 ms | 60 ms | 73 ms |
| 5 million `struct.new` | 56 ms | 91 ms | 65 ms | 89 ms |

`examples/speed.rs` of the experiment is the program. No number is from MSVC.

## Options

**The C compiler on Windows.**

1. *clang-cl, and only it* (proposed). It makes objects for the linker of MSVC, so
   the program is still of `x86_64-pc-windows-msvc`. It has labels as values and the
   `__atomic` operations. `build.rs` asks `cc` for `clang-cl`, unless `CC` names
   another, and refuses `cl` with a message. Who builds needs the component "C++
   Clang tools" of Visual Studio, or LLVM. The image of the runner should have it:
   step 4 begins by checking it.
2. *Also `cl`.* Nothing more to install. But the interpreter is slower, by the
   table above; `bh_atomic.h` has no atomic operation for `cl` and falls back to
   plain reads and writes, which a stop from another thread can not rely on; and
   each `__attribute__` and `__GNUC__` of the C needs a second form, to be kept.
3. *`x86_64-pc-windows-gnu`.* It is what ran, but the releases of sgleam and spython
   are for MSVC.

**WASI on Windows.**

1. *The C of WAMR for Windows, corrected* (proposed). The code above the platform is
   the same on the three systems. The experiment shows how much of it is wrong, so it
   is read and tested as new code.
2. *WASI in Rust, in the crate, for all the systems.* It would end the C of `c/wasi`
   in the crate, and the sandbox of paths would have to be written again or come
   from `cap-std`, a dependency. It is a plan of its own, larger than this one.
3. *No files on Windows.* Only stdio, the clocks, the arguments and random numbers.
   srepl and its users give directories to their programs, so it is not enough.

**How a function of WASI is called on Windows.** WAMR has an assembly file in the
syntax of MASM. The functions of WASI take only integers and pointers, and on
Windows the caller frees the stack, so a C function of 15 lines does it with every
compiler. It reads the arguments where `wasm_runtime_invoke_native` puts them for
Linux, so that code does not change. The functions of the host of the crate do not
come through here.

**The stack of a call.** To map it, on all the systems, is a small change. One stack
kept by the session, an item of `PENDING.md`, would also save the few us of each call
on Linux, but its limits have to follow the module. It stays there.

## Design

### The build

- `c/sources.txt` gets, for a file of one kind of system, the word `unix` or
  `windows`. `build.rs` and `cmake/runtime.cmake` read it. cmake builds only for
  Linux, so it takes `unix`.
- `c/crate.txt` stays common. `build.rs` takes `WASM_HAVE_MREMAP` out where there is
  no `mremap`.
- On macOS `build.rs` gives the C the version that `rustc --print
  deployment-target` says, if `MACOSX_DEPLOYMENT_TARGET` is not set.
- The C knows the system by `__APPLE__` and `_WIN32`. The `BH_PLATFORM_DARWIN` of the
  assembly files becomes `__APPLE__`, if the assembler runs the preprocessor there.
- Another system or architecture is still refused, with its name.

### The files of the system

`c/platform/win_*.c` come from WAMR, with its headers and the note of the change, and
`ATTRIBUTIONS.md` says from which commit. The branches for UWP, JIT, AOT, SGX and
`uvwasi` do not come. `posix_*.c` get back the parts for macOS, one `#ifdef` for each.

`os_mprotect` can not make reserved pages usable on Windows. Instead of an `#ifdef`
in the GC and in the linear memory, the platform gets `os_mem_commit`, which is
`mprotect` on the others.

There are no sockets on Windows: the crate gives a module no address to use, so
`win_socket.c` does not come, and its functions answer `ENOTSUP`.

### The files on Windows

What the experiment corrected:

- **Reads and writes.** WAMR opens files as asynchronous, uses the calls for them also
  on the stdio, which is not, and asks for the position in the file first, which a
  pipe does not have. The files become synchronous, with one function for the four
  ways to read and write.
- **The path of a directory** lost the letter of its drive, so a directory in `D:`
  became one of the current drive. It keeps it.

What is known and is not corrected yet:

- **`poll_oneoff`** answers `ENOSYS`, so no program can sleep. The clocks are done. A
  file is always ready. For a pipe or a console the answer is `ENOTSUP`.
- **Names that are not ASCII**: `os_realpath` uses the functions of the code page. The
  ones for UTF-16 take their place.
- **Long paths**: the buffers have `MAX_PATH`, 260. A longer path gives
  `ENAMETOOLONG`, and never one that was cut.
- **`path_link` and `path_symlink`** answer `ENOSYS`. They stay so, in "Known limits"
  of `PENDING.md`: a symbolic link needs a privilege on Windows.

The sandbox is what matters most here. A path of a module never leaves its
directories: `..`, `\`, `C:`, `\\server`, a stream (`a:b`), a device (`NUL`), a
junction and a symbolic link each get a test. A defect that lets one out is not
described in a public place before its fix (`SECURITY.md`), and this plan is public.

### The crate

`Wasi` keeps `File` for the stdio. `AsFd` and `AsHandle` are chosen in one small
module, so that no other file has a `cfg`. No new `unsafe` and no new dependency.

### The tests

- Both `memory.rs` ask the system for the memory: `/proc` on Linux, `ps` on macOS and
  PowerShell on Windows.
- `tests/api/wasi.rs` gets tests of what the crate gives of WASI, which on Linux only
  the C tests cover: to create, write, append, read at a place, seek, truncate, list,
  rename and remove, the times and the kind of a file, the clocks, a sleep, random
  numbers, and stdio in a file and in a pipe. They run on the five targets, and the
  results are those of Linux, checked with wasmtime.
- A shell `.#windows` in the flake, with the compiler of MinGW and Wine, runs `cargo
  test --target x86_64-pc-windows-gnu`. It is for the developer: the proof is the
  workflow.
- The workflow `.github/workflows/ci.yaml` runs `cargo test` on the five targets, with
  the runners of srepl. It takes Rust from the version of the flake.
  `tests/check.py` stays local.

## Decisions for the user

1. **clang-cl alone on Windows**, or also `cl`.
2. **A workflow of GitHub in swasm**, public, at each push of `main`.

## Steps

Each step updates `AGENTS.md`, the README and the messages that it makes untrue.

1. The stack of a call from `os_mmap`. Measured before and after on Linux, also for
   the 64 KiB of an instantiation, and on macOS.
2. macOS: the build, `posix_*.c` and `memory.rs`.
3. The new tests of WASI, which pass on Linux and macOS.
4. The workflow, with the two Linux and the two macOS. This is the first run on arm64
   of Apple. A job of Windows only says which `clang-cl` the runner has. The user
   asks for the push.
5. Windows: the build, `win_*.c`, the call of WASI, the crate and the shell. It ends
   when all the tests pass in Wine.
6. Windows in the workflow, and what MSVC and a real Windows show. The speed is
   measured there with `cargo run --release --example speed`.
7. The end of a plan of `AGENTS.md`: `/code-review`, `/simplify`, `check.py --slow`,
   `--coverage` and `--sanitize`, and `accept.py run`.

Then, in srepl: the commit of swasm, `windows-sys` in the feature `swasm`, the tests
that open `/proc` and `/dev/full`, both runtimes on all the targets of its workflow,
and its README. That is a small change there, and not a step of this plan.

## Risks

- `main` has the plan of the fuzzer in progress, which changes the loader. This work is
  in the branch `macos-windows`, and touches the loader in nothing.
- Wine is not Windows. What only a real one shows comes at step 6: the stack of the
  main thread, 1 MiB, the consoles, and the time to map 64 MiB, which Windows counts
  as memory in use.
