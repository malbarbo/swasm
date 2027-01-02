# The offset of each call in a trap

Status: done, 2027-01-01, from 9790c929 to 698525c3

Reviewed, by a subagent, which checked each claim against the code at `fa5d657d` and wrote a
prototype of steps 1 and 2 in a worktree outside the repository, and of steps 3 and 4 in copies of
srepl and sgleam. It ran there: ten tests for what "Tests" lists, against the offsets of wasmparser,
and three changes that they have to catch, each seen failing; `cargo test`; the unit suites
`trap-call-stack`, `lazy-translation`, `multi-module`, `gc`, `exception-handling`,
`many-local-copies` and `stop` in the fast interpreter, with ASan and UBSan; the spec runs
`crate-gc-try-table` and `fast-gc-try-table`; `accept.py` in the fast interpreter, with a check at
each call; the numbers of "The cost"; and the tests of srepl and sgleam.

What changed in the plan: the frame that waits for another instance, whose `ip` is NULL; the
innermost frame, which has to be left out by a rule, as its `ip` can be the end of a call; the
classic interpreter and `create_call_stack`, which are out; where the check of each call goes; the
message of the example; what the new revision of swasm changes in srepl and sgleam; and
"Decisions". Not tried: the page of sgleam with the shared file, `run.py measure`, the
coverage, `--test-gc`, AArch64, Windows and macOS.

## Goal

Each frame of a `Trap` that made a call says where the call is in the module:
`Frame` of the crate gets `offset: Option<usize>`, the offset of the opcode of the call
in the bytes of the module, as wasmtime and V8 give it.

With it a stack overflow of sgleam shows the line of each call. Today this program

    pub type Tree {
      Leaf
      Node(Int, Tree, Tree)
    }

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

shows `at size (tree.gleam)`, and with the plan `at size (tree.gleam:10)`, the line of `let a`. The
call of the line 8 is a tail call, which leaves no frame. With `1 + size(...)` there, the message
is `at size (tree.gleam:8, 10)`.

Not here:

- The offset of the instruction that trapped, in the innermost frame. Its `offset` is `None`, also
  when what failed is a call that had no stack. It would need a position for each instruction that
  can trap.
- The line of a tail call, which leaves no frame.
- The C API and the classic interpreter ("Decisions").

## The problem

The fast interpreter runs a code of its own, `code_compiled`, that the loader writes from the
wasm. `frame->ip` points into it, and nothing says which wasm instruction a place of it came
from. `wasm_interp_copy_callstack`, which the crate uses, gives 0 as `module_offset` and leaves
`func_offset` unset, and the crate reads neither.

sgleam guesses the line from the functions alone (`call_sites.rs` there): it takes the calls of
the caller that could reach the callee, and shows a line only when all of them have the same one.

## What is known

Read in the code, and checked by the prototype:

- A frame that made a call has in `ip` the exact end of the operands of the call:
  `STORE_RETURN_POINT` moves `frame_ip` past them and stores it, for a wasm callee and for an
  import. No other instruction leaves a frame under another one, but for a `memory.grow` that fails,
  if the host has a callback for it that runs wasm. The crate sets none.
- The loader knows that place when it ends the case of the call. What comes after may change the
  offset of the last result (`RETARGET_LAST_RESULT`), or take back what it emitted itself, but not
  the end of the call.
- While a frame waits for a function of another instance, `call_func_of_other_inst` sets its `ip`
  to NULL and keeps the place in `import_call_ip`, as the collector knows. It puts `ip` back before
  it returns, so a trap that goes up to the host has it. An overflow that `catch_overflow` gets
  inside the other instance does not.
- The `ip` of the innermost frame says nothing of a call. It can be an old one, as most instructions
  do not store it. When a call with no parameters and no results does not fit in the stack, it is
  the end of that call, and with parameters it is not. So that frame is left out by its place, and
  not because the search finds nothing.
- The loader has a table of this kind for the collector, `gc_stack_maps`. It lists only the
  instructions with a reference alive, so it does not serve here as it is.
- An offset in `code_compiled` does not change after the last traverse: `relocate_code` copies
  the code as a whole.
- A function is translated at its first call, so one that never runs has no table.
- `load_addr` of `WASMModule` is the start of the bytes. Only its address is used, and `code` of a
  function points into the same bytes.

## Options

1. **A table of the calls in each function, written by the loader.** Each entry has the end of the
   call in the code and its offset in the wasm, 8 bytes. The loop of the interpreter does not
   change. Chosen: it is small, and follows what the stack maps do.
2. **Translate the function again when the stack is copied, and note the calls.** It takes no memory
   in a program that does not fail. But it needs memory when the program has just failed, and the
   lock of the translation, and the second translation has to write the same code, with the same
   hot memory and the same copies of locals.
3. **The offset in the code, after each call.** It needs no search, but each call has to skip it,
   in the path that the interpreter runs most.
4. **The start of the call too, 12 bytes an entry**, as the stack maps have. The innermost frame
   would have an offset when what failed is a call. sgleam does not use that frame.
5. **The classic interpreter**, which keeps the wasm: about 3 times slower.

## The cost

The prototype, in the runner with the features of `accept.py`, multi-module and the copy of the
stack, before and after, the least of 7 runs, in a machine with other work. `All.wasm` of jwonder
has 34.6 MB, 96,459 functions and 428,782 calls, and runs `Exit`. The times moved with the other
work.

| `All.wasm` | instructions | memory |
| --- | --- | --- |
| translated at the first call | 2,441 to 2,456 million (0.6%) | 134.9 to 136.4 MB |
| translated as a whole | 5,166 to 5,256 million (1.8%) | 213.4 to 219.2 MB |

`WASMFunction` gets 16 bytes, which is nearly all the memory of the first row. A program of sgleam
with images has 300 to 420 kB and up to 4,000 calls, so its table takes at most 32 kB.

## Steps

1. `loader: keep the offset of each call`. In the fast interpreter with
   `WASM_ENABLE_COPY_CALL_STACK`, `WASMFunction` gets `call_sites`, an array of
   `{ code_end, offset }`, and its count, for `call`, `call_ref` and `call_indirect`. The loader adds
   an entry at the end of the case of a call, in a traverse that emits, and drops them all in
   `wasm_loader_ctx_reinit`. `finish_translation` hands the array over before it publishes
   `code_compiled`, and the unload and `wasm_loader_ctx_destroy` free it.

   `wasm_interp_copy_callstack` looks for `ip`, or for `import_call_ip` if it is NULL, with a binary
   search for an exact `code_end`, and puts the offset in `module_offset`. `WASM_NO_OFFSET`,
   `UINT32_MAX`, is for the innermost frame, which counts also when `skip_n` skips it, for a native
   function, and in the classic interpreter. `func_offset` gets it always. The function now reads
   the `WASMFunction` of each frame, its table and `load_addr`, which live as long as the module and
   do not change after the function runs, so it stays safe in a signal handler. The comments that
   list what it may read change with it, there, in `wasm_copy_callstack` and in `wasm_export.h`.
2. `crate: give the offset of each call in Frame`.
3. In srepl, `offset` of `Frame` takes the one of swasm, in place of `None`, with the docs and the
   line of `PENDING.md` that say that swasm has none. srepl is at `e1487bb8`, so the new revision
   also brings `Error::Limit`, which its `match` lacks, and another text for a module that is cut,
   which one of its tests reads.
4. In sgleam, `page/offsets.rs`, which reads the line from the offset, serves the terminal too, in a
   place of its own, and `swasm/call_sites.rs` goes, with the `callee` that only it used. It works
   in the REPL: each frame has the name of its program, and a call into another program needs
   nothing more. No snapshot of today changes, as all of them have calls on one line. The item of
   its `PENDING.md` ends. `first_cycle` of `stack_overflow.rs` compares the functions, and each one
   shows once with its lines, as "Decisions" says. With the new revision a tail call to another
   program takes no stack, so the test `tail_calls_between_two_programs_overflow_the_stack` never
   ends, and changes.

Steps 3 and 4 are in other repositories and wait for a push of swasm, as srepl names it by its
revision.

## Tests

- In the crate, each call of a function that calls the same one many times gives the offset that
  wasmparser gives to it, for `call`, `call_ref` and `call_indirect`: with no result, with one that
  is dropped, goes to a local or to the next instruction, and with several; one that ends a block,
  an `if`, a loop or a `try_table`, and one right before a `br`.
- A call of the host and one of another instance, also in an overflow that `catch_overflow` gets
  inside the other instance.
- A function that the loader traverses twice: one with more code than the first buffer takes, such
  as a `br_table` with thousands of targets, and one with the copies of `local.get` of
  `copy_local_gets`. Each was seen to get there.
- The innermost frame has no offset, in an overflow of a function with parameters and of one
  without, and after a call that returned. A tail call leaves the offset of the call of its caller.
- In a debug build, an assertion in `STORE_RETURN_POINT` that the call has an entry, and that the
  wasm has a call there. In the copy of the stack alone it would test nothing in `accept.py`, whose
  programs do not copy it. In the prototype it held for the 825 programs of the three compilers.
- In sgleam, a test with the `size` above, one with `1 + size(...)`, one of a recursion that takes
  one of two calls by its data, and one of two functions that call each other, seen failing first.

## Measurements

"The cost" again with the final code, and `run.py measure`, which should not change, as the loop is
the same.

After steps 1 and 2, the least of 6 runs of the same program, before and after:

| `All.wasm` | instructions | memory |
| --- | --- | --- |
| translated at the first call | 2,441 to 2,460 million (0.8%) | 135.3 to 136.4 MB |
| translated as a whole | 5,168 to 5,266 million (1.9%) | 216.2 to 222.3 MB |

`WASMFunction` gets 8 bytes and not 16, as the count is in a hole of the structure. The 16 programs
of `run.py measure`, with multi-module and the copy of the stack, have the same instructions, but
for the load, which takes 6 million more in the ones of Java, 0.6% of `java.none`. The programs of
`accept.py` need the two options too in a debug build for the assertion of the calls to be there,
and it holds for the 951 of them.

## Decisions

Taken by the user:

- **sgleam looks for the cycle of a recursion in the functions, and shows each function of it once,
  with all the lines of its calls**, such as `at search (tree.gleam:10, 12)`. With the lines alone,
  a recursion that takes one call or the other by its data showed 100 calls in the prototype, and
  with another number only one of the two lines, as the last two calls were equal. The page does
  the same, as it has the same code.
- **The C API and the classic interpreter stay as they are**, and the close of the plan puts a line in
  `PENDING.md`. `create_call_stack`, which they use, gives in `func_offset` the place in
  `code_compiled` in the fast interpreter, which means nothing to who has only the module, and the
  place after the call in the module in the classic one. No project of the user reads it. To
  correct it takes a table in the classic interpreter, a value of `wasm_frame_func_offset` and
  `wasm_frame_module_offset` for no offset, and another way to test where an access out of bounds
  traps, which `trap-call-stack` reads from there.
- **The table is always there in the crate, with no option.** An option would save little, as "The
  cost" says, and give a `Trap` with two forms.
- **`offset` is the one in the module, not in the function**, as wasmtime and the browsers give it
  and srepl has it.

## What landed

The four steps. Step 3 is srepl `e02a9b3` to `70f5bcb`, and step 4 is sgleam `063b6c931` and
`072d1dc38`. What differs from the design:

- `/code-review medium` found three defects of step 1, corrected with it: a build with the copy of
  the stack and no dump did not compile, a module loaded from sections got a part of an address as
  the offset, and the assertion of each call read the bytes of the module, which the host may have
  freed. The loader checks the opcode now, and the call only that it has an entry.
- `call_site_count` is in a hole of `WASMFunction`, so a function takes 8 bytes more, and not 16.
- In srepl, `Error::Limit` ends in `Why::Full`, whose text is now "the runtime can not take the
  module", as the next one can still run.
- sgleam does not look for a period in the functions. A recursion that chooses its calls by its data
  has none, and the last two calls, when equal, hid the others. It shows each function that is
  between two calls of one function, in the outermost recursion. A function with no name shows once
  for each line, as all the ones of a file have the same name. What it still gets wrong is in its
  `PENDING.md`.

`check.py --slow`, `--coverage` (96.3% of `src/`, 82.1% of `c/`) and `--sanitize` pass, and
`accept.py run` on its three interpreters, on two of them also with `--test-gc 97`. The CI passed
on its five systems. The fuzzers were not run.

Left out: the C API and the classic interpreter, in `PENDING.md`.
