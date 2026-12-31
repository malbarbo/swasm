# Names with a NUL

Status: draft

The first form of this plan kept the names as strings of C, with each NUL as the bytes
`C0 80`. On 2026-12-31 the user asked for a pointer and a size in its place.

## Goal

A valid module with a NUL in a name loads, links and runs, in the crate and in every
build of the C, and two names that differ only in or after a NUL are two names. The name
of an import, of an export, of a custom section and of a function (the name section)
counts.

Not here: the other valid modules that the loader refuses, which
`tests/fuzz/reference.c` lists.

## The problem

The spec lets a name have any character, and U+0000 is one. The runtime keeps the names as
strings of C, which end at the first NUL, so `wasm_check_utf8_str` refuses a name that has
one, with "invalid UTF-8 encoding". wasm-tools accepts these modules.

The crate hides a part of it. `relink.rs` writes the exports again with names of its own,
in which a NUL is another character, and an import of an instance gets the name of that
export. What is left, by a run of each case in the crate of `c65212d`:

| The NUL is in | Today |
|---|---|
| an export, or an import of an instance | right |
| an import that the host does not have | right: `NoImport`, with the name |
| a custom section | refused, "invalid UTF-8 encoding" |
| an import that a `HostFunction` gives | `Session::with_host` fails: "nul byte found" |

With no crate, as in the runner and the C API, a module with a NUL in the name of an
import, of an export or of a custom section is refused. A NUL in the name of a function
does not refuse the module, as an error in a custom section is not one of the module:
the loader ignores the rest of the name section, so the functions after it have no name.
The crate takes the name section out and reads it by itself, with the NUL.

No test showed it. `names.wast` of the spec suites has an export with a NUL, but
`run.py` leaves the file out, with a comment that says that it has no assertion that the
harness reads. It has 482 `assert_return`, one of them on a name with a NUL. `Utf8Test`
expects the refusal, and the fuzzer of the loader allows it (`ZERO_IN_NAME`).

## Options

1. **A type with the bytes and the size of a name** (chosen). A name is what the module
   has, and no rule about it has to be known. The type is a struct, so a `strcmp`, a
   `strlen` or an assignment that is left does not compile. It changes `wasm_export.h`,
   which swasm does not have to keep as WAMR has it, and each program that uses it.
2. **Keep a NUL as the bytes `C0 80`**, which are not UTF-8, so no other name has them. It
   is much smaller, and a prototype of it passed the same tests. But each one that reads or
   gives a name in C has to know the rule, and nothing tells who forgets it.
3. **A size beside each pointer**, with functions that take both. A comparison that is
   forgotten compiles, and gives a wrong answer.
4. **Write the names again in the crate only**, as `relink.rs` does for the exports. It
   leaves the runtime wrong, and the runner, which compares it with the spec, too.

## Design

**The type.** `c/include/wasm_name.h`, which `lib_export.h` and `wasm.h` include:

    typedef struct WASMName {
        const char *bytes; /* NULL if there is no name */
        uint32_t size;
    } WASMName;

No 0 ends it. With it come `wasm_name_of`, the name of a string of C; `WASM_NAME`, the same
for a literal in an initializer; `wasm_name_cmp`, the order of the bytes and then of the
sizes, which is that of `strcmp` for names with no NUL; `wasm_name_is`, which compares with
a string of C; and `WASM_NAME_ARGS`, the two arguments of a `%.*s`. The last one cuts the
size at `INT32_MAX`: a negative precision counts as none, and would read past the name.

**Where it goes.** To every name, with no exception: the structures of the module and of the
instance, `wasm_import_t`, `wasm_export_t`, `wasm_frame_t`, `NativeSymbol`, and each
function of `wasm_export.h` that takes or gives a name, of a module, an import, an export, a
custom section or a function, with the callback that reads a module and
`RuntimeInitArgs.native_module_name`. `LoadArgs.name` stays a string of C, as the program
writes it and no module has it.

**The loader.** `wasm_check_utf8_str` accepts a NUL, as the spec does. A name is a place in
the bytes of the module, or a copy that the module owns when `wasm_binary_freeable` is set,
as today. The loader no longer moves each name one byte back in the bytes of the module to
end it with a 0. The copies do end with one, for `wasm_module_get_name` of the C API, which
gives a string of C.

**The messages.** A `%.*s` stops at a NUL, so a message of the C shows a name up to there.
The functions that write them take a format, and only `printf` and the like have it checked
by the compiler: a `WASMName` given to a `%s` of `LOG_WARNING` or `set_error_buf_v` compiles
in silence, and is undefined. So these functions first get the attribute `format`.

**The C API.** `wasm_name_t` has a size, so `wasm_module_imports` and `wasm_module_exports`
give the name of the module, with its NUL. The size still counts the 0 at the end, as today.
`wasm_importtype_is_linked` goes by the size, without that 0 if it is there. Today it reads
past a name that the program made with `wasm_name_new_from_string`, which has none.

**The crate.** `ffi.rs` has the type, and a `HostFunction` goes to the C with its name as it
is. The public API does not change. `exported` in `relink.rs` stays as it is, with its own
form of a NUL: `Failure::of` finds an import by the name in the text of an error, and the
text ends at the NUL.

**The runner.** It reads a module by the name of its file, so it refuses a name with a NUL,
which no file has.

## What was tried

On 2026-12-31, on x86-64 but where it says another, a prototype of every step but the fourth.
It changes 81 files: 619 lines come and 525 go in `c/` and `src/`, and 664 and 414 in
`tests/`, most of them the same small change in a call.

- The unit tests of both interpreters pass, but for `memory_8GB`, which was not run, and so
  do all the runs of `tests/spec/run.py`, but for the slow cases, with `names.wast`.
- The new suite of step 3 passes, also without `LOAD_CUSTOM_SECTION`, and in the fast
  interpreter with ASan and UBSan. With the refusal of the NUL put back, its 12 tests fail.
- The crate passes on x86-64, on Windows (in Wine) and on AArch64 (in qemu), but for a
  probe that asks for what is not right, and for the test that finds the defect of qemu in
  `bugs/qemu-empty-vector-offset`. So the struct goes from Rust to C by value on the three.
- The attribute `format` found one wrong format of today, a `%u` with a `size_t` in the
  memory profiling.
- `examples/speed.rs` showed no difference that its own noise, of up to 40% on a machine
  with other work, does not hide. The path of an instruction does not touch a name.

Not tried: macOS, MSVC, the fuzzers' build, `accept.py`, and a load of a module of many
names, before and after.

## Steps

Each step is a commit that passes the checks, with its tests.

1. `build:` check the formats of `bh_log`, `set_error_buf_v` and `os_printf`, and fix what
   that finds.
2. `loader:` keep the size of each name, in `WASMName`. A NUL is still refused, so nothing
   that a module can see changes, and the tests of today, with their calls changed, say so.
   It is one commit, as a type that changes in a structure changes in all who use it: the
   C, `ffi.rs`, the tests, `tests/libs`, the runner, the fuzzers and
   `tests/programs/wasm_try.c`. Its new test, with ASan, is `wasm_importtype_is_linked` of
   names with no 0 at the end.
3. `loader:` accept a NUL in a name. The tests are a new suite, `tests/unit/names`, as no
   suite builds `CUSTOM_NAME_SECTION` or `LOAD_CUSTOM_SECTION`: with these two and
   `MULTI_MODULE`, in both interpreters, and again without `LOAD_CUSTOM_SECTION`, where the
   name of a function takes another path. Each runs with both values of
   `wasm_binary_freeable`, and writes over the bytes of the module after the load if
   `wasm_runtime_is_underlying_binary_freeable` allows it, but not in the test of the custom
   sections, which point to the bytes.
   - An export `a\0b` beside `a\0c`, `a`, `ab`, the empty name, `\0` and `\0\0`, each with
     its own result.
   - `a\0b` twice, refused with "duplicate export name".
   - An import that a native function gives, with a NUL in the module and in the field.
   - A module that the reader gives, whose name and export have a NUL, and that is found
     after as a registered one, and not by the part before the NUL.
   - `wasm_runtime_set_module_name` with a NUL, and with bytes that are not UTF-8.
   - A custom section `a\0b` beside one `a`, each found by its own name.
   - The name of a function, and of the one after it.
   - `C0 80` in the module is still refused, which passes today.

   In `tests/unit/wasm-c-api/base`, the bytes and the size of the names of an import and of
   an export. In the crate, a custom section and a `HostFunction` with a NUL, and an import
   with a NUL that nothing gives, which is `NoImport` today too. `Utf8Test` changes its line
   of the NUL and its comment, which cites `PENDING.md`.
4. `tests:` stop allowing the refusal in the fuzzer: `ZERO_IN_NAME` goes away from
   `reference.c`, `reference.h` and `reference/src/lib.rs`. It is built, and run on one
   module with a NUL in each kind of name, with `--case` and no campaign.
5. `tests:` run `names.wast`. A command to the runner is one line, split at the spaces, in
   which a backslash is a space, and the harness sends the text of the `.wast` with its
   escapes as they are. `runtest.py` reads the escapes of the text format, and sends each
   byte that is not a visible character of ASCII, and the backslash, as a backslash and two
   hexadecimal digits. The runner reads them back. It holds for every command with a name: a
   call in each kind of assertion, and `__get_global__`. `names` leaves the list of
   `run.py`. The skip of `invoke "~!` goes away: its list is only for an interpreter in
   Python, so it does nothing today.

At the end, the checks that `AGENTS.md` asks of a plan.

## Risks

- Every program in C that uses `wasm_export.h` has to change its calls. The ones known are
  the tests, the runner and the libraries of `tests/`.
- A name has no 0 at the end, so a cast of `bytes` to a string of C reads past it, and the
  compiler does not see that. The review of step 2 looks at each use of `bytes`.
- A name in the bytes of the module lives as long as they do, as today.

## Decision for the user

Step 5, which changes the harness and not the runtime, here or in `PENDING.md`. It took
about 100 lines in the prototype, and is the only test of the spec with such a name.
