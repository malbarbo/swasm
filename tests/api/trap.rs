//! How the code ends before its end.

use swasm::{Error, Options, TrapKind};

use crate::{EMPTY, instantiate, run, session, trap, with};

#[test]
fn what_stops_a_start_function_is_not_an_invalid_module() {
    let start = |code: &str| {
        let wat = format!(
            r#"(module
            (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
            (memory (export "memory") 1) (tag $e) (type $big (array i64))
            (func $start {code}) (start $start))"#
        );
        instantiate(&mut session(), &wat).map(drop)
    };
    assert_eq!(start("(call $exit (i32.const 7))"), Err(Error::Exit(7)));
    assert_eq!(trap(start("unreachable")).kind, TrapKind::Unreachable);
    assert_eq!(trap(start("(throw $e)")).kind, TrapKind::UncaughtException);
    let too_large = "(drop (array.new_default $big (i32.const 0x7fffffff)))";
    assert_eq!(trap(start(too_large)).kind, TrapKind::FullHeap);
}

#[test]
fn a_trap_says_its_kind() {
    for (code, kind) in [
        ("unreachable", TrapKind::Unreachable),
        ("call $f", TrapKind::StackOverflow),
        (
            "(drop (i32.load (i32.const -1)))",
            TrapKind::MemoryOutOfBounds,
        ),
        (
            "(drop (i32.div_s (i32.const 1) (i32.const 0)))",
            TrapKind::IntegerDivisionByZero,
        ),
        (
            "(drop (i32.div_s (i32.const 0x80000000) (i32.const -1)))",
            TrapKind::IntegerOverflow,
        ),
        (
            "(drop (call_indirect (result i32) (i32.const 0)))",
            TrapKind::BadSignature,
        ),
        (
            "(call_indirect (i32.const 1))",
            TrapKind::IndirectCallToNull,
        ),
        ("(call_indirect (i32.const 9))", TrapKind::TableOutOfBounds),
        ("(drop (ref.as_non_null (ref.null any)))", TrapKind::Other),
        ("(throw $e)", TrapKind::UncaughtException),
    ] {
        let wat = format!(
            r#"(module (memory 1) (table 2 funcref) (elem (i32.const 0) $f) (tag $e)
                (func $f (export "run") {code}))"#
        );
        let mut session = session();
        let trap = trap(run(&mut session, &wat));
        assert_eq!(trap.kind, kind, "{code}");
        // The interpreter leaves the calls before it knows that nothing catches.
        if !(code.contains("throw") && trap.frames.is_empty()) {
            assert_eq!(trap.frames[0].func.as_deref(), Some("f"), "{code}");
        }
        assert_eq!(run(&mut session, EMPTY), Ok(()), "after {code}");
    }
}

#[test]
fn an_exit_gives_its_code() {
    let wat = r#"(module
        (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
        (memory (export "memory") 1)
        (func (export "run") (call $exit (i32.const 7)) unreachable))"#;
    let mut session = session();
    assert_eq!(run(&mut session, wat), Err(Error::Exit(7)));
    assert_eq!(run(&mut session, EMPTY), Ok(()));
}

#[test]
fn an_unreachable_with_no_stop_is_not_an_interrupt() {
    let wat = r#"(module (func (export "run") unreachable))"#;
    let trap = trap(run(&mut session(), wat));
    assert_eq!(trap.kind, TrapKind::Unreachable);
    assert_eq!(Error::Trap(trap).to_string(), "unreachable");
}

#[test]
fn the_stack_is_that_of_the_options() {
    let calls = |count: u32| {
        format!(
            r#"(module (func $f (param i32)
                (if (local.get 0) (then (call $f (i32.sub (local.get 0) (i32.const 1))))))
            (func (export "run") (call $f (i32.const {count}))))"#
        )
    };
    assert_eq!(run(&mut session(), &calls(100_000)), Ok(()));
    let small = || Options {
        max_wasm_stack: 64 << 10,
        ..Options::default()
    };
    assert_eq!(run(&mut with(small()), &calls(100)), Ok(()));
    let trap = trap(run(&mut with(small()), &calls(100_000)));
    assert_eq!(trap.kind, TrapKind::StackOverflow);
}

#[test]
fn a_stack_overflow_has_the_innermost_frames() {
    let wat = r#"(module (func $f (call $f)) (func $first (export "run") (call $f)))"#;
    let trap = trap(run(&mut session(), wat));
    assert_eq!(trap.frames.len(), 1024);
    assert_eq!(trap.frames[1023].func.as_deref(), Some("f"));
}

#[test]
fn a_full_heap_is_a_trap() {
    // 1 GiB is more than what the first array leaves.
    let half = "(array.new_default $big (i32.const 0x4000000))";
    for code in [
        format!("(global $a (ref $big) {half}) (global (ref $big) {half}) (func (export \"run\"))"),
        format!(
            "(global $a (mut (ref null $big)) (ref.null $big)) (global $b (mut (ref null $big)) (ref.null $big))
             (func (export \"run\") (global.set $a {half}) (global.set $b {half}))"
        ),
    ] {
        let mut session = session();
        let wat = format!("(module (type $big (array i64)) {code})");
        let trap = trap(run(&mut session, &wat));
        assert_eq!(trap.kind, TrapKind::FullHeap);
        assert_eq!(trap.message, "create array object failed");
        assert_eq!(run(&mut session, EMPTY), Ok(()));
    }
}

#[test]
fn a_cycle_is_freed() {
    // 100 objects of 16 MB that point to themselves, which are more than the
    // 1 GiB that a heap can have.
    let wat = r#"(module
        (type $bytes (array (mut i8)))
        (type $t (struct (field $self (mut (ref null $t))) (field (ref $bytes))))
        (func (export "run") (local $n i32) (local $o (ref null $t))
            (loop $l
                (local.set $o (struct.new $t (ref.null $t)
                    (array.new_default $bytes (i32.const 0x1000000))))
                (struct.set $t $self (local.get $o) (local.get $o))
                (local.set $n (i32.add (local.get $n) (i32.const 1)))
                (br_if $l (i32.lt_u (local.get $n) (i32.const 100))))))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
}

#[test]
fn a_trap_in_a_function_of_the_host_has_its_frame() {
    let wat = r#"(module (import "host" "stop" (func (result i32)))
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (func (export "run") (drop (call $try (ref.null func) (ref.null any)))))"#;
    let trap = trap(run(&mut session(), wat));
    let indices: Vec<_> = trap.frames.iter().map(|f| f.index).collect();
    assert_eq!(indices, [1, 2]);
}

#[test]
fn a_large_constant_takes_the_start_stack_of_the_options() {
    // Its 10,000 objects are on the stack until the array has them.
    let objects = "struct.new_default $t\n".repeat(10_000);
    let wat = format!(
        r#"(module (type $t (struct)) (type $list (array (ref $t)))
            (global $l (mut (ref null $list)) (ref.null $list))
            (func $start {objects} array.new_fixed $list 10000 global.set $l) (start $start)
            (func (export "run")))"#
    );
    let start = |start_stack| {
        let options = Options {
            start_stack,
            ..Options::default()
        };
        run(&mut with(options), &wat)
    };
    assert_eq!(trap(start(64 << 10)).kind, TrapKind::StackOverflow);
    assert_eq!(start(1 << 20), Ok(()));
}

#[test]
fn the_last_of_two_name_sections_counts() {
    let mut wasm = wat::parse_str(r#"(module $one (func $f (export "run") unreachable))"#).unwrap();
    // A custom section `name`, with the name of the module.
    wasm.extend(b"\0\x0b\x04name\0\x04\x03two");
    let mut session = session();
    let instance = session.instantiate(&wasm, &[]).unwrap();
    let run = session.export(instance, "run").unwrap();
    let frame = &trap(session.call(&run)).frames[0];
    assert_eq!(
        (frame.module.as_deref(), frame.func.as_deref()),
        (Some("two"), None)
    );
}
