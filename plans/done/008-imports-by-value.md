# Imports by value

Status: done, on 2027-01-01, from `e0eaf0d` to `3d1c5f1`

Reviewed, by a subagent, which checked each claim against the code and ran a prototype of steps 1
to 3, with wasmparser still on the name section: of the 112 tests of the API, the two that have
the text of wasmparser fail. About 45 modules run the same in it and today, but for what the plan
lists. It made one kind of error into two, put the callback in `process.rs`, so that no other file
has `unsafe`, said how long each pointer lives, moved the custom sections to step 3, and listed
what changes for who uses the crate. It did not try the reader of the name section, Windows,
AArch64, or the speed.

On 2027-01-01 the user decided that wasmparser leaves the crate and stays only in the tests.

## Goal

Who loads a module gives the C the value of each import, and the C links by it and not by
the name. The crate then gives the module to the C as it is: it does not read or write the
sections of a module, and has no dependency. wasmparser is a dependency of the tests only.

With it these items of `PENDING.md` end:

- The crate writes the imports and the exports again.
- The crate refuses as invalid a type with more than 1,000 parameters or results, or 10,000
  fields, which are limits of wasmparser. A name with more than 100,000 bytes, which the item does
  not say, is refused too.
- The crate checks again that a function is linked.

Not here: the C API, which links the functions of the host by index in the instantiation, and
the modules that the runner links by name through its reader. Both stay as they are.

## The problem

The C links an import by its two names. The names of the modules and of the functions of the
host are of the whole process, so two sessions would see each other's. Some names also have a
meaning:

- `_start` and `_initialize` of a module of WASI have to be functions of its own, of type
  `[] -> []`. The instantiation calls `_initialize`.
- It also calls `__post_instantiate` and `__wasm_call_ctors`, of any module.
- `__heap_base` and `__data_end` cut a memory and give the auxiliary stack.
- `malloc`, `free`, and the `__new`, `__pin`, `__retain`, `__unpin` and `__release` of
  AssemblyScript allocate for the host.
- A table or a memory of `spectest` gets the limits of the one of the suite. A module named
  `env`, `wasi_unstable`, `wasi_snapshot_preview1` or with an empty name is never one that was
  loaded.

So `relink.rs` writes the import and the export sections again, with names that are of one
session or mean nothing. For that it uses wasmparser in four ways:

| Use | What for |
|---|---|
| `BinaryReader`, `TypeRef` | to read and write the two sections again |
| `TypeSectionReader` | the type of a function that the host gives |
| `NameSectionReader` | the names in the frames of a trap (`frames.rs`) |
| `ValType`, `RefType` | the types of a `HostFunction` (`host.rs`) |

The second gives the wrong error for the limits. The C has read the types already when it gets
to the imports, so it can answer that one.

## Options

1. **The C asks for the value of each import, through a callback of the load** (chosen). The
   types are read once, by who checks them, and the names keep what the module says. The
   session gives pointers, so no name of it is in a list of the process.
2. **The load takes a list with the values.** Who loads does not know the imports before the
   load, so it would have to read them first, which is what this plan ends.
3. **Link in the instantiation, as the C API does.** The loader uses what it links to: the type
   of a function that a `call_ref` finds, and the limits of a table. It would be a second
   pass over each import.
4. **Keep `relink.rs` with a reader of our own.** It takes wasmparser out, but leaves two
   readers of types to keep equal, and the names of the process.

## Design

**The callback.** A new function of `wasm_export.h`, as `LoadArgs` has a copy in
`wasm_c_api.h` that would have to change too:

    typedef struct WASMImportRequest {
        uint32_t index;        /* in the order of the module */
        uint32_t count;        /* of all the imports */
        WASMName module_name;
        WASMName name;
        wasm_import_export_kind_t kind;
        wasm_func_type_t func_type; /* NULL if it is not a function */
    } WASMImportRequest;

    typedef enum WASMImportValueKind {
        WASM_VALUE_EXPORT,
        WASM_VALUE_FUNCTION,
        WASM_VALUE_WASI
    } WASMImportValueKind;

    typedef struct WASMImportValue {
        WASMImportValueKind kind;
        union {
            struct {
                wasm_module_t module;
                WASMName name;
            } of_export;
            struct {
                void *function; /* of the host, with the raw call */
                void *attachment;
            } of_function;
        } u;
    } WASMImportValue;

    typedef bool (*wasm_link_import_t)(const WASMImportRequest *request,
                                       WASMImportValue *value, void *data);

    wasm_module_t
    wasm_runtime_load_linked(uint8_t *buf, uint32_t size, const LoadArgs *args,
                             wasm_link_import_t link, void *data, WASMError *error);

`link` runs in the load, once for each import, in the order of the module, with the types already
read. The C holds no lock then. The names of the request live as long as the module, and the
one of the value only has to live until `link` returns. The attachment lives as long as the
modules that have the function, also those that export it again.

The error of the load has one of two new kinds, so who loads knows what happened to the import
it was last asked about, with no text to read:

- `WASM_ERROR_NO_IMPORT`: `link` returned false, or WASI does not have the function.
- `WASM_ERROR_IMPORT_TYPE`: the value has another type, or the module exports the name with
  another kind.

A failure for lack of memory stays `WASM_ERROR_NO_MEMORY`. `WASM_VALUE_WASI` is the function
with the names of the import, exactly, in one of the two modules of WASI: today the C also gives
`f` for `_f`. `link` is not called if there is no import, so who loads checks the count of its
values after the load too.

The function is only in a build with `WASM_ENABLE_MULTI_MODULE`. `no_resolve` of `LoadArgs` is
refused with it. The module is still in the list of the process, with no name, as any module of
`wasm_runtime_load`: `wasm_runtime_unload_registered_module` finds it by its pointer.

**No name has a meaning.** A module of `wasm_runtime_load_linked` keeps a flag, and with it the
loader and the instantiation do not look for the names of "The problem", in an import or an
export. That is in `load_table_import`, `load_memory_import`, `load_global_import`,
`load_tag_import`, `load_import_section`, `load_from_sections`, `check_wasi_abi_compatibility`,
`wasm_loader_resolve_malloc_free` and `execute_post_instantiate_functions`. The one that stays is
the memory exported as `memory`, which WASI asks for. Only a function with `WASM_VALUE_WASI`
makes a module one of WASI, and not the name of its import.

**What an import is linked to.** Today each import keeps the module that it is linked to, and
looks for the export again by the name of the import: in the load of who imports it from there,
in `wasm_resolve_function` and `wasm_loader_resolve_*`, and in each instantiation. That name is
no longer the one of the export. So the import keeps the index of the export too, in
`import_module`, and not in the module at the end of a chain that exports it again. With it the
function, the table, the memory, the tag or the global of the instance is found with no search.
`link_registered_import` copies the whole import, and so the index.

`wasm_runtime_register_sub_module` looks for the module by its pointer, and not by its name,
since two imports can have one name and different values. `wasm_runtime_load_depended_module`,
of the reader, still looks by the name.

**The crate.** `relink.rs` becomes `link.rs`: the values of the imports of a load, which of
them an import gets, and the error that it keeps when it refuses one: `NoImport`, a function of
the host with another type, or the wrong count of values. It has no `unsafe`: the callback is
in `process.rs`, which is already in "Exceptions", and gives it the request as values of Rust.
An instance gives the pointer of its module, so a module has no name in the C. A function of
the host gives its pointer and its `Attachment`, in a `Box` that goes after the modules. So the
names that the crate registers go away, with `process::register`, `wasi_has` and
`check_linked`. The lock goes too: no one changes the list of the functions of the process
after `wasm_runtime_init`.

The type of a function of the host is an enum of the crate with the six types that it can have,
which is compared with the one of the C. It is `pub` and hidden in the docs, as it is in the
traits `Number`, `Params` and `HostResult`. The C reads `(ref null func)` as `funcref`, so the
two stay equal.

The crate reads the name section by itself, since a trap asks for the names of a few functions
and the C would read them all in each load. The bytes come from
`wasm_runtime_get_custom_section`, with `WASM_ENABLE_LOAD_CUSTOM_SECTION` in `c/crate.txt`. They
are in the bytes that the `LoadedModule` has, so there is no copy of them, and the map
`NameSections` goes away: `run.rs` asks for them by the module of each frame. With two name
sections the last one counts, as today. The reader knows the numbers, the strings, and the
subsections of the module and of the functions, and stops at the first error with the names it
has, as today.

**What changes for who uses the crate.** The public API stays.

- A module that passes one of the limits gives `Error::Limit`, and one that passes only those of
  wasmparser runs.
- The text of `Error::Invalid` is that of the C where it was that of wasmparser.
- A module with a group of imports is refused.
- The error is of the first import that is refused. Today a missing function of the host comes
  before an export of another type, in any order.

**Groups of imports.** Today `relink.rs` also turns a group of imports of one module, of the
proposal of compact imports, into single ones, and such a module runs. The C does not read them,
so the module is refused (decision 1).

## Steps

Each is a commit, or more, that passes the checks.

1. C: an import keeps the index of the export that it is linked to, and
   `wasm_runtime_register_sub_module` looks by the pointer. Nothing else changes.
2. C: `wasm_runtime_load_linked`, the two kinds of error and the flag, with a unit suite for both
   interpreters: each kind of value, each kind of import with a value of another type and of
   another kind, a refused import, two imports with one name and two values, an export that goes
   through two modules, of wasm and of the host, and each name that has a meaning, with and
   without the callback.
3. Crate: `link.rs` in place of `relink.rs`, the types of `host.rs`, and the name section from the
   C, still read by wasmparser. What the tests of `relink.rs` check goes to `tests/api`, over what
   a module sees: each name with a meaning, a wrong count of values, also with no import, and a
   function of the host with another type. New ones: each limit through a `Session`, in place of
   the test of `process.rs`, two sessions with the same names on two threads, imports from
   `env`, `spectest` and the empty name, and a group of imports, which is refused. Two tests of
   `tests/api/link.rs` change, as they have the text of wasmparser:
   `a_module_that_is_not_valid_is_refused` and
   `bytes_after_the_last_entry_of_a_section_are_refused`.
4. Crate: the reader of the name section, compared in a test with the one of wasmparser over the
   modules of the tests and cuts of them, and `wasmparser` goes to `[dev-dependencies]`.

Each step changes the docs that it makes untrue. Step 3 changes the layout in `AGENTS.md`, the
doc of `Limit`, the comment of `export_global` in `tests/fuzz/reference/src/generate.rs`, and
`PENDING.md`: the three items, and the one of the loader that cuts a memory, which says that the
crate changes the names. It also adds one there: with no memory to compare two types, the C says
that they differ (`tables_init`), today too, so the import is refused as one of another type.

At the end, besides the checks of `AGENTS.md`: Windows and AArch64, `tests/programs/run.py`
before and after, and the time of an instantiation and of a call with `examples/speed.rs`. The
instantiation still takes longer with more modules in the session: the load looks for the module
in the whole list before it adds it, and `get_linked_inst` goes through the instances.

## Decisions

1. Decided by the user on 2027-01-01: a module with a group of imports is refused, as `invalid
   import kind`. The proposal is off by default in wasmparser, and `wat` writes a group only for
   its syntax. The suites of the specification and the programs of the three compilers have none:
   they load with the C alone, which refuses it. The other option was to teach
   `load_import_section` to read it, in its two passes, for every build. It is a feature of its
   own, with its tests, and can come in a later plan.

## What landed

The four steps, as designed, but for these details:

- The C gets a pointer to the `Provided` of the session, which has the function and its types, and
  there is no `Attachment` in a `Box`. The list of a session does not change after it starts, and it
  goes after the modules.
- The type of an imported function is compared in the C's own type, in `process.rs`, so nothing
  copies the types of the imports that the host does not give.
- The reader of the name section does not check the subsections that it skips, as wasmparser does.
  The test compares the two over the whole section, each cut of it, and each change of a bit in
  the two subsections that the crate reads.
- `wasm_resolve_function` is gone: `link_import_func` was its only caller.
- The exports that only the link by name read left the instance: `export_globals`, `export_tags`
  and `export_tables`.

`/code-review medium` found nothing. `check.py --slow`, `--coverage` (96.3% of `src/`, 81.7% of `c/`)
and `--sanitize` pass, and so does `accept.py run` on its three interpreters, and on two of them with
`--test-gc 97`. The crate passes on Windows, under Wine. On AArch64, under qemu, only
`a_call_with_no_buffer_checks_its_other_arguments` fails, which `PENDING.md` has.

The programs of `tests/programs/run.py` run the same instructions as before, within 0.2%, and the
cycles are within 2.2%. In three runs of `examples/speed.rs`, an instantiation went from 2.2-2.3 us to
1.9-2.0 us, and a call of the session stayed at 3.0-3.2 us. The machine was not quiet.

Left out: the pair of the module and the index that an import is linked to is two fields in five
structs (`PENDING.md`).
