# Names with a NUL

Status: reviewed

A subagent checked it against the code, and with a prototype of every step but the
fourth, in both interpreters, also with ASan. Because of it the name of a module has a
check of its own, a name with no NUL keeps its `memcpy`, `wasm_importtype_is_linked`
goes by the size of a name, the tests of step 1 are a new suite, as none builds the custom
sections, and step 5 has the form of a name in a command. The numbers of the first form
that were wrong are changed.

Read in the code and not run: step 4, how long the names of registered and linked modules
live, and the link by index of the C API. Not tried: other systems, and the guards over
code broken on purpose.

## Goal

A valid module with a NUL in a name loads, links and runs, in the crate and in every
build of the C, and two names that differ only in or after a NUL are two names. The name
of an import, of an export, of a custom section and of a function (the name section)
counts.

Not here:

- A module name that the program gives, such as to `wasm_runtime_register_module`: it is
  a string of C, and its author chooses it.
- The other valid modules that the loader refuses, which `tests/fuzz/reference.c` lists.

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

1. **Keep the length of each name.** The names become a pointer and a length in the
   structures of the module, and each `strcmp` of them a comparison of both. It is the
   most direct form, but it changes `wasm_import_t`, `wasm_export_t`, `NativeSymbol`,
   and each function of `wasm_export.h` that takes a name, or adds a second one beside
   it. About 20 calls of `strcmp` compare two names, and as many a name with a constant,
   and one that is forgotten is a wrong answer that no compiler sees.
2. **Keep a NUL as the bytes `C0 80`** (chosen). They are the overlong form of U+0000,
   which the UTF-8 of the spec does not allow, so no other name has them: two names are
   equal when their strings of C are, and each `strcmp`, `qsort` and `bsearch` stays right
   as it is. Java does the same in its class files. The structures and the signatures do
   not change. Who reads a name through `wasm_export.h` sees the two bytes.
3. **Write the names again in the crate only**, as `relink.rs` does for the exports. It is
   small, but it leaves the runtime wrong, and the runner, which compares it with the
   spec, too.

## Design

The rule, in one comment in `wasm_loader.c` and in the docs of `wasm_export.h`: a name of
a module is a string of C in UTF-8, with each NUL as `C0 80`.

**The loader.** `wasm_check_utf8_str` accepts a NUL, as the spec does; `C0 80` in a module
is still refused. `const_str_list_insert` puts a name with a NUL in a copy that the module
owns, also with `is_load_from_file_buf`: the two bytes do not fit in place.
`add_const_str` writes them, also for `const_str_list_copy`, which the name section uses
in a build with `LOAD_CUSTOM_SECTION`. A name with no NUL takes the path of today, with
its `memcpy`, after one `memchr`. The copies are in `const_str_list`, which goes with the
module, as the names of today with `wasm_binary_freeable`. What outlives the module, the
list of the registered modules, has copies of its own.

**The name of a module.** `wasm_set_module_name` checks its name with
`wasm_check_utf8_str`. With multi-module the runtime calls it with the name of an import,
which can now have `C0 80`. If it refused that name, a module that the reader found would
be unloaded, and the import would stay with no value. So it takes a name in the form that
the loader writes: UTF-8, in which `C0 80` is allowed, and no other overlong form. The
check of the bytes of a module stays apart from this one.

**The custom sections.** `wasm_loader_get_custom_section` compares the bytes of the module
with a string of C, so it takes `C0 80` in the string for a NUL in the section. The
other two comparisons with the bytes of a module, of `name` and of
`metadata.code.branch_hint`, are with a constant and its length, and stay. The literals
of stringref have a length, and are not names.

**The C API.** `wasm_name_t` has a size, so `wasm_module_imports` and
`wasm_module_exports` give the name of the module, with its NUL. The size still counts the
0 at the end, as today, so a program that reads `data` as a string of C sees a name with a
NUL cut there, and has to use the size. `wasm_importtype_is_linked` passes the name to a
function that takes a string of C, so it writes `C0 80` again, in a copy, by the size of
the name and without the 0 at the end. A name that the program made with
`wasm_name_new_from_string` has no 0 at the end: today the function reads past it, and
the copy ends that. The instances link by index, and use no name.

**The crate.** `process.rs` gives the C the names of the functions of the host by the same
rule, instead of refusing a NUL. The public API does not change. `wasi_has` stays: a name
with a NUL is of no function of WASI, and the answer is `NoImport`. The names in the
errors that `Failure::of` reads are those of `exported`, which have no NUL. `exported` in
`relink.rs` stays: it also keeps the names of a module apart from those that mean
something to the C, and its test covers the NUL.

**What does not change.** The errors and the call stack of the C print the two bytes;
the crate has the names of the frames from wasmparser, with the NUL. The callback that
reads the file of a module that another imports gets its name with the two bytes. The
runner finds no such file.

## What was tried

On 2026-12-31, on x86-64, a prototype of every step but the fourth, which was only read.

- The tests of step 1, in a suite with `GC`, `MULTI_MODULE` and `CUSTOM_NAME_SECTION`,
  pass in both interpreters, and in the classic one also without `LOAD_CUSTOM_SECTION`.
  They pass in the fast one with ASan and the allocator of the system, but for a leak of
  the test, which took out the callback that frees a module before the end of the
  runtime. Each of them fails over the C of `c65212d`. With only `wasm_set_module_name`
  as it was, the tests of the linked modules and of the name of a module fail.
- The test of step 2 on the names of a module fails without its change, also over the
  loader of step 1. With ASan, the one on names with no 0 at the end shows the read past
  them in the C of `c65212d`, and passes with the change.
- In the crate, the two refusals of the table went away, a function of the host with a
  NUL in both of its names was called, and an import that nothing gives is `NoImport`.
- With step 5, the 482 assertions of `names.wast` pass, the one with the NUL too, in every
  run of `tests/spec/run.py`. So do the unit tests, the tests of the harness and the spec
  runs of the quick `check.py`.

## Steps

Each step is a commit with its tests, which fail without it, but for the ones marked as
guards: they pass today, and each is seen failing over code broken on purpose.

1. `loader:` keep a NUL in a name as `C0 80`: the loader, the name of a module and the
   custom sections, with the docs of `wasm_export.h`. The three go together: without the
   second, a module with a NUL in its name loads and does not link.

   No suite builds `CUSTOM_NAME_SECTION` or `LOAD_CUSTOM_SECTION`, so the tests are a new
   one, `tests/unit/names`, with these two and `MULTI_MODULE`, in both interpreters. It is
   built a second time without `LOAD_CUSTOM_SECTION`, where the name of a function takes
   another path. Each test runs with both values of `wasm_binary_freeable`, and writes
   over the bytes of the module after the load only if
   `wasm_runtime_is_underlying_binary_freeable` allows it, which the classic interpreter
   never does, and not in the test of the custom sections, which point to the bytes.
   - An export found by `a\xC0\x80b`, beside `a\0c`, `a`, `ab`, the empty name, `\0` and
     `\0\0`, each with its own result.
   - `a\0b` twice, refused with "duplicate export name": the message counts, as today the
     module is refused with another one.
   - An import that a native function gives, with a NUL in the module and in the field.
   - A module that the reader gives, whose name and export have a NUL, and that is found
     after as a registered one.
   - `wasm_runtime_set_module_name` takes `C0 80`, and refuses `C0`, `C0 81` and `FF`
     after a `C0 80`.
   - A custom section `a\0b` beside one `a`: each name finds its own, and `a\xC0`,
     `a\xC0\x80` and `ab` find none.
   - The name of a function, and of the one after it.
   - Guard: `C0 80` in the module is still refused.

   `Utf8Test` changes its line of the NUL and its comment, which cites `PENDING.md`. The
   crate tests a custom section. `PENDING.md` keeps the part that is left.
2. `capi:` give the names of a module with their NUL. Tests in
   `tests/unit/wasm-c-api/base`: the bytes and the size of the names of an import and of
   an export, and `wasm_importtype_is_linked` of that import, of its copy, and of a type
   that the program made from names with no 0 at the end.
3. `crate:` take a `HostFunction` with a NUL in a name. Tests: the call of one with a NUL
   in both names. Guards: an import with a NUL that nothing gives is `NoImport`, with its
   names; an export and an import of an instance with a NUL.
4. `tests:` stop allowing the refusal in the fuzzer: `ZERO_IN_NAME` goes away from
   `reference.c`, `reference.h` and `reference/src/lib.rs`. It is built, and run on one
   module with a NUL in each kind of name, with `--case` and no campaign. Until this step
   the fuzzer only allows a refusal that no longer happens.
5. `tests:` run `names.wast`. A command to the runner is one line, split at the spaces, in
   which a backslash is a space, and the harness sends the text of the `.wast` with its
   escapes as they are, so `\00` is not a NUL. `runtest.py` reads the escapes of the text
   format, and sends each byte that is not a visible character of ASCII, and the
   backslash, as a backslash and two hexadecimal digits. The runner reads them back, with
   `C0 80` for a NUL. It holds for every command with a name: a call in each kind of
   assertion, and `__get_global__`. `names` leaves the list of `run.py`. The skip of
   `invoke "~!` goes away: its list is only for an interpreter in Python, so it does
   nothing today.

At the end, the checks that `AGENTS.md` asks of a plan.

## Risks

- A program that uses `wasm_export.h` may print a name with `C0 80`, which is not UTF-8.
  Before, it did not get the module at all.
- A name with a NUL takes a copy, so a module of many of them takes more memory: as much
  as its names, and one byte for each NUL.
- A place that compares the bytes of the module with a string of C, and not two strings,
  has to know the rule. A search of `strcmp`, `strncmp`, `strlen` and `memcmp` in the C
  found only the custom sections.
- A program that gives the runtime a name with a NUL, such as to
  `wasm_runtime_register_natives`, has to write `C0 80` itself. The docs of
  `wasm_export.h` say so.

## Decisions for the user

1. The form of the names: option 2, with `C0 80` in `wasm_export.h`.
2. Step 5, which changes the harness and not the runtime, here or in `PENDING.md`. It took
   about 100 lines in the prototype, and is the only test of the spec with such a name.
