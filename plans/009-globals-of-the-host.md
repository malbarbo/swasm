# Globals of the host

Status: draft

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
- A global of a reference type, which the C API refuses to link, before and after this plan.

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

- A global that the module defines, or an import with a value of its own (a native one, or that of
  the instance of a thread): the address is its place in `global_data`.
- An import linked to another module: the `data` of the global that it is linked to. One that is
  exported again needs no case, since it has the address already.
- An import of the C API: the address that the host gives, in `CApiGlobalImport`, which has only it:
  NULL is an import with no value.

`globals_instantiate` runs before `global_data` is set, so the two change places. `initial_value`
stays, for the constant expressions that read an import, which is constant. An import that is linked
keeps its place in `global_data`, which nothing uses: the loader counts the size before it knows
what is linked.

Those that read the address: `get_global_addr` of the two interpreters, which goes away,
`wasm_runtime_get_export_global_inst`, `wasm_application.c`, `wasm_set_aux_stack`, the reset of
`__heap_base`, and the C API.

**The roots of the GC.** `wasm_global_traverse_gc_rootset` goes through the addresses. Today it reads
the place of an import in its own instance, which has the value of when it was linked: an object that
no global has any more stays alive until that instance ends.

**The instance of a thread** still starts with the values that its parent was made with, and has its
own. A mutable import may be the pointer of the stack of the thread, and two threads that write one
value with no atomic instruction would be a race.

**The value of the host.** A global that `wasm_global_new` makes has a block with a count, as the env
of a function has (`struct wasm_func_env`):

    struct wasm_host_global {
        uint32 ref_cnt;
        wasm_globaltype_t *type;
        wasm_val_t value;
    };

The global, its copies, the refs made from it and the instances that import it count it, and the last
one frees it. So the host may delete the global before the instance, as today. The address that an
instance gets is that of `value.of`, which has the size and the alignment of an `i64`. `wasm_global_t`
has this block, or the instance and the index of the global that it is, and `init` goes away.

`wasm_instance_new` no longer changes the `wasm_global_t` that it gets, but for a placeholder
(`wasm_extern_new_empty`), which has no value and still becomes the one of the instance.

- `wasm_global_get` and `_set` read and write at the address, of the block or of the instance.
- `wasm_global_same` and `wasm_ref_same` compare the address, so a copy is the same global, and so is
  an import that is exported again.
- `wasm_ref_as_global` of a global of the host gives it back. Today it gives NULL before a link, and
  the last instance after it. The test `global_refs_cannot_be_rebuilt_from_a_ref` says so, and
  changes.

**How long an address lives.** An instance counts the blocks of its imports before the start function
runs, as `keep_import_envs` does. A global that an instance exports has its value there, and the
instance lives until its store is deleted, since `wasm_instance_delete` frees nothing. So the global
of an instance of another store is refused, as the link would leave an address with no owner. The
documentation of the C API does not let the objects of two stores meet.

**The type.** An import takes a global only with the same mutability, as the specification says. Today
only the type of the value is compared. It has to be refused now: the module would write in a global
that the host says is constant.

## Steps

Each is a commit, or more, that passes the checks.

1. The address in `WASMGlobalInstance`, in the runtime, the two interpreters and the C API. The only
   thing that changes is the roots of the GC, with a test in which an object that a linked global no
   longer has is freed. Measured with `tests/programs/run.py` in the two interpreters and in the
   crate, and `examples/speed.rs`.
2. The C API refuses an import with another mutability, with its test.
3. The block of the host, the sharing, the identity and the refs. The tests are in
   `tests/unit/wasm-c-api/base`: each row of the table of "The problem", with each of the four types,
   and with the two interpreters; two imports of one module with the same global; a global deleted
   before its instances, and the instances before it; an instance that fails after the link, in its
   start function, whose writes stay and which leaves no count; a global of another store; each
   allocation that fails; and the same and the refs of a copy, an export and an import that is
   exported again. Also in a build with multi-module.

Each step changes the docs that it makes untrue. Step 3 deletes the item of `PENDING.md`.

At the end, besides the checks of `AGENTS.md`: `accept.py run --test-gc 97`, as the roots of the GC
change.
