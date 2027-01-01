# Globals of the host

Status: done, on 2027-01-01, from `51db0b54` to `771cd1ca`

Reviewed, by a subagent, which checked each claim against the code and wrote a prototype of the
steps, but for "Decisions", 1, in a worktree outside the repository. It ran there
the table of "The problem", which gives what is right; tests of its own for what steps 1 to 4 list;
the unit suites `gc`, `multi-module`, `link-by-value`, `runtime-common`, `thread` and `wasm-c-api`,
in the interpreters that each one has; some of them with ASan and UBSan; `cargo test`; and nine spec
runs, with those of multi-module. Of the tests that were there, only the one that the plan changes
failed. The suite `wasm-c-api/base` was also built with multi-module, and with the GC: two of its
tests of tables fail with the GC, without the prototype too (`PENDING.md`).

What changed in the plan: the externrefs and the fuzzer, which read the place of a global too; the
global of a thread that is linked to a sub module; the import that the loader has linked already;
the start function that deletes an import; the address in `wasm_global_t` and in the ref; the type
in the block; the kind of the first value; the numbers of step 1; and "Decisions". Not tried: the
fuzzers, of which only `engine.c` was compiled, `accept.py`, the coverage, aarch64, 32 bits,
Windows and macOS, and two threads of the host with one global.

## Goal

A global of the C API is one value, whoever has it: the host, its copies, and each instance that
imports it. What one of them writes, the others read. The same holds for a global that an instance
exports and the host gives to another one.

With it the item of `PENDING.md` "Each instance has a copy of a global of the host" ends.

Not here:

- The crate, which does not use the C API. Its globals come from other modules and are shared
  already. It only gets the change of step 1.
- The functions, memories and tables of the C API. An instance does not take a memory or a table,
  and refuses the function of another instance.
- A global of a reference type or a `v128`, which the C API refuses to link, before and after this
  plan.

## The problem

`wasm_instance_new` copies the value of each imported global into the instance
(`interp_link_global`), and then writes the new instance and the index in the `wasm_global_t` that
the host gave. A test outside the repository, with a module that imports a mutable `i32` and reads,
writes and exports it, gave:

| What was done | What is right | What it gives |
|---|---|---|
| `a` writes 99, then `b` is made with the same global | `b` reads 99 | 1, the value before `a` |
| The host writes 5 | `a`, `b` and a copy made before read 5 | `a` 99, `b` 5, the copy 1 |
| The global that `a` exports is set to 7 and given to `c` | `c` reads 7 | 1 |
| `a` then writes 99 | `c` reads 99 | 1 |
| The host sets to 8 the global that `a` exports | `a` and `c` read 8 | `a` 99, `c` 8 |
| A constant global is given to a mutable import | it is refused | it is accepted |

The last two are not in `PENDING.md`. In the fifth, the handle that the host got from the exports of
`a` is changed to point to `c`, so the host can no longer reach the global of `a` with it.

## Options

1. **Each global of an instance has the address of its value** (chosen). An import has the address
   of the value it is linked to, wherever that is. The instructions have one load and no test, in
   each build, and the C API needs no case of its own in them.
2. **One more case in `get_global_addr`**, for a value of the host. Each `global.get` and
   `global.set` of each program would test for it.
3. **A hidden instance that has the globals of the host**, and the link of multi-module. It needs
   `WASM_ENABLE_MULTI_MODULE`, which a build with the C API may not have, and an instance for each
   global or each store.
4. **Copies, kept equal at each call and return.** Two threads, or a function of the host called in
   the middle, would still see an old value.

## Design

**The address.** `WASMGlobalInstance` gets `uint8 *data`, in place of `import_module_inst` and
`import_global_inst`. Today a build with multi-module chooses, at each instruction, between the
`global_data` of the instance and that of the one it imports from. `global_data` is a part of the
block of the instance and does not move, so the address is good for as long as the instance is.
`data_offset` goes away too, as only the address needs it.

- A global that the module defines, or an import with a value of its own (a native one, or one that
  the instance of a thread takes from its parent): the address is its place in `global_data`.
- An import linked to another module: the `data` of the global that it is linked to. One that is
  exported again needs no case, since it has the address already.
- An import of the C API: the address that the host gives, in `CApiGlobalImport`, which has only it:
  NULL is an import with no value.

`globals_instantiate` runs before `global_data` is set, so the two change places. `initial_value`
stays: the constant expressions read it, `table.init` too in a build with no GC, and the instance of
a thread takes it from its parent. For an import that is linked it is the value at the address when
the instance is made. Such an import keeps its place in `global_data`, which nothing uses: the
loader counts the size before it knows what is linked. The loop of `wasm_instantiate` that writes
the first values goes on writing in `global_data`, and not at the addresses.

Those that read the address: `get_global_addr` of the two interpreters, which goes away,
`wasm_runtime_get_export_global_inst`, `wasm_application.c`, the roots of the GC,
`interp_mark_all_externrefs`, the C API, and `find_fuel` and `run_instance` of
`tests/fuzz/engine.c`. `wasm_set_aux_stack` and the reset of `__heap_base` read it too, but the
loader takes for them only a global that the module defines.

**The roots of the GC.** `wasm_global_traverse_gc_rootset` goes through the addresses. Today it
reads the place of an import in its own instance, which has the value of when it was linked: an
object that no global has any more stays alive until that instance ends. The object that the global
has now is alive through the instance that defines it, which is in the same heap. The tables that an
instance imports are followed by their address already, with the same rule for how long it is good.

**The externrefs**, in a build with no GC. `interp_mark_all_externrefs` reads the same old place. An
object that an instance puts in a global of another one is not marked, and `wasm_externref_reclaim`
of that instance frees it while the global has it. Only tests call this function. Through the
address the object stays.

**The instance of a thread** does not change. An import that has no sub module starts with the value
that its parent was made with, and is its own: two threads that write one value with no atomic
instruction would be a race. An import that is linked to a sub module is the global of a new
instance of that module, made for the thread, with its first value: what the parent wrote is not
seen, and what the thread writes stays there.

**The value of the host.** A global that `wasm_global_new` makes has a block with a count, as the
env of a function has (`struct wasm_func_env`):

    struct wasm_host_global {
        uint32 ref_cnt;
        wasm_mutability_t mutability;
        wasm_val_t value;
    };

The global, its copies, the refs made from it and the instances that import it count it, and the
last one frees it. So the host may delete the global before the instance, as today. The address that
an instance gets is that of `value.of`, which has the size and the alignment of an `i64`. The block
has what a global made from a ref needs to have its type, as `value.kind` is the kind of the type
("Decisions", 2). Each `wasm_global_t` keeps a type of its own, as today. The count is not atomic,
as that of `wasm_func_env`.

`wasm_global_t` and `wasm_ref_t` get the address of the value, and the block, or NULL for a global
of an instance, which keeps the instance and the index. `init` goes away. The address is kept, and
not taken from the instance each time, so that two handles are compared with no read of an instance,
which the end of its store may have freed.

`wasm_instance_new` no longer changes the `wasm_global_t` that it gets, but for a placeholder
(`wasm_extern_new_empty`), which has no value and still becomes the one of the instance. It has no
type, so `wasm_global_set` still does nothing with it, and a second instance takes it as a
placeholder again.

- `wasm_global_get` and `_set` read and write at the address, of the block or of the instance.
- `wasm_global_same` and `wasm_ref_same` compare the address, so a copy is the same global, and so
  is an import that is exported again.
- `wasm_ref_as_global` of a global of the host gives it back. Today it gives NULL before a link, and
  the last instance after it. The test `global_refs_cannot_be_rebuilt_from_a_ref` says so, and
  changes. `wasm_ref_copy` and `wasm_ref_delete` count the block.

**An import that the loader has linked already**, in a build with multi-module, when a registered
module or the reader has the name. The instance uses that global, and not the one that the host
gives. Today the host reaches it all the same, since its `wasm_global_t` is changed to point to the
instance. With a block of its own it would reach a value that no instance has, so the
instantiation is refused, with a message ("Decisions", 1). A placeholder is right before and after.

**A start function that deletes an import.** The pass at the end of `wasm_instance_new` reads the
kind of each import, and writes in it, after the start function has run. If that function deletes
one, the pass uses memory that is free: ASan shows it today, with a function of the host. The count
of the block does not help, as it is the `wasm_global_t` that is gone. The kinds of the imports and
the globals that are placeholders are noted before the start function, and the pass takes them from
there, so it does not touch a global that has a value. A function, or a placeholder, that the start
function deletes is still written by the pass, which gives it its instance ("Decisions", 3).

**How long an address lives.** An instance counts the blocks of its imports before the start
function runs, as `keep_import_envs` does, and releases them after `wasm_runtime_deinstantiate`. One
that fails releases them too: an instance of the C API is the first of those linked to it, so
`wasm_runtime_keep_failed_inst` does not keep it. A global that an instance exports has its value
there, and the instance lives until its store is deleted, since `wasm_instance_delete` frees
nothing. `wasm_store_delete` frees the instances in the order they were made, so the one with the
value goes before those that import it, and a sub module goes before the instance that imports it.
Nothing reads a global at that time. So the global of an instance of another store is refused, as
the link would leave an address with no owner. One that the host made in another store is taken, as
its block is counted. The documentation of the C API does not let the objects of two stores meet.

**The type.** An import takes a global only with the same mutability, as the specification says.
Today only the type of the value is compared. It has to be refused now: the module would write in a
global that the host says is constant. A mutable global for a constant import is refused too, and no
test of the repository gives either.

## The speed of step 1

A first measure, with the prototype of step 1, GCC and `Release`, on a Core Ultra 7 265K, pinned to
its fast cores. Other work kept the load of the machine at 30 to 48 on 20 cores, so the instructions
are good and the cycles are not.

A loop of 50 million turns, with two `global.get` and two `global.set` of an `i32`, in 10^9
instructions and 10^9 cycles, the least of 7 runs:

| Interpreter | Multi-module | Global | Instructions | Cycles |
|---|---|---|---|---|
| classic | no | its own | 14.70 to 14.30 | 2.28 to 2.26 |
| classic | yes | its own | 15.70 to 14.30 | 2.65 to 2.29 |
| classic | yes | imported | 15.50 to 14.30 | 2.47 to 2.30 |
| fast | no | its own | 5.50 to 5.10 | 1.31 to 1.31 |
| fast | yes | its own | 6.50 to 5.10 | 1.33 to 1.32 |
| fast | yes | imported | 6.30 to 5.10 | 1.41 to 1.32 |

The 16 programs of `tests/programs/run.py`: in the fast interpreter, 0 to 1.3% fewer instructions,
and 0 to 3.5% fewer with multi-module, which the crate has. In the classic one, the same within
0.3%, and 0 to 1.0% fewer with multi-module. The cycles go from 3% fewer to 3% more. `java.parse` in
the fast interpreter took more cycles in each comparison, with fewer instructions: 1.3% with 16
starts of the stack, 2.5% with the code aligned, and 0.7% and 1.0% with multi-module. It is under
the 5% that counts, but it is to be measured again on a quiet machine. `examples/speed.rs` shows no
difference.

With the GC, `WASMGlobalInstance` goes from 32 to 40 bytes, and from 48 to 40 with multi-module.

## Steps

Each is a commit, or more, that passes the checks.

1. The address in `WASMGlobalInstance`, in the runtime, the two interpreters, the C API and
   `tests/fuzz/engine.c`, which is built in the shell `.#fuzz` and not run. Two things change: the
   roots of the GC, with a test in `link-by-value` in which an object that a linked global no longer
   has is freed, and the externrefs, with a test in `multi-module` in which one that a linked global
   has is kept. Both tests fail today. Measured again with `tests/programs/run.py` in the two
   interpreters and in the crate, and `examples/speed.rs`. The spec runs with multi-module are not
   in the quick tests, and are run too.
2. The C API refuses an import with another mutability, with its test, and a first value of another
   kind ("Decisions", 2).
3. The block of the host, the sharing, the identity and the refs. The tests are in
   `tests/unit/wasm-c-api/base`: each row of the table of "The problem", with each of the four
   types, and with the two interpreters; two imports of one module with the same global; a global
   deleted before its instances; a store deleted while an instance
   imports the global of another one, whose handles are then compared and deleted; an instance that
   fails after the link, in its start function, whose writes stay and which leaves no count; a
   global of an instance of another store, and one of the host from another store; a placeholder;
   each allocation that fails; and the same and the refs of a copy, an export and an import that is
   exported again. Also in a build with multi-module, which needs a suite of its own, with an import
   that the loader has linked ("Decisions", 1).
4. The pass at the end of `wasm_instance_new` notes the kinds and the placeholders before the start
   function ("Decisions", 3), with a test in which that function deletes a global. It comes after
   step 3, as until then the pass writes in each global.

Each step changes the docs that it makes untrue. Step 3 deletes the item of `PENDING.md`.

At the end, besides the checks of `AGENTS.md`: `accept.py run --test-gc 97`, as the roots of the GC
change.

## Decisions

1. Decided by the user on 2027-01-01: **a global of the host for an import that the loader has
   linked already** (multi-module) makes the instantiation fail, with a message. The host gives a
   placeholder for such an import. The other options were to ignore the global of the host, which
   then reads and writes a value that no instance has, and to let it win, which leaves the instance
   and the others that import the sub module with two globals.
2. Decided by the user on 2027-01-01: **`wasm_global_new` with a first value of another kind than
   the type**, such as an `i32` for an `i64`, gives NULL, as `wasm_global_set` already refuses such
   a value. Today it makes the global, and an instance reads the bits of the other kind. The other
   option was to keep it, and then the block needs the kind of the type too.
3. Decided by the user on 2027-01-01: **a start function that deletes an import**, which is a defect
   of today for each kind of import, is corrected here for the globals that have a value. The
   functions and the placeholders stay in `PENDING.md`: the pass has to write in these, as
   `wasm_func_call` needs the instance, so to correct them takes a design of its own. The other
   option was to say in `wasm_c_api.h` that an import has to live until `wasm_instance_new` returns.

## What landed

The four steps, as designed, but for these details:

- Step 4, the start function that deletes a global, came after the sharing, so that its test could
  be seen failing. Only ASan sees it, as the memory that is free still has the old bytes.
- A placeholder that an instance fills gets the store of that instance. It kept the one it was made
  in, which let a global pass the check of the store in the one that does not have its value.
- The envs of the functions and the blocks of the globals are kept in one array, `kept_imports`.
- The suite with multi-module, `wasm-c-api/multi-module`, has only the tests of the globals.

`/code-review medium` found the store of the placeholder, and nothing else. `check.py --slow`,
`--coverage` (96.3% of `src/`, 82.0% of `c/`) and `--sanitize` pass. `accept.py run` passes on its
three interpreters, and on two of them with `--test-gc 97`. Its programs of sgleam are those of the
commit `075023491` of that project, the last one that the patch fits (`PENDING.md`). The fuzzers
were compiled and not run. Windows and AArch64 were not run.

The 16 programs of `tests/programs/run.py`, before and after step 1, in a machine with other work:
in the fast interpreter, 0 to 1.3% fewer instructions, and 0 to 3.6% with multi-module, which the
crate has; in the classic one, the same within 0.3%, and 0 to 1.0% fewer. Over 16 starts of the
stack in the fast one, the cycles of `java.parse` went up 1.6%, 1.3% with the code aligned, and down
0.6% with multi-module. Those of `java.none` and `gleam.sort` stayed within 1.6%.

Left out: a start function that deletes a function or a placeholder, and the reset of `__heap_base`,
both in `PENDING.md`.
