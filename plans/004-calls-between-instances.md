# Calls between instances with no native stack

Status: draft

## Goal

A call to a function of another instance takes the stack of the wasm code, as a call
inside an instance does, and not the native stack of the thread. Then a recursion
between two cells of srepl goes as deep as `Options::max_wasm_stack` lets it, on any
thread and on both interpreters.

Not here:

- A call that goes through a function of the host, such as a `try` that calls a
  `funcref`. The frame of the host is on the native stack, and so is what it calls.
- The limit of 8 MiB on the native stack that the runtime uses ("What was measured").

## The problem

`wasm_interp_call_func_bytecode` runs the functions of one instance: its locals have
the instance, the memory and the globals. For a function of another instance it calls
`call_func_of_other_inst`, which calls the interpreter again, in C. Each call that is
open takes a frame of the interpreter on the native stack.

`0b353f2` solved this for the tail calls only: the interpreter returns and leaves the
callee in `ExecEnv.tail_callee`, and a loop in `call_func_of_other_inst` runs it.

## What was measured

On 2026-12-30, on x86-64 with GCC 14.4, over `ec5a80a`, on a machine with other work.
Two modules call each other, one through an import and the other through a table, with
the options of the crate.

| | today | prototype |
| --- | --- | --- |
| calls on a thread of 2 MiB | 3,821 | 699,041 |
| calls on a thread of 8 MiB | 15,739 | 699,041 |
| calls on a thread of 16 MiB | 15,739 | 699,041 |
| a call to another instance and its loop | 53 ns | 44 ns |
| a call in the instance and its loop | 4.0 ns | 3.9 ns |
| `fib(32)` of `examples/speed.rs` | 39.0 ms | 38.4 ms |

- Today a call takes about 530 bytes of native stack. In the prototype it takes 96
  bytes of the wasm stack, and the 64 MiB of the default end first.
- A thread of 16 MiB does no better than one of 8 MiB. `APP_THREAD_STACK_SIZE_MAX` is
  8 MiB, and `posix_thread.c` uses no more than that of a stack.
- A stack overflow across 699,041 calls ends in 30 ms in the prototype.

The prototype changes the fast interpreter only. It passed the 101 tests of
`tests/api`, `fast-gc-multi-module` (also with `--test-gc 7`) and
`fast-multi-module-try-table`. Its first form failed a test of the `stopper`, which
gave the rule of "The exception goes with the instance".

## Options

1. **Leave the interpreter and come back to it** (chosen). What the tail calls do, for
   every call: the interpreter returns, a loop outside it runs the callee, and then
   enters the interpreter again at the frame of the caller. The instance does not
   change while the interpreter runs, so the code of the instructions stays as it is.
2. **Change the instance inside the interpreter.** A call would be cheaper, with no way
   out and in. But the instance, the memory, the globals and the checks of the bounds
   become variables that change across the whole loop. In the classic interpreter one
   more such variable can take `frame_ip` out of its register (`AGENTS.md`). The risk
   is for the speed of all code, and the gain is only for these calls.
3. **More native stack**: a thread with a larger one, or a stack that the crate maps
   for each call. The limit moves and does not go away, a call still takes 530 bytes
   against 96, and the host that chooses the thread would have to know it.

## Design

The names are of the fast interpreter. The classic one has the same structure.

### The loop

`run_calls` takes the place of `call_func_of_other_inst`,
`wasm_interp_call_func_import` and `call_tail_callee`. Only `wasm_interp_call_wasm`
calls it, once for each entry of the host. It keeps the instance that runs, the frame
that waits for the callee, and the limits of the auxiliary stack of the entry. For each
turn it changes the instance, runs the callee or resumes the frame, and looks at how
that ended:

1. **A callee was left** in the `ExecEnv`: it is the next to run, and the current frame
   waits for it. The fields change their names, as they are not only for tail calls.
2. **The thread has to end** (`WASM_SUSPEND_FLAG_TERMINATE`): the loop ends. The
   interpreter returns with no exception in this case, so without this test a stop
   would look like the return of the callee.
3. **There is an exception**: the frame that waited resumes with it. If it is the one
   that has just failed, the next that waits is found by `prev_frame`.
4. **It returned**: the frame at the top is the one that waits. It resumes, or the loop
   ends if it is the frame of the entry.

The search of 3 happens only with an exception, and passes each frame once. In 4 a
search would make a deep recursion that calls a leaf in another instance quadratic.

### The frame that waits

It has `ip == NULL` and its address in `import_call_ip`, as today. This is what makes
the callee return, a tail call leave and an exception stop at this frame, with no new
test in those paths, and what the collector already reads. `import_call_ip` has to
exist without GC too. The instance is `frame->function->module_inst`.

To resume is an entry of `wasm_interp_call_func_bytecode` with no function, in the
`WASM_OP_IMPDEP` that the entry already runs. It goes to the code that is after a call
to an import today: it updates the size of the memory, takes an exception to the
handler or fails, and checks the suspend flags.

### The exception goes with the instance

The `stopper` of another thread writes the text of an exception in the instance that
the `ExecEnv` has at that moment. If the loop then goes to another instance and ends
there, the text stays in the first, and the next call into it fails. So one function
changes the instance and moves the text, under the lock of the cluster, which the
thread that writes also holds. It replaces `wasm_exec_env_restore_module_inst` here.

### What else changes

- **The auxiliary stack**: the limits are those of `exec_env_singleton` of the
  instance, as today, and those of the entry for the instance of the entry.
- **A failure to create the singleton** is an exception, as today. The prototype
  ignores it.
- **The instruction meter**: `instructions_left` is a local that starts from the
  `ExecEnv` at each entry and is never written back. A loop that calls another instance
  would get its whole limit again at each turn and never end. The interpreter writes it
  back when it leaves.
- **The legacy exceptions** of the classic interpreter: `caught_exceptions` has those of
  the frames that wait, which must be there when a frame resumes.
- **`call_wasm_with_hw_bound_check`**, not in the crate: its jump leaves the loop, and
  what it restores has to be checked against the new one.
- **The error of a recursion with no end** is `wasm operand stack overflow` and not
  `native stack overflow`. Both are `TrapKind::StackOverflow`.

## Steps

Each one ends with `check.py` passing.

1. **The tests.** `tests/spec/gc/linked_calls.wast`, with wasmtime as the reference:
   100,000 calls between two instances by import, table and reference; results of
   several values and types; a tail call in the middle; an exception thrown under many
   instances and caught in the first; a trap; a memory that grows in the callee. In
   `tests/api`: the depth on a thread of 2 MiB, a stop and the calls after it, the
   frames of a trap, and a collection with references held by frames that wait. A unit
   test of the meter. They go in the commit of what makes them pass.
2. **The change of instance** that moves the exception, used by the code of today.
3. **The meter** written back when the interpreter leaves.
4. **The fast interpreter.**
5. **The classic interpreter**, and the old functions go away.
6. **The end**: `/code-review` and `/simplify`; `check.py --slow`, `--coverage` and
   `--sanitize`; `accept.py run` on the three interpreters, and with `--test-gc 97`;
   the fuzzers `run` and `run-gc` for an hour each; the speed. `Options::max_wasm_stack`
   says today that these calls take the stack of the thread, and that goes away.

The fuzzers do not link modules, so they check only that a call inside an instance is
still right.

## The speed

`tests/programs/run.py`, before and after, as `AGENTS.md` says, plus the program of
"What was measured". The step stops if a load of one module gets slower by more than
the noise, or a call between instances gets slower than today.

## Risks

- **A return that is taken for a stop, or the opposite.** The two differ only by the
  flag. The tests of `stop.rs` run many times.
- **A call from another thread** sees a frame with `ip == NULL` in the middle of a
  change, as it does today.
- **The registers of the classic interpreter**: the new entry is in `WASM_OP_IMPDEP`,
  which runs once for each entry, but the compiler may still place the code apart.

## Decisions still open

1. Option 1, against the other two.
2. The limit of 8 MiB (`APP_THREAD_STACK_SIZE_MAX`) stays as an item of `PENDING.md`:
   after this plan it matters only to code that goes through the host many times.
