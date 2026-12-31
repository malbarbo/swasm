# Pending

What is open, one item per line, with where its detail lives. The commit that
closes an item deletes its line; the commit that opens an item adds it.

## Next

- **`wasm_runtime_is_underlying_binary_freeable` does not look at the data segments** of a
  module of `wasm_runtime_load_from_sections`, which point to the bytes of its sections:
  in the fast interpreter it says that they can be freed. Read in the code, with no test.
  The crate does not load from sections.
- **A fault that no handler takes can call `signal_callback` without end**: each thread
  saves the handler of before, and the second one saves `signal_callback` itself
  (`os_thread_signal_init`). Only a build with the hardware bound check has it, and the
  crate does not.
- **`wasm_table_copy(NULL)` reads the null**, where the copies of a memory and of a
  global give `NULL`. Read in the code, as the next two.
- **`wasm_global_copy` does not copy the `store`**, so a copy, such as each global of
  `wasm_instance_exports`, gives no reference and no host info.
- **The C API loses the type of the elements of a table with the GC**: what
  `wasm_runtime_get_export_table_type` and `wasm_runtime_get_table_inst_elem_type` say
  of a typed reference is thrown away.
- **Functions of the C API that do nothing**: `wasm_runtime_call_func_ref_a` and `_v`
  give `false` with no exception, `wasm_global_get` does not read a global that the host
  made, and `wasm_table_grow` and `wasm_memory_grow` always fail. To write or to remove.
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
- **Two builds with profiling do not compile**: `MEMORY_PROFILING` with the GC, as
  `wasm_get_module_mem_consumption` takes each type as the one of a function, and
  `GC_PERF_PROFILING` without the GC, which nothing refuses. No suite builds them.
- **The unit suites repeat the load, the call of `run` and the end**, and the
  builders of modules: `tests/unit/common` would serve them.

- **The crate knows a failure by its text** (`TrapKind::of`, `Failure::of`): the C
  has a number for each exception, and throws it away.
- **The crate writes the imports and the exports of a module again**, as the C
  links by names that are of the whole process and gives a meaning to some names
  of exports. The caller of the load could give the value of each import instead,
  which would also end the search through all the modules of the session.
- **The crate checks again that a function is linked** (`check_functions`,
  `wasi_has`), as the C only warns, and takes `f` for `_f`.
- **With the thread manager, to clear an exception also clears a stop**
  (`wasm_set_exception`). The crate does not have it, and nothing clears its stop. A
  bit of its own in the `ExecEnv` would do.
- **A call that fails prints its frames if nothing took the callback**, and the C
  API keeps its own copy of them: both could go through the callback.
- **The directories of WASI are given as `guest::host`**, so some paths are refused.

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
