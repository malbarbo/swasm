# The calls at the middle of the stack in a stack overflow

Status: draft

## Goal

The `Trap` of a stack overflow says also which calls were at the middle of the stack, and not only
the 1,024 innermost ones. The recursion that does not end is there, and a program that shows the
error can name it.

Today, in sgleam, this program

    pub fn wrong(items: List(Int)) -> Int {
      sum(items) + wrong(items)
    }

with a `sum` that is a correct recursion, not a tail one, shows `at sum` when the list has 3,000
items and the stack runs out inside `sum`: the 1,024 calls that it gets are all of `sum`. With the
plan it shows `at wrong`.

Not here:

- The browser, which gives only the innermost calls, at most 1,000 in Chromium by srepl and 128 in
  Firefox. There sgleam keeps the rule of today.
- The C API and the classic interpreter, which gets what comes for free and no test of its own.

## The problem

`record_failed_call` of `src/run.rs` copies the 1,024 innermost calls (`MAX_FRAMES`). sgleam takes
the recursion to show from them, in `recursion` of `engine/src/webassembly/stack_overflow.rs`: the
last group of functions that repeats or, when the calls reach the first one, the group with the
most calls. Both are guesses, and they fail in three cases:

- a correct recursion with more calls than the limit, as above;
- calls that were cut at a function that appears once, which look like the whole stack;
- a whole stack in which a correct recursion has more calls than the endless one, whose frames are
  larger.

It also leaves out the line of the last call of each function, as that call may be out of the
recursion, and a helper that goes twice through the functions of the recursion still shows its line.

## What is known

Read in the code, not tried:

- The frames of an `ExecEnv` are in one block, `wasm_stack`, from `bottom` to `top`, which grows up.
  The frames of the calls to another instance are in it too. So the middle in bytes is
  `bottom + (top - bottom) / 2`, and the frame that has it is found by following `prev_frame`.
- `wasm_copy_callstack` takes `skip_n`, the number of innermost frames to leave out, and the crate
  gives 0. Nothing gives the number of frames, nor the address of one.
- It gives `WASM_NO_OFFSET` only to the frame 0, also when `skip_n` skips it, so each frame from the
  middle on has its offset.
- `record_failed_call` runs for each call from the host that fails, and the crate keeps only the
  calls of the last one. It also serves `HostFunction::catch_overflow`, so a program can catch many
  overflows.
- At the overflow, the stack has, from `bottom` on, the calls before the endless recursion, that
  recursion, and what it was calling. The middle is in the recursion unless one of the other two has
  more than half of the stack, which is 64 MiB in sgleam.

## Options

1. **A second window, from the middle in bytes outward**, in a field of its own of `Trap`. Chosen:
   the copy stays small, `frames` does not change, and who reads it needs no guess.
2. **The middle by the number of calls.** It needs no address, but small frames count as much as
   large ones, so a deep `sum` weighs more than the stack that it takes.
3. **All the frames.** wasmtime gives them in srepl. A stack of 64 MiB has hundreds of thousands,
   each a `Frame` with two strings, and the group has to be found among them.
4. **A higher `MAX_FRAMES`.** It moves the limit, and each overflow that is caught pays for it.
5. **One window at the middle in place of `frames`.** Then a trap would not say where the code
   stopped, which the other traps do and the tests read.
6. **`frames` with a gap**, the innermost ones and then the ones of the middle. Who reads it today
   would take two calls that are not neighbors for a caller and its callee.

## Steps

1. `capi: count the calls above the middle of the stack`: a function of `wasm_export.h`,
   `uint32_t wasm_callstack_middle(const wasm_exec_env_t exec_env)`, next to `wasm_copy_callstack`
   and under the same `WASM_ENABLE_COPY_CALL_STACK`. It gives the `skip_n` of the frame that has the
   middle byte of what the stack uses, counting as `wasm_interp_copy_callstack` does, which skips a
   frame with no function. It allocates nothing and reads only the frames, so what the header says
   of a signal handler holds for it.
2. `crate: give the calls at the middle of the stack in Trap`: `pub middle: Vec<Frame>`, up to 1,024
   calls from that frame outward, empty in a trap that is not a stack overflow. The doc says that
   they may repeat calls of `frames`, when the stack has few. `record_failed_call` copies the second
   window only for a stack overflow.
3. In srepl, `Trap` gets the same field, from swasm. It is empty in a browser. On wasmtime, which has
   all the frames and not their sizes, it is empty too.
4. In sgleam, `StackOverflow` shows the recursion of `middle` when there is one: the first group of
   functions that repeats, with the lines of all its calls, as each one has another call of the
   recursion above it. With no group there, or with no `middle`, the rule of today. Its item in
   `PENDING.md` then speaks only of the page.

Steps 3 and 4 are in other repositories and wait for a push of swasm, as srepl names it by its
revision.

## Tests

- In the crate: an endless `f` that calls a recursion of 3,000 calls that ends, with the stack
  running out in it: `frames` has only the inner one, and `middle` starts in `f`. To get there for
  sure, the test runs with many sizes of stack, as
  `an_overflow_before_the_function_starts_has_the_calls_that_were_running` does.
- The opposite: a recursion that ends and calls the endless one.
- Frames of very different sizes, where the middle by calls and the middle in bytes are in different
  functions. It is the test that option 2 fails.
- A stack with fewer calls than the window: `middle` ends at the first call.
- An overflow through two instances, one that `catch_overflow` gets, and a trap that is not an
  overflow, with `middle` empty.
- The offset of each call of `middle`, against wasmparser, as in `tests/api/offsets.rs`.
- In sgleam, the three cases of "The problem" and the line of the helper, each seen failing first.

## Measurements

- The time of an overflow with 64 MiB of stack, before and after, with the smallest frames that a
  function has: the walk to the middle reads half of the stack again.
- The same for 1,000 overflows that are caught, in sgleam.
- `run.py measure` should not change, as the loop of the interpreter is the same.

## Decisions

Open, for the user:

1. Whether the three repositories change for this. The case is rare: a correct recursion with more
   than 1,000 calls at the moment when the stack runs out.
2. The name and the place of the field, `Trap::middle`, which is public API in swasm and srepl.
