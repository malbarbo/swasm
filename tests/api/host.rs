//! The functions of the host.

use std::thread;

use swasm::{Error, Exit, HostFunction, Options, Session};

use crate::{exports, instantiate, invalid, run};

/// What the functions of [`host`] wrote.
#[derive(Default)]
struct Log(Vec<String>);

const TEXT: &str = r#"(import "log" "text" (func $text (param i32 i32) (result i32)))"#;

/// A session with `log.text`, which reads the memory of the module that
/// imports it, and `log.end`, which ends the code. `name` comes first in each
/// text.
fn host(name: &'static str) -> Session<Log> {
    let text = move |memory: &mut [u8], log: &mut Log, (start, size): (i32, i32)| {
        let bytes = memory.get(start as usize..(start + size) as usize);
        let text = bytes.map_or("no memory".into(), String::from_utf8_lossy);
        log.0.push(format!("{name}{text}"));
        Ok(size)
    };
    let end = |_: &mut [u8], _: &mut Log, (code,): (i32,)| Err::<(), _>(Exit(code));
    let functions = vec![
        HostFunction::new("log", "text", text),
        HostFunction::new("log", "end", end),
    ];
    Session::with_host(Log::default(), Options::default(), functions).unwrap()
}

#[test]
fn a_function_runs_in_a_start_function_and_without_a_memory() {
    let mut session = host("");
    let wat = format!(
        r#"(module {TEXT} (func $start (drop (call $text (i32.const 0) (i32.const 1))))
            (start $start))"#
    );
    instantiate(&mut session, &wat).unwrap();
    assert_eq!(session.state_mut().0, ["no memory"]);
}

#[test]
fn an_exit_of_a_function_ends_the_code() {
    let mut session = host("");
    let wat = r#"(module (import "log" "end" (func $end (param i32)))
        (func (export "run") (block $b (try_table (catch_all $b) (call $end (i32.const 4))))
            unreachable))"#;
    let [run] = exports(&mut session, wat, ["run"]);
    for _ in 0..2 {
        assert_eq!(session.call(&run), Err(Error::Exit(4)));
    }
}

#[test]
fn every_type_of_number_goes_and_comes_back() {
    type All = (i32, i64, f32, f64, i64, i32, f64, f32);
    const ALL: All = (-2, i64::MIN + 3, -0.5, 1e300, -7, i32::MIN, -0.0, 2.5);
    let check = |_: &mut [u8], (): &mut (), all: All| {
        assert_eq!(all, ALL);
        assert!(all.6.is_sign_negative());
        Ok(all.1)
    };
    let functions = vec![
        HostFunction::new("m", "check", check),
        HostFunction::new("m", "i32", |_, _, ()| Ok(-2)),
        HostFunction::new("m", "f32", |_, _, ()| Ok(-0.5f32)),
        HostFunction::new("m", "f64", |_, _, ()| Ok(1e300)),
    ];
    let mut session = Session::with_host((), Options::default(), functions).unwrap();
    let wat = r#"(module
        (import "m" "check" (func $check (param i32 i64 f32 f64 i64 i32 f64 f32) (result i64)))
        (import "m" "i32" (func $i32 (result i32))) (import "m" "f32" (func $f32 (result f32)))
        (import "m" "f64" (func $f64 (result f64)))
        (func (export "run") (if (i64.ne (i64.const 0x8000000000000003)
            (call $check (call $i32) (i64.const 0x8000000000000003) (call $f32) (call $f64)
                (i64.const -7) (i32.const 0x80000000) (f64.const -0) (f32.const 2.5)))
            (then unreachable))))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
}

#[test]
fn two_functions_with_one_name_are_refused() {
    let function = || HostFunction::new("m", "f", |_, (): &mut (), ()| Ok(()));
    let functions = vec![function(), function()];
    let error = Session::with_host((), Options::default(), functions);
    let error = error.map(drop).unwrap_err().to_string();
    assert!(error.contains("two functions `m.f`"), "{error}");
}

#[test]
fn a_zero_is_a_part_of_the_names_of_a_function() {
    let add = |value: i32| {
        move |_: &mut [u8], sum: &mut i32, (): ()| {
            *sum += value;
            Ok(())
        }
    };
    let functions = vec![
        HostFunction::new("a", "f", add(1)),
        HostFunction::new("a", "f\0", add(10)),
        HostFunction::new("a\0b", "f", add(100)),
        HostFunction::new("a\0b", "f\0g", add(1000)),
    ];
    let mut session = Session::with_host(0, Options::default(), functions).unwrap();
    let wat = r#"(module (import "a\00b" "f\00g" (func $f)) (import "a" "f\00" (func $g))
        (func (export "run") (call $f) (call $g)))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
    assert_eq!(*session.state_mut(), 1010);
}

#[test]
fn each_session_has_functions_of_its_own() {
    let threads = ["one ", "two "].map(|name| {
        thread::spawn(move || {
            for _ in 0..200 {
                let mut session = host(name);
                // Another one with the same names, that goes first.
                let mut other = host("other ");
                let wat = format!(
                    r#"(module {TEXT} (memory (export "memory") 1) (data (i32.const 0) "x")
                        (func (export "run") (drop (call $text (i32.const 0) (i32.const 1)))))"#
                );
                let [run] = exports(&mut session, &wat, ["run"]);
                assert_eq!(crate::run(&mut other, &wat), Ok(()));
                assert_eq!(other.state_mut().0, ["other x"]);
                drop(other);
                assert_eq!(session.call(&run), Ok(()));
                assert_eq!(session.state_mut().0, [format!("{name}x")]);
            }
        })
    });
    for thread in threads {
        thread.join().unwrap();
    }
}

#[test]
fn a_function_of_the_host_comes_before_that_of_wasi() {
    let exit = HostFunction::new(
        "wasi_snapshot_preview1",
        "proc_exit",
        |_, exits: &mut Vec<i32>, (code,): (i32,)| {
            exits.push(code);
            Ok(())
        },
    );
    let options = Options::inherit_stdio().unwrap();
    let mut session = Session::with_host(Vec::new(), options, vec![exit]).unwrap();
    let wat = r#"(module
        (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
        (memory (export "memory") 1)
        (func (export "run") (call $exit (i32.const 3)) (call $exit (i32.const 4))))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
    assert_eq!(*session.state_mut(), [3, 4]);
}

#[test]
fn a_function_reads_and_writes_the_memory() {
    let reverse = |memory: &mut [u8], (): &mut (), (start, end): (i32, i32)| {
        memory[start as usize..end as usize].reverse();
        Ok(memory.len() as i32)
    };
    let functions = vec![HostFunction::new("m", "reverse", reverse)];
    let mut session = Session::with_host((), Options::default(), functions).unwrap();
    let wat = r#"(module (import "m" "reverse" (func $reverse (param i32 i32) (result i32)))
        (memory (export "memory") 1) (data (i32.const 4) "\01\02\03\04")
        (func (export "run")
            (drop (memory.grow (i32.const 1)))
            (if (i32.ne (call $reverse (i32.const 4) (i32.const 8)) (i32.const 131072))
                (then unreachable))
            (if (i32.ne (i32.load (i32.const 4)) (i32.const 0x01020304)) (then unreachable))))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
}

#[test]
fn a_function_imported_with_another_type_is_refused() {
    let function = HostFunction::new("lang", "f", |_, (): &mut (), (_, _): (i32, f64)| Ok(0_i64));
    let functions = vec![
        function,
        HostFunction::catch_overflow("lang", "try", |_, _| Ok(())),
    ];
    let mut session = Session::with_host((), Options::default(), functions).unwrap();
    session.start();
    for right in [
        r#""lang" "f" (func (param i32 f64) (result i64))"#,
        r#""lang" "try" (func (param funcref anyref) (result i32))"#,
        r#""lang" "try" (func (param (ref null func) (ref null any)) (result i32))"#,
    ] {
        let wat = format!(r#"(module (import {right}) (func (export "run")))"#);
        assert_eq!(run(&mut session, &wat), Ok(()), "{right}");
    }
    for (name, wrong) in [
        ("f", "(func (param i32 f64))"),
        ("f", "(func (param i32) (result i64))"),
        ("f", "(func (param i32 i64) (result i64))"),
        ("f", "(func (param i32 f64) (result i64 i64))"),
        ("f", "(func (param f64 i32) (result i64))"),
        ("f", "(global i32)"),
        ("try", "(func (param (ref func) anyref) (result i32))"),
        ("try", "(func (param funcref (ref any)) (result i32))"),
        ("try", "(func (param funcref eqref) (result i32))"),
        ("try", "(func (param externref anyref) (result i32))"),
    ] {
        let wat = format!(r#"(module (import "lang" "{name}" {wrong}))"#);
        assert_eq!(
            invalid(instantiate(&mut session, &wat)),
            format!("the import `lang.{name}` has another type"),
            "{wrong}"
        );
    }
}
