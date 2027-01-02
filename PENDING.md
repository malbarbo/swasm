# Pending

What is open, one item per line, with where its detail lives. The commit that
closes an item deletes its line; the commit that opens an item adds it.

## Next

- **With the GC, the C API does not say why an import is not taken**: one with a
  reference type other than `funcref` leaves `wasm_module_imports` empty, with no
  message, as only the exports have it (`check_export_types`).
- **With the GC, the C API does not reach the elements of a table**: `wasm_table_get`
  gives `NULL`, `wasm_table_set` fails with no message, and `wasm_table_grow` is refused.
- **The offsets that the C API gives for a frame are not the ones of the module**: in the
  fast interpreter `wasm_frame_func_offset` is a place in `code_compiled`, and in the
  classic one it is after the call. `wasm_copy_callstack` gives none in the classic one
  (`plans/done/010-offset-of-a-call.md`, "Decisions").
- **`wasm_exec_env_destroy` takes its `exec_env` out of the cluster without the lock**, and
  `wasm_clusters_stop` may read the list meanwhile: a data race for TSan. It reads no freed
  memory, as the end of the cluster waits for `cluster_list_lock`.
- **`accept.py build` fails with the sgleam of today**: the branch `wasm-gleam` is gone,
  its work is in `main`, and a snapshot of a program that fails ends with its exit code,
  which `is_snapshot` does not know.
- **`trap_call_stack_test` aborts in the classic interpreter if one process runs all its
  tests**, in `TheCallbackGetsTheFailedCall`. In `ctest`, which gives each test a process,
  they pass. Not looked into: maybe as the loader changes the bytes of
  `three_traps_wasm`, which each test loads again.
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
- **A tail call to another function copies its arguments twice** in the fast interpreter,
  past the end of the frame and back. A small version that reads up to four to registers
  took 16% fewer cycles in two functions that call each other, and under 3% in the loads
  of Gleam (`plans/done/011-tail-call-to-itself.md`, "Options", 5).
- **`call_ref` checks the suspend flags twice in the fast interpreter** when its
  callee is a wasm function: only an import needs the first check.
- **`acc` exists only on x86-64 and AArch64**: `WASM_HAS_ACC` requires unaligned
  access, which the register itself does not need (`wasm_opcode.h`, `config.h`).
- **With a little under 1/3 of the heap alive, holes are reused only after the
  next collection** (`reuse_holes`).
- **Every legacy `catch` allocates**, even without `rethrow`, and each frame that
  catches and rethrows with `throw_ref` creates another object.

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
- **The suites of the C API give warnings of missing fields** (`-Wmissing-field-initializers`):
  `{ 0 }` in C++, in `c_api_test_fixture.h` and the tests that use it, where `{}` has none.
- **The unit suites repeat the load, the call of `run` and the end**, and the
  builders of modules: `tests/unit/common` would serve them.
- **The exceptions that say that there is no memory are listed twice**: in a comment of
  `WASM_EXCEPTIONS`, and in `TrapKind::of`. A class for each one in the list would do.
- **`is_aot` of the functions of `wasm_loader_common.c` is always false.**

- **What an import is linked to is two fields in five structs** (`import_module` and
  `import_index` in `wasm.h`): `ImportSource` of `wasm_loader.c` is the same pair, and one
  field of this type could not have the module without the index.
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
