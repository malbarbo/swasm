# Stop the code with a flag, and build the crate with no thread manager

Status: draft

## Goal

The crate builds the C with no thread manager, and `Session::stopper` still ends the
code from any thread, also a loop that asks nothing. A call to a function of another
instance then takes no lock.

The public API of the crate does not change. The thread manager stays in `c/threads/`,
for the builds that turn it on, with its tests.

Not here:

- A stop that wakes a call of WASI that waits, such as a sleep or a read. It ends when
  the call returns, as today: the crate has `WASM_DISABLE_WAKEUP_BLOCKING_OP`.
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
the code, and the doc of `stopper` says to call it again.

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

Not tried: the classic interpreter, a call of WASI that waits, the systems other than
Linux on x86-64, and the fuzzers.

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

It turns on what today depends on the thread manager and is of the stop only:

- `CHECK_SUSPEND_FLAGS` of the two interpreters, and the places that call it. In the
  classic one the wait for `WASM_SUSPEND_FLAG_SUSPEND` stays with the thread manager,
  which has the lock and the condition that it uses.
- **The loader**: the condition of `emit_jump` for a `br` to a loop.
- The test at the end of each turn of `poll_oneoff` in `c/wasi/src/posix.c`. With no
  thread manager it reads the flag, with no lock.

`get_linear_mem_size` stays with the thread manager: with one thread the size changes
only in `memory.grow`, so the interpreters keep it in a local.

### The stop

`wasm_exec_env_stop(exec_env)`, a new function of `c/runtime/wasm_exec_env.c`, sets
`WASM_SUSPEND_FLAG_TERMINATE` with an atomic operation and does nothing else. Any thread
can call it while the `ExecEnv` is alive. Nothing clears the flag: the `ExecEnv` of a
call of the crate is made for that call and goes with it.

The thread that runs writes the text. When `wasm_interp_call_wasm` ends with the flag set
and no exception, it sets the exception `stopped` in its instance. So a call that a
function of the host made fails, and does not look like one that returned. Only a build
with no thread manager does this, since with it the text is already there.

A stop that comes after the last check and before the end makes a call that finished
fail. The crate gives the same answer today, as `Running::end` says that a stop came.

### The crate

- `Running::strike` calls `wasm_exec_env_stop`. The lock of `Running` stays: it keeps the
  `ExecEnv` alive.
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

## Steps

Each one ends with `check.py` passing.

1. **The time of a call to another instance** in `examples/speed.rs`. It was in step 1 of
   plan 004, which loses it.
2. **`WASM_ENABLE_STOP` and `wasm_exec_env_stop`** in the C, with the text at the end of a
   call. A unit suite with the feature and no thread manager, built for each of the two
   interpreters: another thread stops a loop of `br`, of `br_if`, of `br_table`, of calls,
   of tail calls and of a `catch` that goes back; a stop that comes before the call; a call that a function of the
   host made ends with `stopped`; `poll_oneoff` ends; the next call, in another
   `ExecEnv`, runs. Each case is seen failing with its check taken out.
3. **The crate**: `c/crate.txt`, `run.rs`, `ffi.rs` and the docs. In `tests/api/stop.rs`,
   one stop ends a loop that catches overflows, and one ends a loop of calls between two
   instances, with a call into each instance after it. The commit has the times before
   and after.
4. **The end**: `/code-review medium` and `/simplify`; `check.py --slow`, `--coverage` and
   `--sanitize`; `accept.py run` on the three interpreters, and with `--test-gc 97`; the
   fuzzers `run` and `run-gc` for an hour each, and `fast` and `classic` too, as the
   loader changes; the crate in Wine and on AArch64; `tests/programs/run.py`, before and
   after.

Then plan 004 is written again where this one changes it: the text that another thread
writes, the order of the tests in its loop, its times, and its decision about the builds
with no thread manager.

## Risks

- **A loop with no check.** A stop is then lost, as in the first prototype. The unit suite
  has a case for each instruction that can go back, and for each form that the loader
  gives it.
- **A flag that is read out of order.** The flag says only that the code has to end, and
  no other data goes with it.
- **Less of the thread manager is tested**, as the crate no longer has it. What stays is
  the runs `threads` of both interpreters and the unit suites that turn it on.
- **An assertion of the maps of the collector that never ran on the crate.** If one
  fails, it is a defect to fix before this plan ends.

## Decisions still open

1. One stop ends the code, and the docs promise it.
2. Plan 004 waits for this one.
