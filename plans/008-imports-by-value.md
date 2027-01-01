# Imports by value

Status: draft

On 2027-01-01 the user decided that wasmparser leaves the crate and stays only in the tests.

## Goal

Who loads a module gives the C the value of each import, and the C links by it and not by
the name. The crate then gives the module to the C as it is: it does not read or write the
sections of a module, and has no dependency. wasmparser is a dependency of the tests only.

With it these items of `PENDING.md` end:

- The crate writes the imports and the exports again.
- The crate refuses as invalid a type with more than 1,000 parameters or results, or 10,000
  fields, which are limits of wasmparser.
- The crate checks again that a function is linked.

Not here: the C API, which links the functions of the host by index in the instantiation, and
the modules that the runner links by name through its reader. Both stay as they are.

## The problem

The C links an import by its two names. The names of the modules and of the functions of the
host are of the whole process, so two sessions would see each other's. Some names also have a
meaning: `_start` cannot be in a module that another one imports, `_initialize`,
`__post_instantiate` and `__wasm_call_ctors` run in the instantiation, `__heap_base` and
`__data_end` cut a memory, `malloc` and `free` allocate for the host, and an import of
`spectest` or `env` is special.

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
   session gives pointers, so nothing of it is in a list of the process.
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

    typedef struct WASMImportValue {
        enum { WASM_VALUE_EXPORT, WASM_VALUE_FUNCTION, WASM_VALUE_WASI } kind;
        wasm_module_t module;  /* an export: its module and its name */
        WASMName name;
        void *function;        /* a function of the host, with the raw call */
        void *attachment;
    } WASMImportValue;

    typedef bool (*wasm_link_import_t)(const WASMImportRequest *request,
                                       WASMImportValue *value, void *data);

    wasm_module_t
    wasm_runtime_load_linked(uint8_t *buf, uint32_t size, const LoadArgs *args,
                             wasm_link_import_t link, void *data, WASMError *error);

`link` runs in the load, once for each import, with the types already read. It returns false to
refuse the import. The load then fails with `WASM_ERROR_IMPORT`, a new kind, and so it does if
the value is not of the type of the import. So who loads knows that it was the import it was
last asked about, with no text to read. `WASM_VALUE_WASI` is the function of WASI with the
names of the import, exactly: today the C also gives `f` for `_f`.

**No name has a meaning.** A module of `wasm_runtime_load_linked` keeps a flag, and with it the
loader and the instantiation do not look for the names of "The problem", in an import or an
export. The one that stays is the memory exported as `memory`, which WASI asks for. Only a
function with `WASM_VALUE_WASI` makes a module one of WASI, and not the name of its import.

**What an import is linked to.** Today each import keeps the module that it is linked to, and
looks for the export again by the name of the import, in the load of who imports it from there
and in each instantiation. That name is no longer the one of the export. So the import keeps the
`WASMExport` too, and its index finds the function, the table, the memory, the tag or the global
of the instance, with no search. The list of the modules that a module imports is looked up by
the module, and not by its name, since two imports can have one name and different values.

**The crate.** `relink.rs` becomes `link.rs`: the values of the imports of a load, the callback,
and the error that it keeps, `NoImport` or the wrong count of values. An instance gives the
pointer of its module, so a module has no name in the C. A function of the host gives its
pointer and its `Attachment`, so `process::register`, its lock, and the functions of the host in
the list of the process go away, with `wasi_has` and `check_linked`. The type of a function of
the host is an enum of the crate with the six types that it can have, which the callback compares
with the one of the C.

The crate reads the name section by itself, since a trap asks for the names of a few functions
and the C would read them all in each load. The bytes come from
`wasm_runtime_get_custom_section`, with `WASM_ENABLE_LOAD_CUSTOM_SECTION` in `c/crate.txt`, so
there is no copy of them. The reader knows the numbers, the strings, and the subsections of the
module and of the functions, and stops at the first error with the names it has, as today.

**What changes for who uses the crate.** The public API stays. A module that passes one of the
limits gives `Error::Limit`, as the docs say. The text of `Error::Invalid` is that of the C
where it was that of wasmparser.

**Groups of imports.** Today `relink.rs` also turns a group of imports of one module, of the
proposal of compact imports, into single ones, and the C does not read them. wasmparser has the
proposal off by default. See the decision.

## Steps

Each is a commit, or more, that passes the checks.

1. C: an import keeps the export that it is linked to, and the modules that a module imports are
   looked up by pointer. Nothing else changes.
2. C: `wasm_runtime_load_linked`, `WASM_ERROR_IMPORT` and the flag, with a unit suite for both
   interpreters: each kind of value, each kind of import with a value of another type, a refused
   import, two imports with one name and two values, an export that goes through two modules, and
   each name that has a meaning, with and without the callback.
3. Crate: `link.rs` in place of `relink.rs`, and the types of `host.rs`. The tests of
   `relink.rs` on the names go to `tests/api`, over what a module sees. New ones: each limit
   through a `Session`, and two sessions with the same names, on two threads.
4. Crate: the reader of the name section, compared in a test with the one of wasmparser over the
   modules of the tests and cuts of them, and `wasmparser` goes to `[dev-dependencies]`.
5. `AGENTS.md`, the docs and `PENDING.md`.

At the end, besides the checks of `AGENTS.md`: Windows and AArch64, `tests/programs/run.py`
before and after, and the time of an instantiation and of a call with `examples/speed.rs`.

## Decisions

1. Whether a module with a group of imports is still accepted. The plan can teach the loader of
   the C to read it, for every build, or refuse it. To refuse it is recommended: the proposal is
   off by default in wasmparser, and no test of the specification that we run has it.
