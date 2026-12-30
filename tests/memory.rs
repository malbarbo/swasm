//! The memory of the process is what this test looks at, so it has a binary of
//! its own.

use swasm::{Import, Options, Session};

/// Runs a session whose modules return, trap, do not start and do not link.
fn session() {
    let mut session = Session::new(Options::inherit_stdio().unwrap()).unwrap();
    for (module, imports, returns) in [
        (
            r#"(type $t (struct (field i64))) (global $g (mut (ref null $t)) (ref.null $t))
               (func (export "run") (global.set $g (struct.new $t (i64.const 1))))"#,
            0,
            true,
        ),
        (r#"(func (export "run") unreachable)"#, 0, false),
        (
            r#"(func $f unreachable) (start $f) (func (export "run"))"#,
            0,
            false,
        ),
        (
            r#"(import "wasi_snapshot_preview1" "fd_close" (func)) (func (export "run"))"#,
            1,
            false,
        ),
        (r#"(func (export "run") (drop (i32.const 1)))"#, 0, true),
    ] {
        let wasm = wat::parse_str(format!("(module {module})")).unwrap();
        for _ in 0..4 {
            let instance = session.instantiate(&wasm, &vec![Import::Host; imports]);
            let ended = instance.and_then(|instance| {
                let run = session.export(instance, "run").unwrap();
                session.call(&run)
            });
            assert_eq!(ended.is_ok(), returns, "{module}: {ended:?}");
        }
    }
}

/// The memory of the process, in KiB.
#[cfg(target_os = "macos")]
fn resident() -> usize {
    let pid = std::process::id().to_string();
    let mut ps = std::process::Command::new("ps");
    let output = ps.args(["-o", "rss=", "-p", &pid]).output().unwrap();
    let text = String::from_utf8(output.stdout).unwrap();
    text.trim().parse().unwrap()
}

/// The memory of the process, in KiB.
#[cfg(windows)]
fn resident() -> usize {
    let mut list = std::process::Command::new("tasklist");
    let output = list.args(["/FO", "CSV", "/NH"]).output().unwrap();
    let text = String::from_utf8_lossy(&output.stdout);
    // "api.exe","32","Console","1","18,452 K", where the comma is of the country.
    let pid = std::process::id().to_string();
    let mut lines = text.lines().map(|line| line.split("\",\""));
    let mut line = lines.find(|line| line.clone().nth(1) == Some(&pid));
    let memory = line.as_mut().and_then(|line| line.nth(4)).unwrap();
    let digits: String = memory.chars().filter(char::is_ascii_digit).collect();
    digits.parse().unwrap()
}

/// The memory of the process, in KiB.
#[cfg(target_os = "linux")]
fn resident() -> usize {
    let status = std::fs::read_to_string("/proc/self/status").unwrap();
    let line = status.lines().find_map(|l| l.strip_prefix("VmRSS:"));
    let kib = line.and_then(|l| l.split_whitespace().next()).unwrap();
    kib.parse().unwrap()
}

#[test]
fn the_memory_of_a_session_goes_with_it() {
    for _ in 0..100 {
        session();
    }
    // A leak grows in every measure. Windows also adds some MiB, once, to the first
    // run of a new program.
    let grown = (0..5).map(|_| {
        let before = resident();
        for _ in 0..400 {
            session();
        }
        let grown = resident().saturating_sub(before);
        println!("{grown} KiB more, of {before}");
        grown
    });
    let least = grown.min().unwrap();
    // Less than a KiB for each.
    assert!(least < 400, "{least} KiB more");
}
