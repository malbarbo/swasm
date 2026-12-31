# Names with a NUL

Status: draft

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

With no crate, as in the runner and the C API, every one of them is refused.

No test showed it. `names.wast` of the spec suites has an export with a NUL, but `run.py`
leaves the file out, with a comment that says that it has no assertion that the harness
reads. It has hundreds of `assert_return`. `Utf8Test` expects the refusal, and the fuzzer
of the loader allows it (`ZERO_IN_NAME`).

## Options

1. **Keep the length of each name.** The names become a pointer and a length in the
   structures of the module, and each `strcmp` of them a comparison of both. It is the
   most direct form, but it changes `wasm_import_t`, `wasm_export_t`, `NativeSymbol`, and
   each function of `wasm_export.h` that takes a name, or adds a second one beside it. The
   names are compared in about 30 places, and one that is forgotten is a wrong answer
   that no compiler sees.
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
`add_const_str` writes them. A name with no NUL takes the path of today, after one
`memchr`.

**The name of a module.** `wasm_set_module_name` checks its name with
`wasm_check_utf8_str`. With multi-module the runtime calls it with the name of an import,
which can now have `C0 80`, so it has to accept what the loader wrote.

**The custom sections.** `wasm_loader_get_custom_section` compares the bytes of the module
with a string of C, so it takes `C0 80` in the string for a NUL in the section.

**The C API.** `wasm_name_t` has a size, so `wasm_module_imports` and
`wasm_module_exports` give the name of the module, with its NUL. The size still counts the
0 at the end, as today. `wasm_importtype_is_linked` passes the name to a function that
takes a string of C, so it writes `C0 80` again.

**The crate.** `process.rs` gives the C the names of the functions of the host by the same
rule, instead of refusing a NUL. The public API does not change. `exported` in
`relink.rs` stays: it also keeps the names of a module apart from those that mean
something to the C, and its test covers the NUL.

**What does not change.** The errors and the call stack of the C print the two bytes; the
crate has the names of the frames from wasmparser, with the NUL. A module that the runner
looks for as a file, by the name of an import, gets a name with the two bytes, and there
is no such file.

## What was tried

On 2026-12-31, on x86-64, a prototype of the loader and of the crate, 47 lines changed in
`wasm_loader.c`. It has no part for the name of a module, the custom sections or the C
API. The two refusals of the table went away, and a function of the host with a NUL in
both of its names was called. In the quick `check.py`, over the C of the prototype, only
`Utf8Test` failed among the unit tests, at the line that expects the refusal, and the
spec runs passed but for `names.wast`, which was put in for the trial.

`names.wast` failed before its NUL, at the export with a space, a backslash and quotes: a
command to the runner is one line, split at the spaces, so a name goes through only if it
has none of them. Its modules load.

## Steps

Each step is a commit with its tests, which fail without it.

1. `loader:` keep a NUL in a name as `C0 80`: the loader, the name of a module and the
   custom sections, with the docs of `wasm_export.h`. Tests, in both interpreters and in
   both forms of `wasm_binary_freeable`: an export found by `a\xC0\x80b` and not by `a`;
   `a\0b` and `a\0c` in one module, and `a\0b` twice, which is a duplicate; an import that
   a native function gives; two linked modules; a custom section; a name of a function;
   `C0 80` in the module, still refused. `Utf8Test` changes its line of the NUL. The crate
   tests a custom section. `PENDING.md` keeps the part that is left.
2. `capi:` give the names of a module with their NUL.
3. `crate:` take a `HostFunction` with a NUL in a name.
4. `tests:` stop allowing the refusal in the fuzzer: `ZERO_IN_NAME` goes away from
   `tests/fuzz`. It is built, and run on one module, with no campaign.
5. `tests:` run `names.wast`: `runtest.py` sends the name of a function in a form with no
   space and no NUL, and the runner reads it. The skip of `invoke "~!` in `runtest.py`
   goes away too if nothing else needs it.

At the end, the checks that `AGENTS.md` asks of a plan.

## Risks

- A program that uses `wasm_export.h` may print a name with `C0 80`, which is not UTF-8.
  Before, it did not get the module at all.
- A name with a NUL takes a copy, so a module of many of them takes more memory: as much
  as its names, and one byte for each NUL.
- A place that compares the bytes of the module with a string of C, and not two strings,
  has to know the rule. The one found is the custom sections; the reviewer looks for
  others.

## Decisions for the user

1. The form of the names: option 2, with `C0 80` in `wasm_export.h`.
2. Step 5, which changes the harness and not the runtime, here or in `PENDING.md`.
