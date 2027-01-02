# A tail call of a function to itself

Status: done, 2027-01-02, from 4a0728c4 to e7ae2076

Reviewed, by a subagent, which checked each claim against the code at `33df20e3` and wrote a
prototype of steps 1 and 2 in a worktree outside the repository, and smaller ones of options 1 and 5
to compare. It ran there: the new tests that "Tests" lists, but for the two to write; ten changes
that break the prototype, of which the tests see all, one only with ASan; 220 modules of random
functions, with the arguments in any order, against wasmtime, the classic interpreter and a debug
build with ASan that collects at each 7th allocation; `cargo test`; the unit suites in both
interpreters, and in the fast one with ASan and UBSan too; the spec runs `fast-gc`,
`fast-gc-try-table`, `fast-gc-multi-module`, `fast-simd`, `fast-multi-module-try-table`,
`fast-multi-memory-try-table`, `crate-gc-try-table` and `classic-gc-try-table`; `accept.py run` in
the fast interpreter and in the crate, with the programs of sgleam from an older build, and with
`--test-gc 97` the ones of sgleam and spython; and the numbers of "Measurements".

What changed in the plan: the chosen option, which was the first; the stop, the collector, the
memory and the exceptions, which need less than the draft said; the limit of parameters; the code
past a branch; the numbers, which are of today's code; what option 5 gives; and "Tests". Not tried:
`--test-gc 97` on the programs of jwonder, which did not end in six minutes, the coverage, the
fuzzers, `fast-threads`, Windows and macOS.

The user approved the plan, to start after plan 010, and asked for the test on a phone. The
prototype ran there, see "On a phone".

## Goal

A function that calls itself in a tail call costs close to what a loop costs in the fast
interpreter. It is how a language without loops, such as Gleam, repeats.

Not here:

- A tail call to another function ("Options", 5).
- The classic interpreter.
- `return_call_ref` and `return_call_indirect`, whose callee is known only when they run.

## The problem

`EXT_OP_RETURN_CALL_WASM` does, also when the callee is the function that runs:

1. `COPY_CALL_PARAMS` copies the arguments past the end of the frame, and a second loop or
   `word_copy` copies them to their place.
2. `FREE_FRAME` and `ALLOC_FRAME` give back the frame and take it again, at the same address.
3. `init_callee_frame` copies the constants, clears the locals, stores the fields of the frame and,
   with more than one memory, loads the hot one again.

For a call to itself the frame, the constants, the function and the memory are the same ones. Only
the arguments that change and the locals have work to do.

## What is known

Read in the code, and checked by the prototype:

- The loader knows where each argument is: the offset stack has the cell of a constant, of a local,
  of a copy of a local that changed since, or of an operand. An argument that is its own parameter
  needs no copy.
- An argument that is a parameter has the type of the one it goes to, or a subtype, and so the same
  cells. Two copies never overlap in part.
- The hot memory of a function does not change while it runs: an access to another one puts it back
  before the next instruction, and `memory.grow` updates its size.
- The collector needs nothing. What can run it stores `frame->ip` first, as in a loop, and the marks
  of the parameters and locals do not change.
- The handlers of a `try_table` come from `ip`, so a call out of one leaves nothing open. The fast
  interpreter refuses the legacy exceptions at load.
- Code past a branch never runs, and there the stack may not have the arguments. The prototype
  without this test read before the start of the offset stack.

On V8 the product below takes 18 ms with the tail call and 14 ms with the loop, and the second
program 12 and 17 ms, so the change belongs here and not in the compiler of Gleam.

## Options

1. **One opcode with the list of the copies**, which the interpreter goes over in a loop.
2. **The copies with the opcodes that exist, then a new one, `EXT_OP_RESTART`**, which clears the
   locals, checks the stop and goes back to the start of the code. Chosen: against option 1 it takes
   1% fewer cycles in the two programs, 4% fewer in `gleam.num` and 7% more in a function that only
   counts, always with fewer instructions, and the interpreter gets no loop. Two copies become one
   instruction, as the ones of `local.set` do.
3. **The code of a `br` to a loop**, with `EXT_OP_COPY_STACK_VALUES`, which copies all to a buffer
   and back. It still needs an opcode to clear the locals. Not tried.
4. **A test in `EXT_OP_RETURN_CALL_WASM`**, `callee == frame->function->u.func`. It adds a test to
   each other tail call, and copies also the arguments that do not change. Not tried.
5. **A faster tail call to any function.** A small version reads up to four arguments to registers
   and writes them to their place, with no copy past the frame. Two functions of four parameters
   that call each other went from 292 to 244 million cycles, where a call to itself goes from 285
   to 172. It does nothing for the seven parameters of the product, and under 3% for the other loads
   of Gleam. It adds to this plan and does not replace it: a line in `PENDING.md`.
6. **A loop from the compiler of Gleam.** It helps one language, loses on V8 in one of the two
   programs, and breaks the clearing of the references that are not used again.

## Steps

1. `loader: emit the callee of a call in a function of its own`. A refactor: what `WASM_OP_CALL`
   and `WASM_OP_RETURN_CALL` emit before the arguments goes to `emit_callee`, as step 2 skips it.
2. `loader: translate a tail call of a function to itself`, 250 lines of C with step 1.
   - **When**: a `return_call` whose callee is the function being translated, not past a branch,
     with at most 64 cells of parameters, in a build with the labels as values. Any other one stays
     as it is. The limit keeps the arrays of the loader small and on the stack.
   - **The arguments** have their types checked first. Then `emit_restart` reads the offset stack.
   - **The copies are parallel**, as in `f(b, a)`. The loader counts how many copies read each
     parameter. It writes first the ones that none reads, which frees others. What is left are
     cycles, and each one saves one parameter in the cells after the arguments.
   - **`EXT_OP_RESTART`** has where the locals start, how many cells they take, and the address of
     the start of the code, which `relocate_code` moves as it does with the one of a loop. It clears
     the locals after the copies, as an argument may come from a local. With reference types and no
     GC a null is not 0: `set_null_locals`, which `init_callee_frame` calls too.
   - **The stop**: `CHECK_SUSPEND_FLAGS` in each turn, as today.
3. `pending:` with option 5.

With `WASM_ENABLE_PERF_PROFILING`, the turns of such a function count as one call, as those of a
loop do.

## Tests

In the prototype, and wasmtime gives the same results:

- `tests/spec/gc/self_tail_calls.wast`, which both interpreters and the crate run: parameters that
  are swapped, that rotate, and that two arguments read, with sizes mixed; arguments from a
  constant, a local, an expression and the value that a parameter had; the locals at 0 and null in
  each turn; references, with an object made in each turn; no parameter; 80 cells of parameters; a
  call in a block, a loop and an `if`; code past a branch; a memory that grows; ten million turns;
  and modules with arguments of the wrong type, which are refused.
- `tests/spec/try-table/self_tail_call_throw.wast`: an exception of a later turn does not reach the
  handler of the one before, and a turn that caught one goes on to the next.
- `lazy-translation`, with `v128` parameters, as no spec run has the GC, SIMD and tail calls.
- The stop is in `stop_test` already: `return_call` there calls itself, and did not end without the
  check.

To write, as only the random modules had them: a function that the loader traverses twice, such as
one with a `br_table` of thousands of targets, and one with the copies of `local.get` of
`copy_local_gets`, in `many-local-copies`.

At the end, `check.py --sanitize`, which sees the read past a branch, and
`accept.py run --test-gc 97`, as the roots of the collector move.

### On a phone

AArch64 is run on a phone with Android, by `adb`, and not only under qemu: the build of the shell
`.#aarch64` is static, and runs there as it is. At the end of the work, with the final code:

1. `cargo test --release --target aarch64-unknown-linux-musl --tests --no-run`, then `adb push` of
   the three executables to a directory of their own in `/data/local/tmp`, run with `TMPDIR` in it.
2. `tests/runner/main.c`, built by the compiler of that shell with `libswasm.a` of the crate
   (`SWASM_SPEC_TEST=1`) and the definitions of `c/crate.txt`. `runtest.py --no-pty --interpreter`
   takes a script that pushes each `.wasm` and calls the runner with `adb shell -T`. The cases are the
   two new ones and `return_call` of the suite.
3. The programs of "Measurements", before and after, on the fastest core (`taskset`).
4. The directory in the phone is removed.

With the prototype, the three cases pass, and one with a wrong value fails. Of the 144 tests of the
crate 140 pass. The other four need what the phone does not have: two read files of the repository,
and two make a hard link, which Android refuses to the shell.

## Measurements

The library of the crate, in the release profile of sgleam, before and after, on one performance
core, the least of 9 runs, less an empty program, in a machine with other work. The loops are the
same programs with the tail call changed by hand, and take the same before and after.

| program | before | after | loop |
| --- | --- | --- | --- |
| 2,000 products of numbers of 1,000 digits, 7 parameters | 277 ms | 180 ms | 174 ms |
| the same, million instructions | 9,264 | 4,308 | 4,156 |
| 10 million turns of a function of 4 parameters | 152 ms | 115 ms | 114 ms |
| the same, million instructions | 4,812 | 3,142 | 3,152 |

The loop is the one that sets only the parameters that change. In the first program, one that sets
all of them takes 218 ms.

`run.py measure --starts 16`, in three builds: the default one, `-falign-functions=64` and
`-falign-labels=32`:

| load | instructions | cycles, in the three builds |
| --- | --- | --- |
| `gleam.num` | 5,593 to 2,443 million | -30%, -31%, -31% |
| `gleam.queens` | 1,751 to 1,564 million | -7%, -7%, -6% |
| `gleam.sort` | 4,498 to 4,289 million | -3%, -3%, -2% |
| `gleam.parse` | 14,595 to 14,239 million | -1%, -1%, -1% |
| `gleam.words` | 5,338 to 5,072 million | 0%, -1%, -1% |

The six loads of Java and the five of Python have the same instructions, to 0.03%, and their cycles
move by at most 1%, up and down, but for one of 2.5% in one of the builds. The numbers of the final
code are in "What landed".

On the phone, the time of the process on the fastest core, the least of 7 runs that take turns, less
an empty program:

| program | before | after | loop, before and after |
| --- | --- | --- | --- |
| 2,000 products, 7 parameters | 1,109 ms | 938 ms | 844 and 889 ms |
| 10 million turns, 4 parameters | 542 ms | 417 ms | 413 and 411 ms |

The loop has the same code in both builds, so its 5% is what a build or the noise moves.

## Decisions

Open, for the user: none.

## What landed

The three steps. What differs from the design:

- The two tests that were left to write are in `many-local-copies`, which has the tail calls now.
  Each one was seen failing with a fault put in the loader that the other tests did not see.
- `/simplify` joined the last copy of a cycle with the loop before it. `/code-review medium` found
  nothing important.

Measured again, on one performance core, the least of 9 runs less an empty program:

| program | before | after | loop |
| --- | --- | --- | --- |
| 2,000 products of numbers of 1,000 digits, 7 parameters | 281 ms | 173 ms | 169 ms |
| the same, million instructions | 9,199 | 4,286 | 4,178 |
| 10 million turns of a function of 4 parameters | 154 ms | 119 ms | 115 ms |
| the same, million instructions | 4,802 | 3,152 | 3,172 |

`run.py measure --starts 16`, in the same three builds, before the change of `/simplify`, which is
only in the loader:

| load | instructions | cycles, in the three builds |
| --- | --- | --- |
| `gleam.num` | 5,653 to 2,425 million | -32%, -32%, -32% |
| `gleam.queens` | 1,784 to 1,593 million | -5%, -5%, -6% |
| `gleam.sort` | 4,590 to 4,373 million | -3%, -1%, 0% |
| `gleam.parse` | 14,817 to 14,440 million | -2%, -1%, 0% |
| `gleam.words` | 5,344 to 5,070 million | -2%, -1%, 0% |

The loads of Java and Python have the same instructions, to 0.1%, and their cycles move by at most
1.4%, up and down.

On the phone, the time of the process on the fastest core, the least of 9 runs less an empty
program. The three cases pass there, the one with a wrong value fails, and the same four of the 144
tests of the crate fail, for what the phone does not have:

| program | before | after | loop, before and after |
| --- | --- | --- | --- |
| 2,000 products, 7 parameters | 1,100 ms | 944 ms | 838 and 888 ms |
| 10 million turns, 4 parameters | 542 ms | 415 ms | 418 and 418 ms |

`check.py --slow`, `--coverage` (96.3% of `src/`, 82.2% of `c/`) and `--sanitize` pass, and
`accept.py run` on its three interpreters, with the programs of sgleam from an older build. With
`--test-gc 97` it passes in the fast interpreter, and in the classic one without the programs of
jwonder. The fuzzers, Windows and macOS were not run.

Left out: a faster tail call to another function, in `PENDING.md`.
