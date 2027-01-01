# The offset of each call in a trap

Status: draft

## Goal

Each frame of a `Trap` that made a call says where the call is in the module:
`Frame` of the crate gets `offset: Option<usize>`, the offset of the opcode of the call
in the bytes of the module, as wasmtime and V8 give it.

With it a stack overflow of sgleam shows the line of each call. Today this program

    pub fn size(t: Tree) -> Int {
      case t {
        Leaf -> size(Node(1, Leaf, Leaf))
        Node(_, l, r) -> {
          let a = size(l)
          let b = size(r)
          1 + a + b
        }
      }
    }

shows `at size (tree.gleam)`, and with the plan `at size (tree.gleam:9)`, or the line of the
call that repeats.

Not here:

- The offset of the instruction that trapped, in the frame on the top. It has no call, so its
  `offset` is `None`. It would need a position for each instruction that can trap.
- The line of a tail call, which leaves no frame.

## The problem

The fast interpreter runs a code of its own, `code_compiled`, that the loader writes from the
wasm. `frame->ip` points into it, and nothing says which wasm instruction a place of it came
from. `wasm_interp_copy_callstack` gives 0 as `module_offset` and leaves `func_offset` unset, and
the crate reads neither. `create_call_stack`, for the C API, gives the offset in
`code_compiled`, which means nothing to who has only the module.

sgleam guesses the line from the functions alone (`call_sites.rs` there): it takes the calls of
the caller that could reach the callee, and shows a line only when all of them have the same one.

## What is known

Read in the code, at `bf223e1c`:

- A frame that made a call has in `ip` the place after the call: `STORE_RETURN_POINT` moves
  `frame_ip` past its operands and stores it, for a wasm callee and for an import.
- The loader already has a table of this kind for the collector: `gc_stack_maps` of
  `WASMFunction`, with the span of an instruction in `code_compiled` in the fast interpreter and
  in `code` in the classic one. It lists only the instructions with a reference alive, so it
  does not serve here as it is.
- An offset in `code_compiled` does not change after the last traverse: `relocate_code` copies
  the code as a whole.
- A function is translated at its first call, so one that never runs would have no table.
- `load_addr` of `WASMModule` is the start of the bytes, which the crate keeps with the module.

Measured with `wasm-tools print` on two programs of the Gleam compiler:

| program | bytes | functions | `call`, `call_ref` and `call_indirect` |
| --- | --- | --- | --- |
| `gleam/function_test` | 4,723 | 37 | 61 |
| `gleam/string_tree` | 106,771 | 161 | 312 |

With 8 bytes for each call, the second one takes at most 2.5 kB. The time of the load was not
measured.

## Options

1. **A table of the calls in each function, written by the loader.** Each entry has the end of the
   call in the code and its offset in the wasm, 8 bytes. The loop of the interpreter does not
   change. Chosen: it is small, and follows what the stack maps do.
2. **Translate the function again when the stack is copied, and note the calls.** It takes no memory
   in a program that does not fail. But it needs memory when the program has just failed, and the
   lock of the translation, and the second translation has to write the same code, with the same
   hot memory and the same copies of locals. 2.5 kB do not pay for this.
3. **The offset in the code, after each call.** It needs no search, but each call has to skip it,
   in the path that the interpreter runs most.
4. **The classic interpreter**, which keeps the wasm: about 3 times slower.

## Steps

1. `loader: keep the offset of each call`. `WASMFunction` gets `call_sites`, an array of
   `{ code_end, wasm_offset }`, and its count, for `call`, `call_ref` and `call_indirect`. The
   loader adds an entry when it ends the operands of a call, in the traverse that emits, and
   drops them all in `wasm_loader_ctx_reinit`. `finish_translation` hands the array over before it
   publishes `code_compiled`, and the unload frees it. The classic interpreter gets the same table
   with the ends in `code`. It is there only with `WASM_ENABLE_DUMP_CALL_STACK` or
   `WASM_ENABLE_COPY_CALL_STACK`.
2. `loader: give the offset of a call in the copy of the stack`. `wasm_interp_copy_callstack` and
   `create_call_stack` look for `ip` in the table, with a binary search for an exact `code_end`.
   `module_offset` is the offset in the module and `func_offset` the one in the function. A frame
   with no entry gets a value that no call has, so that it is not taken for the offset 0. The
   comment in the first one that lists the pointers it may read changes with it.
3. `crate: give the offset of each call in Frame`.
4. In srepl, `offset` of `Frame` takes the one of swasm, in place of `None`.
5. In sgleam, `page/offsets.rs`, which reads the line from the offset, serves the terminal too, and
   `swasm/call_sites.rs` goes. The snapshots of a stack overflow with calls on two lines change,
   and the item of its `PENDING.md` ends.

Steps 4 and 5 are in other repositories and wait for a push of swasm, as both name it by
its revision.

## Tests

- In the crate, a function with two calls to the same one, in both orders, gives the offset that
  wasmparser gives to each call. The same for `call_ref`, `call_indirect`, and a call of an
  import, of an instance and of the host.
- A call with no result, with one that is dropped, with one that goes to a local and with several;
  a call that ends a block, and one right before a `br`, where the loader joins instructions or
  takes back some of the code.
- A function that the loader traverses more than once: one larger than the first buffer, and one
  with the copies of `local.get` of `copy_local_gets`.
- The top frame, and the one that only tail calls, have no offset.
- In a debug build, an assertion that each frame that made a call has an entry, as
  `WASM_CHECK_GC_STACK_MAPS` does for the maps, run with `accept.py` over the programs of the
  three compilers.
- In sgleam, a test with the `size` above, seen failing first.

## Measurements

Before and after, with the same build: the time and the memory of the load of the largest programs
of `tests/programs`, translated as a whole and at the first call, and `run.py measure`, which
should not change, as the loop is the same.

## Decisions

Open, for the user:

1. **`offset` is the one in the module, not in the function.** Recommended: srepl has it
   so, and wasmtime and the browsers give it so.
2. **The table is always there in the crate, with no option.** Recommended: an option would save a few
   kB and give a `Trap` with two forms.
