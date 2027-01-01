# Pending

What is open, one item per line, with where its detail lives. The commit that
closes an item deletes its line; the commit that opens an item adds it.

## Next

- **With the GC, the C API does not say why an import is not taken**: one with a
  reference type other than `funcref` leaves `wasm_module_imports` empty, with no
  message, as only the exports have it (`check_export_types`).
- **`wasm_instance_delete` reads a `NULL` instance**, which the other functions that
  delete ignore.
- **A warning of GCC in `wasm_loader.c`**: with the GC, the assignment of
  `linked_type_module` discards a `const`.
- **With the GC, the C API does not reach the elements of a table**: `wasm_table_get`
  gives `NULL`, `wasm_table_set` fails with no message, and `wasm_table_grow` is refused.
- **The loader cuts a memory that its module may still read** (`WASM_ENABLE_SHRUNK_MEMORY`):
  one that never grows, of a module that exports `__heap_base` and `__data_end`, ends at
  `__heap_base`, so a valid load past it traps. Not in the crate, which changes the names
  of the exports, nor in the C API, which keeps the pages, but for a module that
  another one imports with multi-module.
- **With `lazy_validation`, a table does not grow**: the loader does not look for a
  `table.grow` in the code, so the instance keeps no room and the instruction gives -1.
- **Each instance has a copy of a global of the host** (`interp_link_global`): two that
  import the same one do not see what the other writes, a new one starts with what the
  host wrote before the first, and `wasm_global_get` and `_set` reach only the last. A
  `wasm_global_copy` made before the link has a value of its own too.
- **To end a blocked thread stalls the others**: `set_thread_end_flags` waits, with the
  locks of the clusters, until the thread leaves its blocking operation, and one that no
  signal ends, such as `getaddrinfo` of glibc, keeps every user of the thread manager
  waiting. To set the flags with the locks, and to wake the threads without them.
- **`wasm_extern_as_func` and the three like it do not look at the kind**: they cast an
  extern of any kind, so the host that does not call `wasm_extern_kind` gets, from a
  memory, a function that does not work, and not NULL.
- **A function of the C API that returns a trap with no message is not checked**:
  `wasm_trap_new(store, NULL)` leaves `message` null, and `raise_trap` reads it. The API
  asks for a message.
- **The callback of a failed growth gets 0 as the index of any memory**:
  `wasm_enlarge_memory_internal` does not know the index, which matters with more than
  one memory.
- **A build with `TRACE_WASM_LOADER` does not compile**: `wasm_dump_value_type` gets an
  argument of another type.
- **The crate refuses as invalid a function type with more than 1,000 parameters or
  results, and a struct with more than 10,000 fields**: `read_types` of `relink.rs` uses
  wasmparser, which has these limits. So `Limit::Parameters`, `Results`, `Fields` and
  `TypeReferences` come only from the C, and no `Session` gives them.
- **The fuzzer has only the features of `c/crate.txt`**: the branch hints, the
  custom name section, SIMD, threads, memory64, multi-memory and stringref are not
  fuzzed.
- **AOT**: a compiler apart from the runtime.
- **`memory64_test_suite.memory_8GB` depends on the free memory of the machine**: it
  touches each page of 8 GB, which took 37 s alone and more than the 120 s that
  `check.py` gives when two runs of it shared 30 GB.

- **The crate has no SIMD and no multi-memory**: SIMD needs SIMDe in the crate, and
  `c/crate.txt` turns them on. jwonder uses more than one memory.

- **A call to a function of another instance takes native stack**, about 530 bytes, so a
  recursion between two instances ends after 15,739 calls, and 3,821 on a thread of
  2 MiB: `plans/004-calls-between-instances.md`, reviewed, which waits for a program that
  needs more.
- **The runtime uses at most 8 MiB of the stack of a thread**
  (`APP_THREAD_STACK_SIZE_MAX`), so a larger one gives no more calls.
- **A directory given to WASI stays open when there is no memory for its entry**:
  `fd_table_insert_existing` returns before the entry has the handle, and
  `wasm_runtime_init_wasi` does not close it.

## Speed

- **The latency of a call in the fast interpreter**: it loads the hot memory
  again at each call and return, about 6 instructions.
- **`call_ref` checks the suspend flags twice in the fast interpreter** when its
  callee is a wasm function: only an import needs the first check.
- **`acc` exists only on x86-64 and AArch64**: `WASM_HAS_ACC` requires unaligned
  access, which the register itself does not need (`wasm_opcode.h`, `config.h`).
- **With a little under 1/3 of the heap alive, holes are reused only after the
  next collection** (`reuse_holes`).
- **Every legacy `catch` allocates**, even without `rethrow`, and each frame that
  catches and rethrows with `throw_ref` creates another object.
- **`call_indirect` and the imports compare types by structure**: the numbers of
  the types would do it with no allocation.

- **The time to instantiate grows with the modules of the session**: about 4 us
  after 1,000 of them and 50 us after 16,000, on a busy machine.
- **`Session::export` looks at each export for each name**, so a host that asks for
  all of them takes the square of their number.
- **Each `Session::call` maps the stack and frees it**, a few us. One stack for the
  session would do, if its limits of the auxiliary stack follow the module.

## Structure

- **The stringref instructions are written twice**, once in each interpreter.
- **`call` and `call_indirect` copy from each other** the loops that pop the
  parameters and push the results in `wasm_loader.c`, and `throw` has a third
  version of the first.
- **The C API keeps a deleted module until the runtime ends with multi-module**: its
  three calls of `wasm_runtime_unload` do nothing then, and
  `wasm_runtime_unload_registered_module` is the one that frees it.
- **What makes two rec groups equal is written three times**: `type_equal`,
  `type_hash` and `write_type`.
- **The unit suites repeat the load, the call of `run` and the end**, and the
  builders of modules: `tests/unit/common` would serve them.
- **The exceptions that say that there is no memory are listed twice**: in a comment of
  `WASM_EXCEPTIONS`, and in `TrapKind::of`. A class for each one in the list would do.
- **`is_aot` of the functions of `wasm_loader_common.c` is always false.**

- **The crate writes the imports and the exports of a module again**, as the C
  links by names that are of the whole process and gives a meaning to some names
  of exports. The caller of the load could give the value of each import instead,
  which would also end the search through all the modules of the session.
- **The crate checks again that a function is linked** (`check_functions`,
  `wasi_has`), as the C only warns, and takes `f` for `_f`.
- **The exception is of the instance and the flags that end the code are of the
  `ExecEnv`**: with the thread manager and two exec_envs that the host made for one
  instance, the trap of one fails the call of the other, and a function of the runtime
  that sets an exception marks the first one found (`wasm_clusters_search_exec_env`). An
  exception in the `ExecEnv` would do.
- **A call that fails prints its frames if nothing took the callback**, and the C
  API keeps its own copy of them: both could go through the callback.

- **`a_call_with_no_buffer_checks_its_other_arguments` fails in the shell `.#aarch64`**:
  qemu takes a negative offset (`bugs/qemu-empty-vector-offset`). Report it.
- **`tests/fuzz/fuzz_run.c` allows the order of the traps of `array.copy` in
  wasmtime** (`bugs/wasmtime-array-copy-trap`): report it, and take
  `allow_order_of_traps` out after an update that has it right.

## Known limits

- **`exnref` without GC is refused at load.**
- **A module cannot have a memory of 32 bits and one of 64**: the loader refuses it
  (`check_memory64_flags_consistency`).
- **SIMD accesses only memory 0**: the loader refuses a memory index in the
  `memarg` of a v128.
- **On Windows `path_symlink` gives `ENOTSUP`**, as a symbolic link needs a privilege.
- **On Windows, a disk in FAT does less than NTFS**: `path_link` gives `ENOTSUP`, a time
  before 1980 gives `EINVAL` and the others are rounded, and the name of a removed file is
  free only when the file is closed. FAT has nothing for these.
- **On Windows, a rename that only changes the case of a directory does nothing on a disk
  in FAT32, and says that it worked**: `docs` to `Docs` keeps `docs`. The case of a file
  was not tried there.
- **A file of OneDrive that is only in the cloud was not tried**: the design in
  `plans/done/002-macos-and-windows.md` says that it is a file, and no test has one.
- **`F_FULLFSYNC` was not tried on a disk of the network** on macOS.
- **On Windows `poll_oneoff` does not wait for a pipe or a console**: the event has the
  error `ENOTSUP`.
- **On Windows a pipe or a console cannot be set to not wait**: `fd_fdstat_set_flags`
  gives `ENOTSUP` for `NONBLOCK`.
- **`float_misc` fails on i386**: x87 silences the signaling NaN.
