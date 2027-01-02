# A tail call of a function to itself

Status: draft

## Goal

A function that calls itself in a tail call costs close to what a loop costs in the fast
interpreter. It is how a language without loops, such as Gleam, repeats.

Not here:

- A tail call to another function, which needs a frame of another size ("Options", 4).
- The classic interpreter.
- `return_call_ref` and `return_call_indirect`, whose callee is known only when they run.

## The problem

`EXT_OP_RETURN_CALL_WASM` does, also when the callee is the function that runs:

1. `COPY_CALL_PARAMS` copies the arguments past the end of the frame, and a second loop or
   `word_copy` copies them to their place.
2. `FREE_FRAME` and `ALLOC_FRAME` give back the frame and take it again, at the same address.
3. `init_callee_frame` tests the limit of the stack, copies the constants, clears the locals,
   stores the fields of the frame and loads the hot memory again.

For a call to itself the frame, the constants, the function and the memory are the same ones. Only
the arguments that change and the locals have work to do.

## What is known

Measured at `e1487bb8`, which sgleam uses, on one performance core, the least of 7 runs, without
the time of the start. Each program is the one of the Gleam compiler and the same one with the tail
call changed by hand into a `loop`:

| program | tail call | loop that sets each parameter | loop that sets the ones that change |
| --- | --- | --- | --- |
| product of two numbers of 1,000 digits, 7 parameters | 131.6 us | 101.5 us | 79.6 us |
| 10 million turns of a function of 4 parameters | 136 ms | | 99 ms |

By `perf stat`, the product runs 9,243, 5,133 and 4,181 million instructions in 21.6 million turns,
so the tail call takes about 190 instructions more than the loop in each turn.

On V8 the first program takes 18 ms with the tail call and 15 ms with the loop, and the second 13 and
17 ms, so the change belongs here and not in the compiler of Gleam.

## Options

1. **An opcode of its own, which the loader emits when the callee of a `return_call` is the function
   that it translates.** It has the pairs of source and destination of the arguments whose source is
   not their own parameter. The interpreter copies them, clears the locals and goes back to the
   start of the code. Chosen: the work that is left is the one that the program asks for.
2. **The opcodes that exist**: the code of a `br` to a loop whose parameters are the ones of the
   function, with `EXT_OP_COPY_STACK_VALUES`, then one that clears the locals, then a jump. Less
   new code in the interpreter, and two or three dispatches in each turn. To compare in the
   prototype.
3. **A test in `EXT_OP_RETURN_CALL_WASM`**, `callee == frame->function->u.func`. No change in the
   loader, but it adds a test to each other tail call, and copies also the arguments that do not
   change.
4. **A faster tail call to any function.** Two functions that call each other gain too. The
   arguments still have to leave the frame before it changes, as the constants of the callee move its
   parameters, so the gain is smaller. To measure later.
5. **A loop from the compiler of Gleam.** It helps one language, loses on V8 in one of the two
   programs, and breaks the clearing of the references that are not used again.

## Steps

1. `loader: translate a tail call of a function to itself`, with the opcode in both dispatch
   tables. The care that it takes:
   - **The copies are parallel.** An argument may read a parameter that another one writes, as in
     `f(b, a)`. The loader knows all the pairs, so it can give an order in which no copy destroys
     the source of a later one, and a temporary only for a cycle.
   - **The locals are 0 again**, and the references among them null, as in `init_callee_frame`. An
     argument may come from a local that is not a parameter, so they are cleared after the copies.
   - **The stop and the thread manager**: `CHECK_SUSPEND_FLAGS` in each turn, as today. A program
     that repeats like this forever has to stop.
   - **The collector**: at the start of the function the stack has no operand, and `frame->ip` has
     to be at a place with no map, as `init_callee_frame` leaves it.
   - **A `try_table` or a block around the call** leaves nothing open, as the handlers come from
     `ip`.
   - **The result of `delegate` and of the legacy exceptions**, if they keep anything in the frame.
   - **The two traverses, the copies of `local.get` and the accumulator**, which change where an
     operand is.
2. `pending:` with what option 4 would take, if it is worth it.

## Tests

- In the unit suites or in the spec ones, each run also by the classic interpreter: arguments that
  are swapped, that rotate among three parameters, that repeat one source, that come from a constant,
  from a local and from an expression; `i32`, `i64`, `f64`, `v128` and references, mixed; no
  parameter; more parameters than the opcode has room for.
- A local that the turn before set is 0, or null, in the next one.
- A call inside a block, a loop, an `if` and a `try_table`, after which an exception of the next turn
  is not caught by the handler of the turn before.
- A collection in each turn, with references in the parameters and in the locals (`--test-gc 97`).
- A stop in an endless repetition, and ten million turns without an overflow.

## Measurements

The two programs above, and `tests/programs/run.py measure` on the loads of Gleam, Java and Python,
with `--starts 16` and several builds for differences under 5%. A program with no such call must
not get slower: the new opcode changes the layout of the interpreter.

## Decisions

Open, for the user: none so far.
