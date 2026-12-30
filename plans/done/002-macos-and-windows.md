# The crate on macOS and Windows

Status: done, on 2026-12-30, from `6dd530a` to `a3c6eaf`

The user approved it on 2026-12-29, with its two decisions.

Two subagents checked it against the code on 2026-12-29, with programs of their own.
The one of Windows found the slow lock, the clocks, the console and most of the list of
"The files on Windows", what clang-cl needs, and the rule of the sandbox. The one of
macOS found what is in "The files on macOS", measured the stack, and put the tests of
WASI before the port to macOS. The author then added the option of how a name is
opened on Windows.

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
- What the tests did not see, found in the review with small programs on the same
  machine, is in "The files on macOS".

**Windows**, as `x86_64-pc-windows-gnu` in Wine 10, with the GCC of MinGW and the
files of WAMR for Windows. No real Windows and no MSVC ran:

- With the files as they are, 55 of the 59 tests of `tests/api` passed. The four
  others opened a file or wrote to a pipe.
- With the changes in "The files on Windows" all the 59 passed, and so did all the
  tests of srepl that run on Windows, with swasm alone.
- `tests/memory.rs` of srepl passed only because Wine has a `/proc`.
- **A `struct.new` was slow**: 200,000 took 1,520 ms in Wine. Each allocation locks
  the heap, and the lock of WAMR for Windows is a mutex of the kernel. With an
  `SRWLOCK` in its place they took 7.7 ms, and the 59 tests passed too.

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
   `__atomic` operations. `build.rs` asks `cc` for it with
   `prefer_clang_cl_over_msvc`, which `CC` overrides, and refuses with a message a
   compiler that is not `is_like_clang_cl`. Who builds needs the component "C++
   Clang tools" of Visual Studio, or LLVM. The list of the image `windows-2022` has
   the component and LLVM 20.1.8.
2. *Also `cl`.* Nothing more to install. But the interpreter is slower, by the
   table above; `bh_atomic.h` has no atomic operation for `cl` and falls back to
   plain reads and writes, which a stop from another thread can not rely on; and
   each `__attribute__` and `__GNUC__` of the C needs a second form, to be kept.
3. *`x86_64-pc-windows-gnu`.* It is what ran, but the releases of sgleam and spython
   are for MSVC.

**WASI on Windows.**

1. *C under the same WASI* (chosen). The code above the platform is the same on the
   three systems. The first idea was the C of WAMR for Windows, corrected. The
   experiment showed how much of it is wrong, names are opened in another way (below),
   and the crate makes no threads and uses no sockets. Little of it was left, so the
   files are new.
2. *WASI in Rust, in the crate, for all the systems.* It would end the C of `c/wasi`
   in the crate, and the sandbox of paths would have to be written again or come
   from `cap-std`, a dependency. It is a plan of its own, larger than this one.
3. *No files on Windows.* Only stdio, the clocks, the arguments and random numbers.
   srepl and its users give directories to their programs, so it is not enough.

**How a name is opened on Windows.**

1. *From the handle of its directory* (proposed), with `NtCreateFile`, which is the
   `openat` of Windows. The functions that rename, remove and give the times then work
   on the handle that was opened. A program with 20 lines did it in Wine: it made and
   read a file in a path of 411 characters, and the system refused `..`, `\a`, `C:\` and
   `NUL` by itself. The rest of `win_file.c` has to follow, so more of it is new.
2. *By a path*, as WAMR does: it asks for the path of the directory, joins the name to
   it as text, and opens that. It has the limit of 260 characters, and Windows reads
   the text again with its own rules.

**How a function of WASI is called on Windows.** WAMR has an assembly file in the
syntax of MASM. The functions of WASI take only integers and pointers, and on
Windows the caller frees the stack, so a C function of 15 lines does it with every
compiler. It reads the arguments where `wasm_runtime_invoke_native` puts them for
Linux, so that code does not change. The functions of the host of the crate do not
come through here.

**The stack of a call.** To map it, on all the systems, is a small change. It makes a
call faster and an instantiation that runs code, whose stack has 64 KiB, slower. The
least of 15 runs of 200, from `malloc` and from `os_mmap`, on busy machines:

| | macOS | Linux, glibc | Linux, musl |
| --- | --- | --- | --- |
| `Session::call`, 64 MiB | 182 to 6.1 us | 3.5 to 3.1 us | 31 to 2.9 us |
| an instantiation with a `start` | 6.7 to 13.3 us | 1.7 to 3.5 us | 8.6 to 6.4 us |

So only a large stack is mapped.

One stack kept by the session, an item of `PENDING.md`, would also save the few us of
each call, but its limits have to follow the module. It stays there.

## Design

### The build

- `c/sources.txt` gets, for a file of one kind of system, the word `unix` or
  `windows`, besides the one of its feature: `posix_file.c` needs both. The three that
  read the file change together: `build.rs`, `cmake/runtime.cmake` and
  `tests/fuzz/CMakeLists.txt`. Now they take a second word as a feature, and the two
  of cmake compile a line with three without looking at it. cmake builds only for
  Linux, so it takes `unix`.
- `c/crate.txt` stays common. Whether there is an `mremap` is of `platform_internal.h`,
  as `OS_ENABLE_MREMAP`. With none, a linear memory reserves address space up to the
  next power of two and grows in place: to copy it at each `memory.grow` took 18.3 s on
  macOS for 64 MiB.
- On macOS `build.rs` gives the C the version that `$RUSTC --print deployment-target
  --target $TARGET` says, with `cc::Build::env`, which `cc` reads before the SDK. The
  answer already follows `MACOSX_DEPLOYMENT_TARGET`, so `build.rs` runs again when that
  changes.
- Rust builds for macOS 10.12 on x86_64, and `futimens` and `utimensat` are of 10.13.
  They are then weak symbols, null on 10.12, where a call would crash. The code tests
  them and answers `ENOTSUP`. A build with `-Wunguarded-availability`, by hand, showed
  no other: `cc` turns the warnings off, and with them that check.
- The C knows the system by `__APPLE__` and `_WIN32`. The `BH_PLATFORM_DARWIN` of the
  assembly files becomes `__APPLE__`: clang runs the preprocessor on a `.s` for macOS.
  On Linux nothing does, and the lines with `#` are comments.
- clang-cl defines `__clang__`, `_MSC_VER` and `_MSC_BUILD`, and not `__GNUC__`. So
  `config.h` turns the labels as values on also for `__clang__`, and `ALIGNED_` of
  `platform_wasi_types.h`, without which nothing compiles, is defined for it too. The
  `dllimport` that `_MSC_BUILD` chooses, in `wasm_export.h`, `platform_common.h` and
  `wasm_c_api.h`, goes away: the library is static.
- `cc` writes `-std:gnu99`, which clang-cl ignores with a warning. For it `build.rs`
  gives `/clang:-std=gnu99`. `cc` turns the level 3 into `/O2`, which is `-O3` there.
- The headers of MSVC lack what MinGW has: `strtok_r` (`bh_common.c`).
- `build.rs` links `ntdll` and `bcrypt`. The `htonl` of `posix.c` is a builtin of the
  compiler, so nothing needs `ws2_32`.
- Another system or architecture is still refused, with its name.

### The files of the system

`c/platform/win_*.c` are new: the memory, the locks, the clocks, the files, the console
and the functions of sockets, which refuse. `posix_*.c` get back the parts for macOS,
one `#ifdef` for each.

`wasm_exec_env.c` maps a `WASMExecEnv` whose stack has 1 MiB or more, and frees it by
its `wasm_stack_size`. All the creators and the thread manager go through its two
functions. A smaller stack, as the one of an instantiation, stays in the allocator,
which is faster for it. So does every stack when the runtime has a memory pool, and
under ASan, which sees no access past a mapped block. `os_mmap` wrote a failure on the
stdout, which is of the program that runs. It writes nothing, and the caller tells.

`os_mprotect` can not make reserved pages usable on Windows. Instead of an `#ifdef`
in the GC and in the linear memory, the platform gets `os_mem_commit`, which is
`mprotect` on the others. Zero bytes, as in a memory of no pages, is a success.

The mutex of Windows is an `SRWLOCK`, and the condition variable is the one of the
system, which waits with it. It is not recursive, as the one of Linux is not, and
nothing in the crate asks for a recursive one.

The end of the stack counts also the 20 KiB that Rust keeps for its message of
overflow (`SetThreadStackGuarantee`), besides the guard pages.

There are no sockets on Windows: the crate gives a module no address to use. The
functions `os_socket_*` that `posix.c` calls are in `win_socket.c` and answer
`ENOTSUP`. The crate makes no threads either, so the functions that would make one
fail.

### The files on macOS

What differs from Linux, and gets a test:

- **`fd_readdir`** loses its place. The `telldir` of macOS gives 0 after the first
  entry, which in WASI is the start, so a list in a small buffer had an entry twice.
  `rewinddir` makes the older places invalid, and each new `telldir` looks at all the
  others: a list of 20,000 files took 0.73 s, and 0.02 s without it. The entries are
  all read at the start of a list (`dir_list.c`), and the place is an index of them. A
  count of what `readdir` gives again missed files when others were removed. Windows
  uses the same list.
- **`poll_oneoff`** gives `EBADF` for `/dev/null` and a directory, as `poll` answers
  `POLLNVAL` for them. The descriptor is open, so it is ready. A terminal and a pipe
  work.
- **`fd_allocate`**, with no `posix_fallocate`, gives `ENOSYS` for each failure, as it
  takes the -1 of `ftruncate` for an error number. A length of 0 is `EINVAL`, as on
  Linux.
- **`fd_pread` and `fd_pwrite`**: `preadv` and `pwritev` are of macOS 11. The buffers go
  one at a time, until one is short.
- **`fd_sync` and `fd_datasync`** use `F_FULLFSYNC`, as the `std` of Rust does. `fsync`
  there leaves the data in the cache of the disk. It took 18 ms, against 0.06 ms. A file
  system without it, as some of the network, gets `fsync`.

### arm64 of Apple

Read and compiled, and first run at step 4:

- An argument in the stack takes its own size there, and not 8 bytes. Only
  `path_open` has arguments in the stack, 2 bytes and then a pointer, which fall in
  the same places. `invokeNative_aarch64.s` serves, and a comment there says why. It
  does not touch `x18`.
- The caller extends an argument of 8 or 16 bits, and a module gives 32 bits
  of any value. The functions of `libc_wasi_wrapper.c` with such an argument take a
  `uint32` and cut it.
- A page has 16 KiB. The C asks for its size everywhere, with no constant.

### The files on Windows

What WAMR does wrong there, from the experiment, and the new files do right:

- **Reads and writes.** WAMR opens files as asynchronous, uses the calls for them also
  on the stdio, which is not, and asks for the position in the file first, which a
  pipe does not have. The files become synchronous, with one function for the four
  ways to read and write.
- **The path of a directory** lost the letter of its drive, so a directory in `D:`
  became one of the current drive. It keeps it.

- **`poll_oneoff`** answers `ENOSYS`, so no program can sleep. The loop of the clocks
  in `posix.c` serves, with the `Sleep` of Windows, and still sees a stop each second.
  A file is always ready. For a pipe or a console the event has the error `ENOTSUP`.
- **The clocks**: the monotonic one multiplies before it divides, and goes back to 0
  after each 30 minutes of the machine on, when its counter is of 10 MHz. The time of
  a thread fails, the time of the process has the years from 1601 to 1970 taken from
  it, and the resolution of the real time is 0.
- **The position in a file**: on Windows a read or a write at a place moves it, and
  `fd_pread` and `fd_pwrite` must not. It is saved and put back, under a lock.
- **Append**: a write goes to the end by the offset that `WriteFile` has for it, and
  not by a move to the end before the write.
- **Many buffers**: from a pipe or a console a read ends at the first buffer that got
  bytes. To go on to the next would wait for more input.
- **The console**: `WriteFile` takes the bytes in the code page of the console, so
  text in UTF-8 comes out wrong. As in the `std` of Rust, a console is written with
  `WriteConsoleW` and read with `ReadConsoleW`; a character cut between two calls is
  kept for the next, and Ctrl-Z at the start of a line is the end of the input.
- **The errors**: a pipe with no reader gives `EPIPE`, a seek in a pipe `ESPIPE`, a
  full disk `ENOSPC`, and a path that is not there `ENOENT`. Now most are `EINVAL`.
- **Files opened with `SYNC`** use `FILE_FLAG_NO_BUFFERING`, which takes only whole
  sectors. `FILE_FLAG_WRITE_THROUGH` alone is enough.
- **Names that are not ASCII**: `os_realpath` uses the functions of the code page. The
  ones for UTF-16 take their place. `fd_readdir` gives the length of a name in units
  of UTF-16, and not in bytes, and its buffer is short for a long name.
- **The end of a directory**: a read after it begins the list again.
- **Long paths**: a name is opened from its directory, so only the path of a preopened
  directory is ever whole, and it has no limit of 260 characters.
- **A preopened directory** that is a file is refused, as on Linux.
- **`path_link`** works, with tests, as a hard link needs no privilege.
  `path_symlink` answers `ENOTSUP`, in "Known limits" of `PENDING.md`: a symbolic link
  needs a privilege on Windows.
- **Reparse points**: only a symbolic link and a junction, by their tags, are links. A
  file of OneDrive has the same attribute and is a file.

The sandbox is what matters most here. A path of a module never leaves its
directories. `path_get` is the one place that reads a name, also the target of a
link. There, on Windows, `/` and `\` both separate, and a component that is not `.` or
`..` is refused if it has a `:` or a character that Windows does not take, ends in a
dot or a space, or is the name of a device, also with an extension. A `:` and a
device, which name something outside, give `ENOTCAPABLE`, and the others `EINVAL`. So
no function of `win_file.c` gets more than one plain name, and what the system refuses
by itself is a second barrier. Each gets a test, for the functions that open, create, remove, rename
and link: `..`, `a\..\..\b`, `\a`, `C:a`, `C:\a`, `\\server\a`,
`\\?\C:\a`, `\??\C:\a`, a stream (`a:b`, `a::$DATA`), a device (`NUL`, `nul.txt`,
`COM1`, `CONIN$`), `a.` and `a `, and a junction and a symbolic link to the outside,
in the middle and at the end of the path. A defect that lets one out is not
described in a public place before its fix (`SECURITY.md`), and this plan is public.

### The crate

`Wasi` keeps `File` for the stdio. `AsFd` and `AsHandle` are chosen in one small
module, so that no other file has a `cfg`. No new `unsafe` and no new dependency.

### The tests

- Both `memory.rs` ask the system for the memory: `/proc` on Linux, `ps` on macOS and
  `tasklist` on Windows, as Wine has no PowerShell.
- `tests/api/wasi.rs` gets tests of what the crate gives of WASI, which on Linux only
  the C tests cover: to create, write, append, read at a place, seek, truncate, list,
  rename and remove, the times and the kind of a file, the clocks, a sleep, random
  numbers, and stdio in a file and in a pipe. They run on the five targets, and the
  results are those of Linux, checked with wasmtime. They include what "The files on
  macOS" lists.
- On Windows alone: the names of the sandbox, a directory with a name that is not
  ASCII, and a file in a path of more than 260 characters. The results are written by
  hand, as Linux has none of these cases. Wine 11 makes links and junctions, but its
  list of a directory does not say which entry is one, so there the test says that it
  skipped that, and the workflow runs it.
- A shell `.#windows` in the flake, with the compiler of MinGW and Wine, runs `cargo
  test --target x86_64-pc-windows-gnu`. It is for the developer: the proof is the
  workflow.
- The workflow `.github/workflows/ci.yaml` runs `cargo test` on the five targets, with
  the runners of srepl. It takes Rust from the version of the flake, and the C compiler
  from the runner, which "Exceptions" of `AGENTS.md` has to say.
  `tests/check.py` stays local.

## Decisions of the user

1. **clang-cl alone on Windows.** `cl` is refused with a message.
2. **A workflow of GitHub in swasm**, public, at each push of `main`, and of
   `macos-windows` until this plan ends. The user asks for each push, after seeing
   what goes with it: the branch has the commits of `main` that are not public yet.

## Steps

Each step updates `AGENTS.md`, the README and the messages that it makes untrue.

1. The stack of a call from `os_mmap`. Measured before and after on Linux, with glibc
   and musl, also for the 64 KiB of an instantiation.
2. The new tests of WASI, which pass on Linux.
3. macOS: the build, `posix_*.c`, `posix.c` and `memory.rs`. The tests of step 2 fail
   there before each correction. The stack is measured there too.
4. The workflow, with the two Linux and the two macOS. This is the first run on arm64
   of Apple. A job of Windows only says which `clang-cl` the runner has. The user
   asks for the push.
5. Windows, in this order: the build and the shell; the system, with the memory, the
   locks and the call of WASI; the names and the sandbox, before any other function on
   files; and the rest of WASI. It ends when all the tests pass in Wine, but the kind
   of a link in a list.
6. Windows in the workflow, and what clang-cl, the headers of MSVC and a real Windows
   show. The speed is measured there with `cargo run --release --example speed`, the
   program of the experiment. The console has no test there: the user tries it by hand,
   with accents, a line of input and Ctrl-Z. A disk in FAT, whose files have no tags, a
   file of OneDrive and a program with no console have no test in Wine either. What
   the tests skip in Wine, with a message, runs there: a rename over an empty
   directory, the new case of a name and the kind of a link.
   On 2026-12-29 a real Windows 10 (19045) ran it, with clang-cl 22.1.8, MSVC 14.44 and
   the SDK 10.0.22621. All the tests pass there, with nothing skipped. It showed what
   Wine did not: `is_same_name` freed two arrays of the stack, a directory renamed into
   itself gave `EBUSY`, the headers of MSVC have no `strncasecmp`, and the first run of a
   new program gets some 13 MiB once. `speed` gave 37 ms for `fib(32)`, 61 ms for the
   loop, 77 ms for the objects, 77 ms for 1024 `memory.grow`, 6.0 µs for a call and 4.5 µs
   for an instantiation. A program of the Windows subsystem, with no console, runs a
   module that writes to its stdout. On a disk in FAT32 the tests of files show only what
   `PENDING.md` lists. The workflow passed on the five targets, with clang-cl 20.1.8 on
   Windows. On 2026-12-30 the user tried the console by hand: the accents, a line
   changed with Backspace and Ctrl-Z, which ends the input without Enter, are right. The
   font of the console has no emoji. A file of OneDrive was not tried.
7. The end of a plan of `AGENTS.md`: `/code-review`, `/simplify`, `check.py --slow`,
   `--coverage` and `--sanitize`, and `accept.py run`.

Then, in srepl: the commit of swasm, `windows-sys` in the feature `swasm`, the tests
that open `/proc` and `/dev/full`, with `toy/examples/measure.rs`, which reads `/proc`
too, both runtimes on all the targets of its workflow, and what says that swasm is
only for Linux: `Cargo.toml`, the README, `AGENTS.md`, `PENDING.md` and the comments of
the `Makefile` and of the workflow. That is a small change there, and not a step of
this plan.

## Risks

- `main` has the plan of the fuzzer in progress, which changes the loader. This work is
  in the branch `macos-windows`, and touches the loader in nothing. Of the fuzzer it
  changes only how `CMakeLists.txt` reads `c/sources.txt`.
- Wine is not Windows. What only a real one shows comes at step 6: the stack of the
  main thread, 1 MiB, the consoles, and the time to map 64 MiB, which Windows counts
  as memory in use.

## What landed

The crate builds and passes its tests on the five targets, and the workflow of GitHub
runs them at each push of `main`. The code of Windows is in `c/platform/win_*.c`, and is
compiled by clang-cl alone. `cargo test` in Wine, in the shell `.#windows`, checks it on
the machine of the developer.

The reviews of the end found one defect more, seen failing on a real Windows before its
fix: a directory renamed onto a file or a full directory inside itself gave `ENOTDIR` or
`ENOTEMPTY`, and Linux gives `EINVAL`. The rename now looks for this first.

After the merge with `main`, `check.py --slow`, `--coverage` and `--sanitize` pass, and
so does `accept.py run` on its three interpreters. The tests of the crate pass on Linux,
on macOS x86_64, in Wine and on Windows 10.

Not done, and in `PENDING.md`: what Windows and FAT do not give, the case of the name of
a directory on FAT32, and the file of OneDrive. `F_FULLFSYNC` on a disk of the network was
not tried on macOS either.
