//! The crate, with modules written by hand.

mod files;
mod guest;
mod host;
mod limits;
mod link;
mod names;
mod offsets;
mod overflow;
mod program;
mod stop;
mod trap;
mod wasi;

use std::fs::File;
use std::io;
#[cfg(unix)]
use std::os::fd::OwnedFd as OwnedHandle;
#[cfg(windows)]
use std::os::windows::io::OwnedHandle;

use swasm::{Error, Export, HostFunction, Import, InstanceId, Options, Session, Trap, Wasi};
use wasmparser::{Parser, Payload};

/// The functions of the sessions of the tests: `stop`, which says if a stop was
/// asked for, and `try`, which catches a stack overflow.
fn functions<T: 'static>() -> Vec<HostFunction<T>> {
    vec![
        HostFunction::stop_asked("host", "stop"),
        HostFunction::catch_overflow("host", "try", |_, _| Ok(())),
    ]
}

fn with(options: Options) -> Session {
    let mut session = Session::with_host((), options, functions()).unwrap();
    session.start();
    session
}

/// A session with the stdio of the process.
fn session() -> Session {
    with(Options::inherit_stdio().unwrap())
}

/// The options with the stdio of the process, but for what `change` changes.
fn with_wasi(change: impl FnOnce(&mut Wasi)) -> Options {
    let mut options = Options::inherit_stdio().unwrap();
    change(options.wasi.as_mut().unwrap());
    options
}

/// Instantiates `wat`. Its imports of `repl` are `exports`, in their order, and
/// the others are of the host.
fn link<T>(session: &mut Session<T>, wat: &str, exports: &[&Export]) -> Result<InstanceId, Error> {
    let wasm = wat::parse_str(wat).unwrap();
    let mut exports = exports.iter();
    let mut imports = Vec::new();
    for payload in Parser::new(0).parse_all(&wasm) {
        if let Payload::ImportSection(section) = payload.unwrap() {
            imports.extend(
                section
                    .into_imports()
                    .map(|import| match import.unwrap().module {
                        "repl" => Import::Export(exports.next().unwrap()),
                        _ => Import::Host,
                    }),
            );
        }
    }
    assert!(exports.next().is_none());
    session.instantiate(&wasm, &imports)
}

/// Instantiates `wat`, whose imports are all of the host.
fn instantiate<T>(session: &mut Session<T>, wat: &str) -> Result<InstanceId, Error> {
    link(session, wat, &[])
}

/// Instantiates `wat`, linked to `exports`, and calls its `run`.
fn run_with<T>(session: &mut Session<T>, wat: &str, exports: &[&Export]) -> Result<(), Error> {
    let instance = link(session, wat, exports)?;
    call_run(session, instance)
}

fn call_run<T>(session: &mut Session<T>, instance: InstanceId) -> Result<(), Error> {
    let run = session.export(instance, "run").unwrap();
    session.call(&run)
}

/// Instantiates `wat` and calls its `run`.
fn run<T>(session: &mut Session<T>, wat: &str) -> Result<(), Error> {
    run_with(session, wat, &[])
}

/// The exports `names` of a module whose imports are all of the host.
fn exports<T, const N: usize>(
    session: &mut Session<T>,
    wat: &str,
    names: [&str; N],
) -> [Export; N] {
    let instance = instantiate(session, wat).unwrap();
    names.map(|name| session.export(instance, name).unwrap())
}

fn trap<T>(result: Result<T, Error>) -> Trap {
    match result.map(drop) {
        Err(Error::Trap(trap)) => trap,
        other => panic!("not a trap: {other:?}"),
    }
}

fn invalid<T>(result: Result<T, Error>) -> String {
    match result.map(drop) {
        Err(Error::Invalid(message)) => message,
        other => panic!("not invalid: {other:?}"),
    }
}

const EMPTY: &str = r#"(module (func (export "run")))"#;

/// A module for the tests of a stop. It writes a byte, and then asks at each turn.
const LOOP: &str = r#"(module $forever
    (import "wasi_snapshot_preview1" "fd_write"
        (func $write (param i32 i32 i32 i32) (result i32)))
    (import "host" "stop" (func $stop (result i32)))
    (memory (export "memory") 1)
    (data (i32.const 0) "\08\00\00\00\01\00\00\00.")
    (func $spin (export "run")
        (drop (call $write (i32.const 1) (i32.const 0) (i32.const 1) (i32.const 16)))
        (loop $l (if (call $stop) (then unreachable)) (br $l))))"#;

/// An end of a pipe, as the stdio of the options.
fn file(end: impl Into<OwnedHandle>) -> File {
    File::from(end.into())
}

/// The reader of a pipe, and the options of a WASI that writes to it.
fn with_stdout_to_a_pipe() -> (io::PipeReader, Options) {
    let (reader, writer) = io::pipe().unwrap();
    let options = with_wasi(|wasi| wasi.stdout = file(writer));
    (reader, options)
}
