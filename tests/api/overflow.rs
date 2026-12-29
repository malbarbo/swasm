//! `HostFunction::catch_overflow`.

use swasm::{Error, Exit, HostFunction, Options, Session, Trap, TrapKind};

use crate::{run, session, trap, with};

/// Calls `$f`, whose body is `code`, through `try`, and traps with a
/// division by zero if the answer is not `answer`.
fn try_(code: &str, answer: i32) -> Result<(), Error> {
    let wat = format!(
        r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (import "host" "stop" (func $check (result i32)))
        (tag $e)
        (elem declare func $f)
        (func $f (param anyref) {code})
        (func (export "run")
            (if (call $check) (then unreachable))
            (if (i32.ne (call $try (ref.func $f) (ref.i31 (i32.const 5)))
                        (i32.const {answer}))
                (then (drop (i32.div_s (i32.const 1) (i32.const 0)))))))"#
    );
    run(&mut session(), &wat)
}

#[test]
fn catch_overflow_goes_on_after_a_stack_overflow() {
    assert_eq!(try_("(call $f (local.get 0))", 1), Ok(()));
}

#[test]
fn catch_overflow_passes_the_value() {
    let traps_unless_5 = "(if (i32.ne (i31.get_s (ref.cast (ref i31) (local.get 0)))
                                      (i32.const 5)) (then unreachable))";
    assert_eq!(try_(traps_unless_5, 0), Ok(()));
}

/// The call that overflows is in a `try` inside another, whose stack is
/// almost full too, and each goes on.
#[test]
fn catch_overflow_can_be_inside_another() {
    let wat = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (global $caught (mut i32) (i32.const 0))
        (elem declare func $f $g)
        (func $f (param anyref) (call $f (local.get 0)))
        (func $g (param anyref)
            (global.set $caught (i32.add (global.get $caught)
                (call $try (ref.func $f) (ref.null any))))
            (call $g (local.get 0)))
        (func (export "run")
            (if (i32.ne (call $try (ref.func $g) (ref.null any)) (i32.const 1)) (then unreachable))
            (if (i32.lt_s (global.get $caught) (i32.const 1)) (then unreachable))))"#;
    // Each of the many calls of `$g` fills the stack again, so it has to be
    // small.
    let mut session = with(Options {
        max_wasm_stack: 64 << 10,
        ..Options::default()
    });
    assert_eq!(run(&mut session, wat), Ok(()));
    assert_eq!(run(&mut session, wat), Ok(()));
}

#[test]
fn a_trap_inside_catch_overflow_has_all_its_frames() {
    let wat = r#"(module $m
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (elem declare func $f $overflow)
        (func $overflow (param anyref) (call $overflow (local.get 0)))
        (func $deep unreachable)
        (func $f (param anyref) (call $deep))
        (func $run (export "run")
            (drop (call $try (ref.func $overflow) (ref.null any)))
            (drop (call $try (ref.func $f) (ref.null any)))))"#;
    let trap = trap(run(&mut session(), wat));
    assert_eq!(trap.kind, TrapKind::Unreachable);
    let frames: Vec<_> = trap
        .frames
        .iter()
        .map(|f| (f.func.as_deref(), f.index))
        .collect();
    assert_eq!(
        frames,
        [
            (Some("deep"), 2),
            (Some("f"), 3),
            (Some("try"), 0),
            (Some("run"), 4)
        ]
    );
}

#[test]
fn catch_overflow_takes_one_type_of_function() {
    for params in [
        "",
        "(param i32)",
        "(param (ref null struct))",
        "(param anyref) (result i32)",
    ] {
        let wat = format!(
            r#"(module
                (import "host" "try" (func $try (param funcref anyref) (result i32)))
                (elem declare func $f)
                (func $f {params} unreachable)
                (func (export "run")
                    (drop (call $try (ref.func $f) (ref.i31 (i32.const 0))))))"#
        );
        assert_eq!(
            trap(run(&mut session(), &wat)).kind,
            TrapKind::Other,
            "{params}"
        );
    }
}

#[test]
fn the_host_gets_each_overflow_and_can_end_the_code() {
    let try_ = HostFunction::catch_overflow("host", "try", |seen: &mut Vec<Trap>, trap| {
        seen.push(trap);
        // The second one ends the code.
        if seen.len() < 2 { Ok(()) } else { Err(Exit(9)) }
    });
    let mut session = Session::with_host(Vec::new(), Options::default(), vec![try_]).unwrap();
    let wat = r#"(module $m
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (elem declare func $f)
        (func $f (param anyref) (call $f (local.get 0)) (call $f (local.get 0)))
        (func (export "run")
            (if (i32.ne (call $try (ref.func $f) (ref.null any)) (i32.const 1))
                (then unreachable))
            (drop (call $try (ref.func $f) (ref.null any))) unreachable))"#;
    assert_eq!(run(&mut session, wat), Err(Error::Exit(9)));
    let overflows = session.state_mut();
    assert_eq!(overflows.len(), 2);
    for trap in overflows.iter() {
        assert_eq!(trap.kind, TrapKind::StackOverflow);
        assert_eq!(trap.frames.len(), 1024);
        let frame = &trap.frames[0];
        assert_eq!(frame.module.as_deref(), Some("m"));
        assert_eq!((frame.func.as_deref(), frame.index), (Some("f"), 1));
    }
}

#[test]
fn an_overflow_before_the_function_starts_has_the_calls_that_were_running() {
    // `$g` says which function it is going to give to `try`.
    let wat = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (import "log" "next" (func $next (param i32)))
        (elem declare func $f $g)
        (func $f (param anyref) (call $f (local.get 0)))
        (func $g (param anyref)
            (call $next (i32.const 0))
            (drop (call $try (ref.func $f) (ref.null any)))
            (call $next (i32.const 1))
            (drop (call $try (ref.func $g) (ref.null any))))
        (func $run (export "run") (call $g (ref.null any))))"#;
    #[derive(Default)]
    struct Seen {
        next: i32,
        of_g: usize,
        wrong: Vec<Trap>,
    }
    let mut of_g = 0;
    // The place where the stack ends changes with its size.
    for size in (0..64).map(|i| (16 << 10) + 16 * i) {
        let next = |_: &mut [u8], seen: &mut Seen, (next,): (i32,)| {
            seen.next = next;
            Ok(())
        };
        let overflow = |seen: &mut Seen, trap: Trap| {
            let has = |name| trap.frames.iter().any(|f| f.func.as_deref() == Some(name));
            // A panic here would end the process.
            if !has("run") || seen.next == 1 && has("f") {
                seen.wrong.push(trap);
            }
            seen.of_g += usize::from(seen.next == 1);
            Ok(())
        };
        let functions = vec![
            HostFunction::new("log", "next", next),
            HostFunction::catch_overflow("host", "try", overflow),
        ];
        let options = Options {
            max_wasm_stack: size,
            ..Options::default()
        };
        let mut session = Session::with_host(Seen::default(), options, functions).unwrap();
        session.start();
        assert_eq!(run(&mut session, wat), Ok(()));
        let seen = session.state_mut();
        assert_eq!(seen.wrong, [], "with {size} bytes of stack");
        of_g += seen.of_g;
    }
    assert!(of_g > 0);
}
