# Calls between instances with no native stack

Status: reviewed

On 2026-12-30 the user put it off until a program needs the depth: a recursion that deep
between instances is rare and ends today with a clean `StackOverflow`, and the plan makes
these calls slower in the crate and changes the center of both interpreters. Decisions 3
and 4 are to be asked then.

The user decided on 2026-12-30 the first two decisions of the last section. The third led
to plan 005, which takes the thread manager out of the crate. What it changes here was
then written into this plan, and a second subagent checked those parts against the code
of plan 005, by reading. Because of it step 1 makes a unit suite with multi-module and the
thread manager, as no build of the tests has both; there are tests for a stop with frames
that wait; the order of the loop holds in every build; and the times of decision 3 come
from one program.

A subagent checked it against the code, and with a second prototype, of both
interpreters, which it ran against the code of today. Because of it the frame that waits
is found from the top of the stack; an exception is looked at before the end of the
thread; a trap ends the loop at once, and the call stack reads the `ip` of a frame that
waits; the limit of the meter is of one entry of the host; the builds with no
multi-module and the signal of a bad access have their rules; the steps have an order in
which each commit passes, and there are tests for what was wrong in the first prototype.

Read in the code and not run: the failure to create the singleton, the limits of the
auxiliary stack in a thread that a module made, the meter after a signal, and the stack
that `linked_throws.wast` has. The unit tests, `tests/api` and the runs of the suites
other than `gc-multi-module` came before the last change of the second prototype, the
test of the exception with no lock.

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

The first prototype, the one of the table, changes the fast interpreter only. It passed
the 101 tests of `tests/api`, `fast-gc-multi-module` (also with `--test-gc 7`) and
`fast-multi-module-try-table`. Its first form failed a test of the `stopper`, which
gave the rule of "The exception goes with the instance". The review ran more on it, and
four things are wrong there: a crash, an exception that is not caught, a trap with no
offsets in its frames, and a meter that never ends ("The loop", "What else changes").

The second prototype has the design below in both interpreters. It passed all the unit
tests of both (769 and 502); the 101 of `tests/api`; the runs `gc-multi-module`,
`multi-module-try-table`, `multi-memory` and `threads` of both, and `classic-gc` and
`classic-exception-handling`; `gc-multi-module` with `--test-gc 7`; and cases of its
own with ASan and UBSan. A `stopper` came 100,000 times to a loop of calls between two
instances: no stop was lost, and no text stayed in an instance, as in the first
prototype and today. Its times, from other runs than those of the table, in ns for a
call to another instance and its loop:

| | today | second prototype |
| --- | --- | --- |
| the crate | 52.5 | 44.9 |
| fast, with the thread manager | 32 | 28 |
| classic, with the thread manager | 37 | 33 |
| fast, without it | 10.5 | 13.2 |
| classic, without it | 14.6 | 17.6 |

- Without the thread manager there is no lock to save, and these calls get slower.
- **The crate has no thread manager since plan 005**, so the first row is not of the crate
  of today. There a call and its loop take from 9.7 to 10.4 ns, and took from 11.3 to
  12.1 ns with the first prototype of this plan (both with prototypes of plan 005, four
  runs in turns).
- `fib(35)` took from 158 to 166 ms before and from 159 to 169 ms after in the fast
  interpreter, and from 285 to 289 ms and from 295 to 305 ms in the classic one.
- No jump of the dispatch of the classic interpreter has a load from `(%rsp)` in the
  four instructions before it, as today.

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
that ended, in this order:

1. **A callee was left** in the `ExecEnv`: it is the next to run, and the current frame
   waits for it. The fields change their names, as they are not only for tail calls.
2. **There is an exception that a handler may take**: one of wasm that the `ExecEnv`
   holds, or the text `exception thrown by stdc++`, which `wasm_take_exception` knows.
   The frame that waits resumes with it. That frame is the first, from the top of the
   stack, that is of a wasm function and has no `ip`, or the one of the entry.
3. **There is another exception**, a trap: no handler takes it, so the loop ends. The
   frames stay for the call stack.
4. **The thread has to end** (`WASM_SUSPEND_FLAG_TERMINATE`): the loop ends. The
   interpreter returns with no exception in this case, so without this test a stop
   would look like the return of the callee.
5. **It returned**: the frame at the top is the one that waits. It resumes, or the loop
   ends if it is the frame of the entry.

The loop does not keep the frame that it resumed to look for the next from it. That
frame may have returned to its caller, inside the instance, and another one is then in
its place. In the first prototype, a function that calls one that resumed, then calls
the host and throws, ended the process with a signal.

With no thread manager a stop sets only the flag, and an exception does not set it. The
order still holds: with 4 before 2, a stop that comes with an exception of wasm would end
with the text of that exception, and not `stopped`. `wasm_interp_report_stop` writes
`stopped` after the loop ends, in the instance of the entry. If that entry is under a
function of the host, the outer loop sees the text, as that of a trap.

The exception comes before the end of the thread because, with the thread manager,
`wasm_set_exception` also sets the flag, in the first `ExecEnv` of the instance that it
finds. That is the one that runs, or the singleton. The first prototype tested the flag
first: a `try` of an instance in the middle did not catch the exception of `stdc++` that
the instance of the entry raised. For the same reason `wasm_take_exception` clears the
exception of the `ExecEnv` that runs, and not of the one that it finds by the instance:
with the flag left there, that call ended with no error and a result of 0.

An exception of wasm leaves its frames before it gets to the loop, so the search is of
one or two frames. A trap has no search. Only the text of `stdc++` can pass the same
frames again, once for each instance with no tag.

A text that comes from another thread after the test of 2 and 3 is not lost: the change
of instance takes it along, and the frame that resumes looks for it, with the lock. So
the test in the loop reads the first byte with no lock, as `wasm_get_exception` does
today. With the lock there, the gain went away in the crate of then, which had the thread
manager (55.0 ns). Without the thread manager there is no lock.

### The frame that waits

It has `ip == NULL` and its address in `import_call_ip`, as today, written in the
opposite order. This is what makes the callee return, a tail call leave and an
exception stop at this frame, with no new test in those paths, and what the collector
already reads. A native function also has `ip == NULL`, and its frame never waits.
`import_call_ip` has to exist without GC too. The instance is
`frame->function->module_inst`.

To resume is an entry of `wasm_interp_call_func_bytecode` with no function, in the
`WASM_OP_IMPDEP` that the entry already runs. It goes to the code that is after a call
to an import today: it updates the size of the memory, takes an exception to the
handler or fails, and checks the suspend flags.

`wasm_interp_create_call_stack` reads `import_call_ip` when a frame of a wasm function
has no `ip`, as the collector does. A trap then keeps the offsets of the frames that
wait, with nothing to restore. It also gives those that are 0 today: of the frames
under a function of the host, and of all that wait when a signal ends the call.

In the classic interpreter to resume is `RECOVER_CONTEXT` of the frame. A callee pushes
its results at the `sp` that the frame saved, and `is_return_call` is not needed after a
call to another instance: a tail call leaves the caller of its caller waiting.

### The exception goes with the instance

With the thread manager, `wasm_runtime_terminate` in another thread writes the text of
an exception in the instance that the `ExecEnv` has at that moment. If the loop then
goes to another instance and ends there, the text stays in the first, and the next call
into it fails. So one function changes the instance and moves the text, under the lock
of the cluster, which the thread that writes also holds. It replaces
`wasm_exec_env_restore_module_inst` here. The other callers of that function, for a
start function and for `malloc`, keep it. Without the thread manager, as in the crate,
the text moves too, as that of a trap of the callee, and there is no lock: only the
thread that runs writes it.

### What else changes

- **The auxiliary stack**: the limits are those of `exec_env_singleton` of the
  instance, as today, and those of the entry for the instance of the entry. Today a call
  back into that instance takes those of its singleton, which are of another stack in a
  thread that the module made.
- **A failure to create the singleton** is an exception, as today, in the instance that
  calls and before the change. It is a trap, and ends the loop.
- **The instruction meter**: `instructions_left` is a local that starts from the
  `ExecEnv` at each entry and is never written back. A loop that calls another instance
  would get its whole limit again at each turn and never end, as the first prototype
  showed. What is left goes to a field of its own in the `ExecEnv` when the interpreter
  leaves to the loop: at a call, a return, and an exception that is not caught.
  `instructions_to_execute` does not change, so each entry of the host, also one inside
  another, has the whole limit, as today. `wasm_interp_call_wasm` starts the field, and
  gives the one of the outer entry back. The second prototype used
  `instructions_to_execute` for both, and the loop gave it back. A callee in another
  instance now spends the limit of the entry, and today it has a whole one for itself.
- **The legacy exceptions** of the classic interpreter need no change. What drops
  `caught_exceptions` goes by the address of the block, and the frames that wait are
  below the top of the stack. Cases with `rethrow` and `delegate`, and handlers open in
  300 instances, gave the results of today.
- **`call_wasm_with_hw_bound_check`**, not in the crate: its jump leaves the loop. It
  restores the frame, the instance with its text, and the limits of the auxiliary stack,
  and `tail_callee` is NULL while the interpreter runs. The field of the meter has to be
  restored there too. Its comment names `wasm_interp_call_func_import`, which goes away.
- **A build with no multi-module** has no `run_calls`, and `wasm_interp_call_wasm` calls
  the function itself. The first prototype does not compile there.
- **The error of a recursion with no end** is `wasm operand stack overflow` and not
  `native stack overflow`. Both are `TrapKind::StackOverflow`.

## Steps

Each one ends with `check.py` passing. A test goes in the commit of what makes it pass,
so one that runs on both interpreters waits for the second of them.

1. **The change of instance** that moves the exception, used by the code of today, and
   **`wasm_take_exception`** that clears the `ExecEnv` that runs. Both matter most with
   the thread manager, and since plan 005 no build of the tests has it with multi-module.
   So this step makes a unit suite for both interpreters, with multi-module, exceptions,
   the thread manager and the call stack. In it the text of `stdc++` is raised in the
   instance of the entry and caught in another; and another thread calls
   `wasm_runtime_terminate` during a loop of calls between two instances, again until the
   call ends, and then a call into each instance runs.
2. **The frame that waits**: `import_call_ip` in every build with multi-module, and the
   call stack that reads it, with a unit test of the offsets under a function of the
   host.
3. **The fast interpreter**, with the field of its meter. In `tests/api`, which runs
   only this one: the depth on a thread of 2 MiB; a `stopper` that comes many times to a
   loop of calls, once to each call of the session, and a call into each instance after
   each stop (`one_stop_ends_calls_between_two_instances` does it for one loop); the
   frames of a trap; a collection with references held by frames that wait. In
   `tests/unit/stop`, which has no thread manager, a stop comes to a recursion between two
   instances as that of `fib(70)`, with many frames that wait, and to a loop that catches
   what its callee in the other instance throws. Each is seen failing with the test of the
   flag in the loop, or the order of 2 and 4, broken, or the plan says what else covers it.
4. **The classic interpreter**, with its meter. The old functions go away, and the tests
   of both come in:
   - `tests/spec/gc/linked_calls.wast`: 40,000 calls between two instances by import,
     table and reference, results of several values and types, a tail call in the
     middle, a memory that grows in the callee, a trap, and references held by the
     frames that wait. The harness gives 10 MB of stack: 50,000 calls of the review fit
     there in the classic interpreter, and 60,000 did not. The code of today fails with
     40,000. wasmtime ran the file of the review with the same results, with `-W
     gc=y,function-references=y,max-wasm-stack=100000000,async-stack-size=200000000`.
   - `tests/spec/try-table/linked_throws.wast`: an exception thrown under many
     instances and caught in the first. The runs of `gc/` with multi-module have no
     exceptions, and this one has 128 KB of stack, so far fewer calls.
   - Both names go in the list of `cases_of` in `run.py` that the runs with no
     multi-module leave out.
   - The two cases of a stop of step 3, which this interpreter now passes too.
   - The rest of the suite of step 1: a function that calls one that resumed, then the
     host, and then throws; the offsets of a trap in the instance of the entry, under
     another; the legacy `rethrow` and `delegate` with handlers open in many instances; a
     function of the host that calls wasm again under them, and clears or passes on its
     exception.
   - A suite of the meter with multi-module: a loop of calls to a leaf ends at its
     limit, and a second entry has the whole limit.
5. **The end**: `/code-review` and `/simplify`; `check.py --slow`, `--coverage` and
   `--sanitize`; `accept.py run` on the three interpreters, and with `--test-gc 97`;
   the fuzzers `run` and `run-gc` for an hour each; the speed. `Options::max_wasm_stack`
   says today that these calls take the stack of the thread, and that goes away, as does
   the line of `PENDING.md`.

The fuzzers do not link modules, so they check only that a call inside an instance is
still right.

## The speed

`tests/programs/run.py`, before and after, as `AGENTS.md` says, plus "1M calls between
instances" of `examples/speed.rs`. The step stops if a load of one module gets slower by
more than the noise. A call between instances may get slower only in a build with no
thread manager, the crate among them, and by no more than decision 3 accepts.
`speed.rs` runs only the crate: the classic interpreter and the builds with the thread
manager are timed with a program of their own, over two linked modules.

## Risks

- **A return that is taken for a stop, or the opposite.** The two differ only by the
  flag. The tests of `stop.rs` run many times.
- **A frame that is taken for one that waits.** An assertion says that it is of a wasm
  function and has no `ip`. The tests with assertions and ASan are those of
  `--sanitize`.
- **A long call stack.** A build with no callback for a failed call copies and prints
  each frame, now up to the end of the wasm stack, as for a recursion inside an
  instance. It took 0.2 s for 64 MiB.
- **A call from another thread** sees a frame with `ip == NULL` in the middle of a
  change, as it does today.
- **The registers of the classic interpreter**: the new entry is in `WASM_OP_IMPDEP`,
  which runs once for each entry, but the compiler may still place the code apart.

## Decisions

1. Option 1, against the other two: the user agreed.
2. The limit of 8 MiB (`APP_THREAD_STACK_SIZE_MAX`) stays as an item of `PENDING.md`:
   after this plan it matters only to code that goes through the host many times. The
   user agreed.
3. Open. In a build with no thread manager a call between instances gets slower: in the
   crate by about 1.6 ns over 10 ns, by the first prototype, and by about 2.7 ns in the
   fast interpreter and 3 ns in the classic one, by the second. In
   `examples/speed.rs` the call took about 32 ns before plan 005 and takes about 10 now,
   so with 3 ns more it stays more than twice as fast as before. The proposal is to accept
   up to 3 ns.
4. Open. The meter counts the callee in another instance against the limit of the entry,
   which is what `wasm_export.h` says of the limit, and not what the code does today. The
   crate does not use the meter. The proposal is to accept it.
