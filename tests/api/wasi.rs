//! The WASI of the options.

use std::path::PathBuf;

use swasm::{Dir, Error, Options, Session, Wasi};

use crate::guest::{DIR, EBADF, Guest, Temporary};
use crate::{exports, run, run_with, session, with, with_wasi};

/// Says how many texts `list` of WASI has and the bytes that they take, by a
/// trap when they are not `count` and `size`.
fn sizes(list: &str, count: usize, size: usize) -> String {
    format!(
        r#"(module (import "wasi_snapshot_preview1" "{list}"
                (func $sizes (param i32 i32) (result i32)))
            (memory (export "memory") 1)
            (func (export "run")
                (if (call $sizes (i32.const 0) (i32.const 4)) (then unreachable))
                (if (i32.ne (i32.load (i32.const 0)) (i32.const {count})) (then unreachable))
                (if (i32.ne (i32.load (i32.const 4)) (i32.const {size})) (then unreachable))))"#
    )
}

#[test]
fn the_modules_see_the_arguments_and_the_environment() {
    let mut session = with(with_wasi(|wasi| {
        wasi.args = vec!["toy".to_string(), "x".to_string()];
        wasi.env = vec![("A".to_string(), "bc".to_string())];
    }));
    // Each text ends in a 0.
    assert_eq!(run(&mut session, &sizes("args_sizes_get", 2, 6)), Ok(()));
    assert_eq!(run(&mut session, &sizes("environ_sizes_get", 1, 5)), Ok(()));
}

#[test]
fn a_file_that_a_module_opens_is_open_in_the_next() {
    let dir = Dir {
        host: PathBuf::from(env!("CARGO_MANIFEST_DIR")),
        guest: "/src".to_string(),
    };
    let mut session = with(with_wasi(|wasi| wasi.dirs = vec![dir]));
    // The first descriptor after the stdio is the directory.
    let opens = r#"(module (import "wasi_snapshot_preview1" "path_open"
            (func $open (param i32 i32 i32 i32 i32 i64 i64 i32 i32) (result i32)))
        (memory (export "memory") 1) (data (i32.const 16) "Cargo.toml")
        (global $fd (export "fd") (mut i32) (i32.const -1))
        (func (export "run")
            (if (call $open (i32.const 3) (i32.const 0) (i32.const 16) (i32.const 10)
                    (i32.const 0) (i64.const 2) (i64.const 0) (i32.const 0) (i32.const 0))
                (then unreachable))
            (global.set $fd (i32.load (i32.const 0)))))"#;
    let reads = r#"(module (import "wasi_snapshot_preview1" "fd_read"
            (func $read (param i32 i32 i32 i32) (result i32)))
        (import "repl" "fd" (global $fd (mut i32)))
        (memory (export "memory") 1) (data (i32.const 0) "\10\00\00\00\0b\00\00\00")
        (func (export "run")
            (if (call $read (global.get $fd) (i32.const 0) (i32.const 1) (i32.const 8))
                (then unreachable))
            ;; "[pac", of "[package]"
            (if (i32.ne (i32.load (i32.const 16)) (i32.const 0x6361705b))
                (then unreachable))))"#;
    let [run, fd] = exports(&mut session, opens, ["run", "fd"]);
    assert_eq!(session.call(&run), Ok(()));
    assert_eq!(run_with(&mut session, reads, &[&fd]), Ok(()));
}

#[test]
fn a_directory_that_is_not_there_is_refused() {
    let start = |host: &str, guest: &str| {
        let dir = Dir {
            host: host.into(),
            guest: guest.to_string(),
        };
        let options = with_wasi(|wasi| wasi.dirs = vec![dir]);
        Session::new(options).map(drop).unwrap_err().to_string()
    };
    let dir = Temporary::new();
    let host = |name: &str| dir.path().join(name).to_str().unwrap().to_string();
    let refused = |why: &str, host: &str| {
        let text = format!("the interpreter did not start: cannot open a directory: {why}: {host}");
        assert_eq!(start(host, "/"), text);
    };
    refused("no such file or directory", &host("none"));
    std::fs::write(host("file"), "").unwrap();
    refused("not a directory", &host("file"));
    let under = if cfg!(windows) {
        "no such file or directory"
    } else {
        "not a directory"
    };
    refused(under, &host("file/x"));
    // A text that does not fit loses the end of the path, and not the reason.
    let message = start(&host(&"n/".repeat(200)), "/");
    assert!(
        message.contains(": no such file or directory: "),
        "{message}"
    );
    let message = start("/", "a\0b");
    assert!(message.contains("nul byte"), "{message}");
}

#[cfg(unix)]
#[test]
fn a_directory_that_can_not_be_read_is_refused() {
    use std::os::unix::fs::PermissionsExt;

    let dir = Temporary::new();
    let closed = dir.path().join("closed");
    std::fs::create_dir(&closed).unwrap();
    let access = |mode| std::fs::set_permissions(&closed, PermissionsExt::from_mode(mode)).unwrap();
    access(0);
    // The directory, and what is in it.
    let messages = [closed.clone(), closed.join("x")].map(|host| {
        let guest = "/".to_string();
        let options = with_wasi(|wasi| wasi.dirs = vec![Dir { host, guest }]);
        Session::new(options).map(drop).unwrap_err().to_string()
    });
    access(0o700);
    for message in messages {
        assert!(message.contains(": permission denied: "), "{message}");
    }
}

#[test]
fn a_module_may_see_a_directory_by_any_path() {
    let dir = Temporary::new();
    std::fs::write(dir.path().join("a"), "abc").unwrap();
    let names = ["a::b", "c:", "::", "", "/", "/ção"];
    let dirs = names.map(|name| Dir {
        host: dir.path().to_path_buf(),
        guest: name.to_string(),
    });
    let mut guest = Guest::new(with_wasi(|wasi| wasi.dirs = dirs.to_vec()));
    for (fd, name) in (DIR..).zip(names) {
        assert_eq!(guest.directory_name(fd), Ok(name.to_string()));
    }
    let after = DIR + names.len() as i32;
    assert_eq!(guest.directory_name(after), Err(EBADF));
    let fd = guest.open("a", 0, 0).unwrap();
    assert_eq!(guest.read(fd, &[9]), Ok("abc".to_string()));
}

/// The other systems have no such name.
#[cfg(target_os = "linux")]
#[test]
fn a_directory_of_the_host_may_have_a_name_that_is_not_utf_8() {
    use std::os::unix::ffi::OsStrExt;

    let dir = Temporary::new();
    let host = dir.path().join(std::ffi::OsStr::from_bytes(b"a\xe7::b"));
    std::fs::create_dir(&host).unwrap();
    std::fs::write(host.join("a"), "abc").unwrap();
    let mut guest = Guest::in_dir(&host);
    let fd = guest.open("a", 0, 0).unwrap();
    assert_eq!(guest.read(fd, &[9]), Ok("abc".to_string()));
}

#[test]
fn without_wasi_a_module_has_only_proc_exit() {
    let mut session = with(Options::default());
    for name in ["fd_close", "args_sizes_get"] {
        let wat = format!(
            r#"(module (import "wasi_snapshot_preview1" "{name}"
                (func (param i32 i32) (result i32))) (func (export "run")))"#
        );
        let why = run(&mut session, &wat).unwrap_err();
        assert!(matches!(why, Error::NoImport { .. }), "{why:?}");
    }
    let exits = r#"(module
        (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
        (memory (export "memory") 1) (func (export "run") (call $exit (i32.const 3))))"#;
    assert_eq!(run(&mut session, exits), Err(Error::Exit(3)));
    drop(session);
    // The stdio of the process is still open.
    Wasi::inherit_stdio().unwrap();
}

#[test]
fn an_import_with_a_zero_after_its_name_is_another() {
    let wat = r#"(module
        (import "wasi_snapshot_preview1" "proc_raise\00" (func (param i32) (result i32)))
        (func (export "run")))"#;
    let why = run(&mut session(), wat).unwrap_err();
    assert!(
        matches!(&why, Error::NoImport { name, .. } if name == "proc_raise\0"),
        "{why:?}"
    );
}

#[test]
fn an_import_with_a_line_before_its_name_is_another() {
    let wat = r#"(module (import "wasi_snapshot_preview1" "_proc_raise" (func (param i32) (result i32)))
        (func (export "run")))"#;
    let why = run(&mut session(), wat).unwrap_err();
    assert!(matches!(why, Error::NoImport { .. }), "{why:?}");
}

#[test]
fn the_older_name_of_wasi_ends_the_code_too() {
    let wat = r#"(module (import "wasi_unstable" "proc_exit" (func $exit (param i32)))
        (memory (export "memory") 1) (func (export "run") (call $exit (i32.const 3))))"#;
    assert_eq!(run(&mut session(), wat), Err(Error::Exit(3)));
}
