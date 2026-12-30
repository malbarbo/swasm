//! The stops: of the flag, which the code asks for, and of a `stopper`.

use std::hint;
use std::io::Read;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, mpsc};
use std::thread;
use std::time::{Duration, Instant};

use swasm::{Export, Options, Session, Trap, TrapKind};

use crate::{EMPTY, LOOP, exports, link, run, session, trap, with, with_stdout_to_a_pipe};

/// Runs `wat`, a form of [`LOOP`], with a stop that comes after its byte.
fn stopped(wat: &str) -> (Session, Trap) {
    let (mut reader, options) = with_stdout_to_a_pipe();
    let mut session = with(options);
    let flag = session.stop_flag();
    let stop = thread::spawn(move || {
        reader.read_exact(&mut [0]).unwrap();
        flag.store(true, Ordering::Relaxed);
    });
    let trap = trap(run(&mut session, wat));
    stop.join().unwrap();
    (session, trap)
}

/// Calls `run` of `wat`, linked to `imports`, with a thread that
/// stops the code until it ends.
fn struck(session: &mut Session, wat: &str, imports: &[&Export]) -> Trap {
    let instance = link(session, wat, imports).unwrap();
    let run = session.export(instance, "run").unwrap();
    let stop = session.stopper();
    let ended = Arc::new(AtomicBool::new(false));
    let thread = thread::spawn({
        let ended = ended.clone();
        move || {
            // The code runs by then, or does not start at all.
            thread::sleep(Duration::from_millis(5));
            while !ended.load(Ordering::Relaxed) {
                stop();
                thread::sleep(Duration::from_millis(1));
            }
        }
    });
    let result = session.call(&run);
    ended.store(true, Ordering::Relaxed);
    thread.join().unwrap();
    session.start();
    trap(result)
}

#[test]
fn a_stop_ends_a_loop_and_not_the_run_after_it() {
    let (mut session, trap) = stopped(LOOP);
    assert_eq!(trap.kind, TrapKind::Interrupt);
    assert_eq!(trap.frames.len(), 1);
    assert_eq!(trap.frames[0].module.as_deref(), Some("forever"));
    assert_eq!(trap.frames[0].func.as_deref(), Some("spin"));
    session.start();
    assert_eq!(run(&mut session, EMPTY), Ok(()));
}

#[test]
fn a_stop_ends_a_start_function() {
    let wat = LOOP.replace("(export \"run\")", "");
    let wat = wat.replace("(func $spin", "(start $spin) (func $spin");
    let (_, trap) = stopped(&wat);
    assert_eq!(trap.kind, TrapKind::Interrupt);
    assert_eq!(trap.frames[0].func.as_deref(), Some("spin"));
}

#[test]
fn a_module_does_not_start_after_a_stop() {
    let mut session = session();
    let [empty] = exports(&mut session, EMPTY, ["run"]);
    session.stop_flag().store(true, Ordering::Relaxed);
    let instantiated = link(&mut session, EMPTY, &[]);
    assert_eq!(trap(instantiated).kind, TrapKind::Interrupt);
    assert_eq!(trap(session.call(&empty)).kind, TrapKind::Interrupt);
}

#[test]
fn the_stopper_ends_a_loop_that_does_not_ask() {
    let mut session = session();
    let first = r#"(module
        (func (export "spin") (loop $l (br $l)))
        (func (export "nothing")))"#;
    let [spin, nothing] = exports(&mut session, first, ["spin", "nothing"]);
    let module = |code: &str| {
        format!(
            r#"(module
                (import "repl" "spin" (func $spin)) (import "repl" "nothing" (func $nothing))
                (import "host" "try" (func $try (param funcref anyref) (result i32)))
                (elem declare func $f)
                (func $f (param anyref) (call $spin))
                (func (export "run") {code}))"#
        )
    };
    for code in [
        "(loop $l (br $l))",
        "(call $spin)",
        "(loop $l (call $nothing) (br $l))",
        "(loop $l (drop (call $try (ref.func $f) (ref.null any))) (br $l))",
    ] {
        for _ in 0..10 {
            let trap = struck(&mut session, &module(code), &[&spin, &nothing]);
            assert_eq!(trap.kind, TrapKind::Interrupt, "{code}");
            assert_eq!(trap.frames, [], "{code}");
            assert_eq!(session.call(&nothing), Ok(()), "{code}");
        }
    }
}

#[test]
fn the_stopper_stops_what_runs_until_the_next_start() {
    let mut session = session();
    let [empty] = exports(&mut session, EMPTY, ["run"]);
    let stop = session.stopper();
    stop();
    assert_eq!(trap(session.call(&empty)).kind, TrapKind::Interrupt);
    session.start();
    assert_eq!(session.call(&empty), Ok(()));
    // One can outlive the session.
    drop(session);
    stop();
}

#[test]
fn one_stop_is_enough() {
    let mut session = session();
    let wat = r#"(module (func (export "run") (loop $l (br $l))))"#;
    let instance = link(&mut session, wat, &[]).unwrap();
    let run = session.export(instance, "run").unwrap();
    let stop = session.stopper();
    let (begins, waits) = mpsc::channel();
    let (ends, ended) = mpsc::channel();
    let stops = thread::spawn(move || {
        let mut lost = 0;
        for round in waits {
            // The stop comes at another moment of the start of the call each time.
            for _ in 0..round % 1000 {
                hint::spin_loop();
            }
            stop();
            if ended.recv_timeout(Duration::from_secs(2)).is_err() {
                lost += 1;
                stop();
                ended.recv().unwrap();
            }
        }
        lost
    });
    for round in 0..5000 {
        begins.send(round).unwrap();
        assert_eq!(trap(session.call(&run)).kind, TrapKind::Interrupt);
        ends.send(()).unwrap();
        session.start();
    }
    drop(begins);
    assert_eq!(stops.join().unwrap(), 0);
}

#[test]
fn a_start_function_catches_an_overflow_after_a_call_that_a_stop_ended() {
    let mut session = session();
    let spin = r#"(module (func (export "run") (loop $l (br $l))))"#;
    assert_eq!(struck(&mut session, spin, &[]).kind, TrapKind::Interrupt);
    let start = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (elem declare func $f)
        (func $f (param anyref) (call $f (local.get 0)))
        (func $start
            (if (i32.ne (call $try (ref.func $f) (ref.null any)) (i32.const 1)) (then unreachable)))
        (start $start))"#;
    link(&mut session, start, &[]).unwrap();
}

/// Each one takes no stack, so only a stop ends them.
#[test]
fn the_stopper_ends_tail_calls_between_two_modules() {
    let mut session = session();
    let first = r#"(module
        (table $t (export "t") 1 funcref)
        (func (export "f") (return_call_indirect $t (i32.const 0))))"#;
    let [t, f] = exports(&mut session, first, ["t", "f"]);
    let second = r#"(module
        (import "repl" "t" (table $t 1 funcref))
        (import "repl" "f" (func $f))
        (elem (i32.const 0) $run)
        (func $run (export "run") (return_call $f)))"#;
    for _ in 0..3 {
        let trap = struck(&mut session, second, &[&t, &f]);
        assert_eq!(trap.kind, TrapKind::Interrupt);
    }
    assert_eq!(run(&mut session, EMPTY), Ok(()));
}

/// Calls `run` with one stop, that comes `spins` turns of a short wait after the
/// call begins.
fn stopped_once(session: &mut Session, run: &Export, spins: u32) -> Trap {
    let stop = session.stopper();
    let thread = thread::spawn(move || {
        for _ in 0..spins {
            hint::spin_loop();
        }
        stop();
    });
    let result = session.call(run);
    thread.join().unwrap();
    session.start();
    trap(result)
}

#[test]
fn one_stop_ends_a_loop_that_catches_overflows() {
    let wat = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (global $returned (mut i32) (i32.const 0))
        (elem declare func $f)
        (func $f (param anyref) (call $f (local.get 0)))
        (func (export "run")
            (loop $l
                (if (i32.eqz (call $try (ref.func $f) (ref.null any)))
                    (then (global.set $returned (i32.const 1))))
                (br $l)))
        (func (export "check") (if (global.get $returned) (then unreachable))))"#;
    // The overflows of a small stack come often enough to meet the stop.
    let mut session = with(Options {
        max_wasm_stack: 64 << 10,
        ..Options::inherit_stdio().unwrap()
    });
    let [run, check] = exports(&mut session, wat, ["run", "check"]);
    for round in 0..1000 {
        let trap = stopped_once(&mut session, &run, round * 7 % 3000);
        assert_eq!(trap.kind, TrapKind::Interrupt);
        assert_eq!(
            session.call(&check),
            Ok(()),
            "a recursion with no end ended"
        );
    }
}

#[test]
fn one_stop_ends_calls_between_two_instances() {
    let mut session = session();
    let first = r#"(module (func (export "f")))"#;
    let [f] = exports(&mut session, first, ["f"]);
    let second = r#"(module
        (import "repl" "f" (func $f))
        (func (export "run") (loop $l (call $f) (br $l)))
        (func (export "nothing")))"#;
    let instance = link(&mut session, second, &[&f]).unwrap();
    let [run, nothing] = ["run", "nothing"].map(|name| session.export(instance, name).unwrap());
    for round in 0..1000 {
        let trap = stopped_once(&mut session, &run, round * 7 % 3000);
        assert_eq!(trap.kind, TrapKind::Interrupt);
        assert_eq!(session.call(&f), Ok(()));
        assert_eq!(session.call(&nothing), Ok(()));
    }
}

#[test]
fn one_stop_ends_a_sleep() {
    // A clock of a minute
    let wat = r#"(module
        (import "wasi_snapshot_preview1" "poll_oneoff"
            (func $poll (param i32 i32 i32 i32) (result i32)))
        (memory (export "memory") 1)
        (func (export "run")
            (i32.store (i32.const 16) (i32.const 1))
            (i64.store (i32.const 24) (i64.const 60000000000))
            (drop (call $poll (i32.const 0) (i32.const 100) (i32.const 1) (i32.const 200)))))"#;
    let mut session = session();
    let [run] = exports(&mut session, wat, ["run"]);
    let start = Instant::now();
    let trap = stopped_once(&mut session, &run, 100_000);
    assert_eq!(trap.kind, TrapKind::Interrupt);
    assert!(start.elapsed() < Duration::from_secs(20));
}
