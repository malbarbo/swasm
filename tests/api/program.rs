//! `Program`.

use std::io::Read;
use std::sync::atomic::Ordering;
use std::thread;
use std::time::Duration;

use swasm::{Error, Exit, HostFunction, HostResult, Options, Program, Session, TrapKind};

use crate::{LOOP, functions, invalid, run, trap, with_stdout_to_a_pipe};

fn program(wat: &str) -> Program {
    let wasm = wat::parse_str(wat).unwrap();
    let options = Options::inherit_stdio().unwrap();
    Program::new(wasm, (), options, functions()).unwrap()
}

/// How a program whose `_start` is `code` ends.
fn ended(code: &str) -> Result<(), Error> {
    let wat = format!(
        r#"(module $m
            (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
            (import "host" "try" (func $try (param funcref anyref) (result i32)))
            (memory (export "memory") 1) (elem declare func $deep)
            (func $deep (param anyref) (call $deep (local.get 0)))
            (func $main (export "_start") {code}))"#
    );
    program(&wat).run().0
}

#[test]
fn a_program_says_how_it_ended() {
    assert_eq!(ended(""), Ok(()));
    assert_eq!(ended("(call $exit (i32.const 7))"), Err(Error::Exit(7)));
    let caught = "(if (i32.ne (call $try (ref.func $deep) (ref.null any)) (i32.const 1))
        (then unreachable))";
    assert_eq!(ended(caught), Ok(()));
    let trap = trap(ended("unreachable"));
    assert_eq!(trap.kind, TrapKind::Unreachable);
    assert_eq!(trap.frames.len(), 1);
    assert_eq!(trap.frames[0].module.as_deref(), Some("m"));
    assert_eq!(trap.frames[0].func.as_deref(), Some("main"));
}

#[test]
fn a_program_that_can_not_run_is_refused() {
    let without_start = program(r#"(module (func (export "main")))"#).run().0;
    assert_eq!(invalid(without_start), "the program has no `_start`");
    let import = program(r#"(module (import "m" "f" (func)) (func (export "_start")))"#);
    let error = import.run().0.unwrap_err();
    assert_eq!(error.to_string(), "the host has no `m.f`");
    let cut = Program::new(b"\0asm".to_vec(), (), Options::default(), Vec::new()).unwrap();
    invalid(cut.run().0);
}

#[test]
fn a_program_that_imports_a_name_twice_runs() {
    let exit = r#"(import "wasi_snapshot_preview1" "proc_exit" (func $NAME (param i32)))"#;
    let wat = format!(
        r#"(module {} {} (func (export "_start") (call $b (i32.const 2))))"#,
        exit.replace("NAME", "a"),
        exit.replace("NAME", "b")
    );
    assert_eq!(program(&wat).run().0, Err(Error::Exit(2)));
}

#[test]
fn a_program_gives_its_state_back() {
    let push = HostFunction::new("m", "push", |_, seen: &mut Vec<i32>, (n,): (i32,)| {
        seen.push(n);
        Ok(())
    });
    let wat = r#"(module (import "m" "push" (func $push (param i32)))
        (func $first (call $push (i32.const 1))) (start $first)
        (func (export "_start") (call $push (i32.const 2)) unreachable))"#;
    let wasm = wat::parse_str(wat).unwrap();
    let program = Program::new(wasm, vec![0], Options::default(), vec![push]).unwrap();
    let (result, seen) = program.run();
    assert_eq!(trap(result).kind, TrapKind::Unreachable);
    assert_eq!(seen, [0, 1, 2]);
}

#[test]
fn a_stop_ends_a_program() {
    let (mut reader, options) = with_stdout_to_a_pipe();
    let wasm = wat::parse_str(LOOP.replace("\"run\"", "\"_start\"")).unwrap();
    let asks = Program::new(wasm, (), options, functions()).unwrap();
    let flag = asks.stop_flag();
    let asked = thread::spawn(move || {
        reader.read_exact(&mut [0]).unwrap();
        flag.store(true, Ordering::Relaxed);
    });
    let stopped = trap(asks.run().0);
    asked.join().unwrap();
    assert_eq!(stopped.kind, TrapKind::Interrupt);
    assert_eq!(stopped.frames[0].func.as_deref(), Some("spin"));

    let spins = program(r#"(module (func (export "_start") (loop $l (br $l))))"#);
    let stop = spins.stopper();
    let stopper = thread::spawn(move || {
        // The program runs by then, or does not start at all.
        thread::sleep(Duration::from_millis(5));
        stop();
    });
    assert_eq!(trap(spins.run().0).kind, TrapKind::Interrupt);
    stopper.join().unwrap();
}

/// A function of the host that runs a program, which ends with an exit of 5 after
/// a stack overflow, and answers `answer`.
fn runs_a_program<R: HostResult + Copy + 'static>(answer: Result<R, Exit>) -> HostFunction<()> {
    HostFunction::new("host", "program", move |_, (): &mut (), ()| {
        let code = r#"(if (call $try (ref.func $deep) (ref.null any))
            (then (call $exit (i32.const 5))))"#;
        assert_eq!(ended(code), Err(Error::Exit(5)));
        answer
    })
}

#[test]
fn a_program_runs_inside_a_function_of_the_host() {
    let wat = |code: &str| {
        format!(
            r#"(module $outer (import "host" "program" (func $program))
                (import "host" "stop" (func $stop (result i32)))
                (func $run (export "run") (call $program) {code}))"#
        )
    };
    let session = |answer| {
        let mut functions = functions();
        functions.push(runs_a_program(answer));
        Session::with_host((), Options::default(), functions).unwrap()
    };
    // The exit is of the program, and the session goes on with its own state.
    let goes_on = "(if (call $stop) (then unreachable))";
    assert_eq!(run(&mut session(Ok(())), &wat(goes_on)), Ok(()));
    let trap = trap(run(&mut session(Ok(())), &wat("unreachable")));
    assert_eq!(trap.kind, TrapKind::Unreachable);
    assert_eq!(trap.frames.len(), 1);
    assert_eq!(trap.frames[0].module.as_deref(), Some("outer"));
    assert_eq!(trap.frames[0].func.as_deref(), Some("run"));
    let ends = run(&mut session(Err(Exit(6))), &wat("unreachable"));
    assert_eq!(ends, Err(Error::Exit(6)));
}

#[test]
fn a_program_runs_inside_the_function_that_gets_an_overflow() {
    let overflow = HostFunction::catch_overflow("host", "try", |(): &mut (), _| {
        assert_eq!(ended("(call $exit (i32.const 5))"), Err(Error::Exit(5)));
        Ok(())
    });
    let mut session = Session::with_host((), Options::default(), vec![overflow]).unwrap();
    let wat = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (elem declare func $f)
        (func $f (param anyref) (call $f (local.get 0)))
        (func (export "run")
            (if (i32.ne (call $try (ref.func $f) (ref.null any)) (i32.const 1))
                (then unreachable))))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
}

#[test]
fn a_session_and_programs_run_in_two_threads() {
    let programs = thread::spawn(|| {
        for code in 0..100 {
            let exit = format!("(call $exit (i32.const {code}))");
            assert_eq!(ended(&exit), Err(Error::Exit(code)));
        }
    });
    let mut session = crate::session();
    for code in 100..200 {
        let wat = format!(
            r#"(module (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
                (memory (export "memory") 1)
                (func (export "run") (call $exit (i32.const {code}))))"#
        );
        assert_eq!(run(&mut session, &wat), Err(Error::Exit(code)));
    }
    programs.join().unwrap();
}
