# Stop the code with a flag, and build the crate with no thread manager

Status: done, on 2026-12-30, from `f88dc5a` to `5c621b4`

The user approved it on 2026-12-30, with its first decision: one stop is enough, and the
docs say so. Plan 004 waits for it, as the user had already chosen.

A subagent checked it against the code, and with a prototype of the whole design, which
it ran in both interpreters, with TSan, ASan and UBSan too. Because of it `strike` sets
the flag before `struck`; `wasm_exec_env_stop` exists only with no thread manager; a
build with shared memory or with no atomic operations is refused; the tests say what has
to break for each to fail; and "Steps" says what changes in plan 004.

Read in the code and not run: the tags of linked instances, the `malloc` of a module, the
exit code of WASI, the C API, and a second call in an `ExecEnv` that was stopped.

## Goal

The crate builds the C with no thread manager, and `Session::stopper` still ends the
code from any thread, also a loop that asks nothing. A call to a function of another
instance then takes no lock.

The public API of the crate does not change. The thread manager stays in `c/threads/`,
for the builds that turn it on, with its tests.

Not here:

- A stop that wakes a call of WASI that waits, such as a read of a pipe. It ends when
  the call returns, as today: the crate has `WASM_DISABLE_WAKEUP_BLOCKING_OP`. A sleep
  and a `poll_oneoff` are not of these: they wait in slices of a second (`POLL_SLICE`),
  and look for a stop after each one, today and with this plan.
- A stop of a start function that does not ask, which runs in an `ExecEnv` of its own.
- The recursion between instances, which is `plans/004-calls-between-instances.md`.

## The problem

`c/crate.txt` turns on `WASM_ENABLE_THREAD_MGR` for one reason, in its comment: only
with it does a loop see a stop of another thread. No module of the crate has threads:
it has no shared memory, no `lib_pthread` and no WASI threads. Of the programs that use
the crate, srepl gives its `stopper` to sgleam, whose Ctrl-C comes from a thread of its
own. None of them needs more of the thread manager than that.

What it costs is in each change of instance, which takes the lock of the cluster, and in
each exception, which looks for the `ExecEnv` of the instance under the locks of all the
clusters. It also makes the stop harder: the other thread writes the text of an exception
in the instance that the `ExecEnv` has at that moment, and `wasm_set_exception` marks and
clears the same flag that the stop uses. So a stop can be cleared with an exception of
the code. In the crate only `overflow_of` clears one while the code runs, and it sets
the stop again, so one stop is already enough there: the tests of a single stop that
step 3 adds pass on the code of today. The doc of `stopper` still says to call it again.

## What was measured

On 2026-12-30, on x86-64 with GCC 14.4, over `897f5a5`, whose C is that of `ec5a80a`, on
a machine with other work. The options are those of the crate, with the fast
interpreter. Lowest and highest of four runs, taken in turns:

| | today | no thread manager | and the first prototype of plan 004 |
| --- | --- | --- | --- |
| a call to another instance and its loop | 52.5 to 53.5 ns | 9.7 to 10.4 ns | 11.3 to 12.1 ns |
| a call in the instance and its loop | 3.8 to 3.9 ns | 3.8 ns | 3.7 to 3.8 ns |
| `fib(32)` of `examples/speed.rs` | 37.9 to 38.6 ms | 37.2 to 37.8 ms | 36.8 to 37.6 ms |

The prototype of the second column passes the tests of `tests/api`. After these times it
got the text of the design below, which the thread that runs writes, and it then passed
the same tests, one more of a single stop to a loop that catches overflows, and the run
`crate-gc-try-table`; the call to another instance took from 9.8 to 10.0 ns.

Its first form hung in four tests of the stop. With no thread manager the loader writes
a `br` to a loop as a jump that checks nothing ("The loader").

The review made a second prototype, of the whole design: both interpreters, the feature,
the loader, `posix.c` and the crate. It passed the unit suites of both interpreters (769
and 502), all the default runs of the suites with `crate-gc-try-table`, `tests/api` with
glibc and with musl, and the fuzzers `run` and `run-gc` for a minute each, which now
check the maps of the collector. A program in C stopped 38 forms of loops, calls and
throws in each interpreter, between instances and under a function of the host too, with
one stop for each run. No stop was lost and no call gave a value. TSan, ASan and UBSan
found nothing in it.

With each check taken out alone, in both interpreters, the loops of `br`, `br_if`,
`br_table`, `br_on_*`, `throw` and `throw_ref` never ended, so those checks are all
needed and no way back lacks one. The legacy `catch`, `rethrow` and `delegate` go back
only with a `br`. Four things of the first form of this plan were wrong, and are changed
below: the order of the two stores of `strike`, a stop in a build with the thread
manager, `atomic.wait`, and what the tests can show.

In another program, with a callee that does nothing, a call to another instance and its
loop took from 30.4 to 31.1 ns today and from 8.4 to 8.6 ns in this prototype, and
`fib(32)` from 37.6 to 39.0 ms and from 37.9 to 38.5 ms (four runs in turns).

Not tried: the systems other than Linux on x86-64, the fuzzers of the loader, and the
speed of the classic interpreter.

## Options

1. **A flag that the code checks, apart from the thread manager** (chosen). The flag and
   its checks exist: `suspend_flags` is in every `ExecEnv`, and the interpreters read it
   at each branch and call. They get a feature of their own.
2. **Keep the thread manager and take its locks out of the change of instance.** The lock
   is what lets another thread write in the instance of an `ExecEnv`. Without it the stop
   has to be a flag anyway, and then nothing in the crate uses the rest.
3. **Check the flag in every build.** One feature less, but a build with no stop would pay
   for the checks and lose the plain jump of a `br` to a loop.
4. **Stop by the instruction meter.** It ends the code after a count and not when the user
   asks, and it costs more for each instruction.

## Design

### The feature

`WASM_ENABLE_STOP`, in `c/config.h`, is 1 by default with the thread manager and 0
without it. A build with the thread manager and with it at 0 is an error. `c/crate.txt`
has it in place of `WASM_ENABLE_THREAD_MGR`, and `cmake/runtime.cmake` takes
`SWASM_BUILD_STOP`.

With the feature and no thread manager, two more builds are errors:

- **With no atomic operations** (`WASM_SUSPEND_FLAGS_IS_ATOMIC` at 0): the flag then
  needs `wait_lock`, which only the thread manager has.
- **With shared memory**: `wasm_runtime_atomic_wait` looks for a stop only with the
  thread manager, and has no `ExecEnv` to look at. In the prototype, a stop did not end
  a `memory.atomic.wait32` with no limit.

It turns on what today depends on the thread manager and is of the stop only:

- `CHECK_SUSPEND_FLAGS` of the two interpreters. The macro is already empty without the
  feature, so the `#if` around many of its uses goes away. In the classic one the wait
  for `WASM_SUSPEND_FLAG_SUSPEND` stays with the thread manager, which has the lock and
  the condition that it uses.
- **The loader**: the condition of `emit_jump` for a `br` to a loop.
- The test at the end of each turn of `poll_oneoff` in `c/wasi/src/posix.c`. With no
  thread manager it reads the flag, with no lock. The file knows the `ExecEnv` only by
  `thread_manager.h`, so it includes `wasm_exec_env.h`. Without this test a sleep of an
  hour goes on for the hour, and nothing in the tests of today shows it.

`get_linear_mem_size` stays with the thread manager: with one thread the size changes
only in `memory.grow`, so the interpreters keep it in a local.

### The stop

`wasm_exec_env_stop(exec_env)`, a new function of `c/runtime/wasm_exec_env.c`, sets
`WASM_SUSPEND_FLAG_TERMINATE` with an atomic operation and does nothing else. Any thread
can call it while the `ExecEnv` is alive. It exists only with the feature and no thread
manager. With the thread manager a flag with no text is the end of a thread that was
cancelled, and its call looks like one that returned: there, a prototype of this function
made a stopped call succeed with a value that nobody wrote. The stop of those builds is
still `wasm_runtime_terminate`.

Nothing clears the flag: the `ExecEnv` of a call of the crate is made for that call and
goes with it. An `ExecEnv` that was stopped runs no more code of wasm, and the comment of
the function says so. It matters to who keeps one: `wasm_application.c` and the C API run
every call in the singleton of the instance, so a stop of that one is for good. Neither
stops anything today.

`wasm_runtime_terminate` does not use the flag in a build with no thread manager. It gets
an instance, which does not say what `ExecEnv` runs, and it only writes a text that a
loop does not look at, as today. Its doc in `wasm_export.h` gets a sentence that says
that it needs the thread manager.

The thread that runs writes the text. When `wasm_interp_call_wasm` ends with the flag set
and no exception, it sets the exception `stopped` in its instance. This is at `output`,
before it looks for an exception to decide whether to copy the results. So a call that a
function of the host made fails, and does not look like one that returned. A stop inside
a call to another instance needs no more: the caller looks at the flag right after the
call, before it uses the result.

A stop that comes after the last check and before the end makes a call that finished
fail. The crate gives the same answer today, as `Running::end` says that a stop came.

### The crate

- `Running::strike` calls `wasm_exec_env_stop`, and that flag is all that says that a stop
  came: `overflow_of` and `Running::end` ask it with `wasm_exec_env_is_stopped`. The plan
  had kept `struck`, a second flag of the crate. The two could be seen in the wrong order:
  with `struck` first, `overflow_of` answered "no overflow" and the code went on as if the
  function had returned, in two of three runs of 60,000 stops. `/simplify` took `struck`
  out, so there is no order to get wrong.
- The lock of `Running` stays: it keeps the `ExecEnv` alive. The comments of `Running` and
  `RunningEnv`, which speak of the locks of the C, change.
- `overflow_of` clears the exception with `wasm_runtime_clear_exception`, which now does
  not touch the flag, and does not set the stop again. It still gives no overflow if a
  stop came.
- The docs of `Session::stopper` and `Program::stopper` say today to call it again until
  the code ends. One call is enough, and they say so.

### What changes with no thread manager

- `wasm_exec_env_set_module_inst` and `wasm_set_exception` take no lock and look for no
  `ExecEnv`. `exception_lock` is nothing.
- `wasm_is_same_tag` compares the instances of the tags and not their definitions. The
  difference is for the instance of a thread, which does not share those that it links.
- `execute_malloc_function` and `execute_free_function` make an `ExecEnv` when the caller
  gives none, and do not look for one. The crate does not call the `malloc` of a module.
- `WASM_CHECK_GC_STACK_MAPS` is on in the builds with assertions, so the fuzzers, which
  take `c/crate.txt`, also check the maps of the collector.
- The runner has `--timeout` only with the thread manager. Nothing uses it over the
  library of the crate.
- The runner over the library of the crate leaves the memory to the end of the process
  (`LEAVE_TEARDOWN_TO_EXIT`), as in the other builds with no thread manager. So
  `crate-gc-try-table` no longer takes the instances down, and `cargo test` still does.

## Steps

Each one ends with `check.py` passing.

1. **The time of a call to another instance** in `examples/speed.rs`. It was in step 1 of
   plan 004, which loses it.
2. **`WASM_ENABLE_STOP` and `wasm_exec_env_stop`** in the C, with the text at the end of a
   call. The crate still has the thread manager. A unit suite with the feature and no
   thread manager, built for each of the two interpreters, with GC, exceptions, tail
   calls and multi-module. Another thread stops, once:
   - a loop of `br` with no value, with one of 32 and of 64 bits, and with two; of
     `br_if`, plain, fused with a comparison, and with a value; of `br_table`, also with a
     depth over 255, which the classic interpreter runs with another instruction; of
     `br_on_null`, `br_on_non_null`, `br_on_cast` and `br_on_cast_fail`, to an abstract
     type and to one of the module;
   - a `throw` and a `throw_ref` whose `catch` is the loop, and one that a callee throws;
   - calls with no loop: a recursion as that of `fib(70)`, and tail calls, direct, by a
     table and by a reference;
   - a loop in another instance, and tail calls between two.

   And: a stop that comes before the call; a call that a function of the host made ends
   with `stopped`, and its result is not written; a second call in the same `ExecEnv`
   fails; the next one, in another `ExecEnv`, runs. The legacy `catch` needs a build of
   the classic interpreter with no GC.

   `libc-wasi/poll-single`, which has no thread manager, gets the feature and a stop of a
   long `poll_oneoff`, with a signal that ends the slice.

   Each loop is seen failing with its check taken out. Most calls have two checks, at the
   instruction and at the frame of the callee, and end with either, so they are seen
   failing with both taken out. In the fast interpreter a direct call inside the module
   has only the second.
3. **The crate**: `c/crate.txt`, `run.rs`, `ffi.rs` and the docs. In `tests/api/stop.rs`:
   - one stop ends a loop that catches overflows, and `try` never answers 0 for a
     recursion with no end. It has a stack of 64 KiB and hundreds of stops: with the
     default stack, eight stops passed on code that loses one, and with 64 KiB fewer than
     a hundred found it;
   - one stop ends a loop of calls between two instances, with a call into each instance
     after it;
   - one stop ends a sleep of a minute in a few seconds.

   All of them pass on the code of today, so each is seen failing on code broken on
   purpose: an `overflow_of` that clears the flag, a `strike` that does not set it, and
   `posix.c` with no test of it. The commit has the times before and after.
4. **The end**: `/code-review medium` and `/simplify`; `check.py --slow`, `--coverage` and
   `--sanitize`; `accept.py run` on the three interpreters, and with `--test-gc 97`; the
   fuzzers `run` and `run-gc` for an hour each, and `fast` and `classic` too, as the
   loader changes; the crate in Wine and on AArch64; `tests/programs/run.py`, before and
   after.

Then plan 004 is written again where this one changes it:

- In the crate no other thread writes a text, and an exception does not set the flag. The
  function that moves the text under the lock, the `wasm_take_exception` that clears the
  `ExecEnv` that runs, and the reason to look at an exception before the flag are then
  only for the builds with the thread manager.
- A stop has no text while the loop of 004 runs: it is written after the loop ends.
- The crate becomes a build with no thread manager, where 004 makes these calls slower
  and not faster (about 1.6 ns, in the table above). Its decision 3 says that the crate
  always has the thread manager, and its speed step stops if these calls get slower in
  the crate. Both have to change, or 004 stops there.

## Risks

- **A loop with no check.** A stop is then lost, as in the first prototype. The unit suite
  has a case for each instruction that can go back, and for each form that the loader
  gives it. An instruction that works on much memory, such as `memory.fill`, does not
  look at the flag, as today: it ends by itself.
- **A flag that is read out of order.** The flag says only that the code has to end, and
  no other data goes with it.
- **An `ExecEnv` that is used again.** `PENDING.md` has the idea of one stack for all the
  calls of a session. With this plan that needs a way to clear the flag that does not
  lose a stop of the next call.
- **Less of the thread manager is tested**, as the crate no longer has it. What stays is
  the runs `threads` of both interpreters and the unit suites that turn it on.
- **An assertion of the maps of the collector that never ran on the crate.** If one
  fails, it is a defect to fix before this plan ends.

## What landed

The crate builds the C with `WASM_ENABLE_STOP` and no thread manager. `strike` sets a
flag of the `ExecEnv`, which nothing clears, so one call of a `stopper` ends the code,
and the docs say so. `examples/speed.rs` times a call between instances: a million of
them went from 31.7 to 32.3 ms to 9.6 to 10.4 ms.

`/simplify` took `struck` out of the crate, and put the question and the text of a stop
in one function each, for all the builds.

The suite `tests/unit/stop` runs in both interpreters, and its part of the legacy
exceptions in the classic one. After the last change of the code, each check was taken
out again. The suite hangs without any one of the checks of a loop, a `throw` or the
loader. The checks at a call and at the frame of the callee cover each other, as "Steps"
says: with both out, the test of that kind of call hangs. Two are not shown to be needed:
the one after a function of the host or of another instance returns, in the fast
interpreter, and the one at a direct call there, as the frame of the callee has its own.
Those after an `atomic.wait` are not in these builds, which have no shared memory.

`check.py --slow`, `--coverage` and `--sanitize` pass, as do `accept.py run` on the three
interpreters, with `--test-gc 97` on the two that take it, and the crate in Wine. On
AArch64 one test fails, from a defect of qemu (`bugs/qemu-empty-vector-offset`). In
`tests/programs/run.py` the instructions of the two interpreters are the same as before,
and those of the crate grow by 0.04% at most.

The fuzzers `run` and `run-gc` ran for an hour each, with 4.9 and 5.5 million modules and
no finding. `fast` ran for 13 minutes, with 42.7 million modules and no finding, and
`classic` did not run: the user stopped them, as the fuzzers are now only for campaigns
that the user asks for.

Left in `PENDING.md`: with the thread manager, to clear an exception still clears a stop.
