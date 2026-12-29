//! Compiles the C of `c/` with the definitions of `c/crate.txt`.
#![expect(
    clippy::unwrap_used,
    reason = "a failure here ends the build, with its message"
)]

use std::env;
use std::fs;
use std::process::Command;

/// The files that have nothing with the definitions of the crate. The archiver of
/// macOS warns of each.
const EMPTY: [&str; 2] = ["platform/posix_blocking_op.c", "util/ems_hmu.c"];

fn main() {
    // c/crate.txt and c/sources.txt are there too.
    println!("cargo::rerun-if-changed=c");
    println!("cargo::rerun-if-env-changed=SWASM_SPEC_TEST");
    let [arch, os] =
        ["ARCH", "OS"].map(|part| env::var(format!("CARGO_CFG_TARGET_{part}")).unwrap());
    let (target, assembly) = match (arch.as_str(), os.as_str()) {
        ("x86_64", "linux") => ("X86_64", "em64"),
        ("aarch64", "linux") => ("AARCH64", "aarch64"),
        ("x86_64", "macos") => ("X86_64", "em64"),
        ("aarch64", "macos") => ("AARCH64", "aarch64"),
        _ => panic!(
            "swasm runs on Linux and macOS, on x86_64 and aarch64, and not on {os} on {arch}"
        ),
    };

    let mut build = cc::Build::new();
    build
        .std("gnu99")
        // Also in a debug build, where a debug interpreter would be too slow.
        .opt_level(3)
        .force_frame_pointer(false)
        // The tests compile these files with the warnings on.
        .warnings(false)
        .include("c")
        .define(&format!("BUILD_TARGET_{target}"), None);
    if os == "macos" {
        // Before `get_compiler`, which keeps the version that it finds.
        let (name, version) = deployment_target();
        build.env(name, version);
    }
    if arch == "x86_64" && build.get_compiler().is_like_gnu() {
        // The jumps of the dispatch take no memory operand.
        build.flag("-mindirect-branch-register");
    }

    let mut definitions = lines("c/crate.txt");
    if os == "macos" {
        definitions.retain(|definition| definition != "WASM_HAVE_MREMAP=1");
    }
    for definition in &definitions {
        match definition.split_once('=') {
            Some((name, value)) => build.define(name, value),
            None => build.define(definition, None),
        };
    }
    for source in lines("c/sources.txt") {
        let (file, feature) = match source.split_once(' ') {
            Some((file, feature)) => (file, Some(feature)),
            None => (source.as_str(), None),
        };
        if EMPTY.contains(&file) {
            continue;
        }
        if feature.is_none_or(|f| definitions.contains(&format!("WASM_ENABLE_{f}=1"))) {
            build.file(format!("c/{file}"));
        }
    }
    build.file(format!("c/runtime/arch/invokeNative_{assembly}.s"));
    // Only for tests/spec/run.py: what the suites import from the host.
    if env::var_os("SWASM_SPEC_TEST").is_some() {
        println!("cargo::rerun-if-changed=tests/libs");
        build
            .define("WASM_ENABLE_SPEC_TEST", "1")
            .define("WASM_ENABLE_LIBC_BUILTIN", "1")
            .file("tests/libs/libc_builtin_wrapper.c");
    }
    build.compile("swasm");
}

/// The variable that names the oldest macOS of the program, and the version. `cc`
/// alone takes the one of the SDK, and the program would have code that the system
/// of Rust does not run.
fn deployment_target() -> (String, String) {
    println!("cargo::rerun-if-env-changed=MACOSX_DEPLOYMENT_TARGET");
    let output = Command::new(env::var_os("RUSTC").unwrap())
        .args(["--print", "deployment-target", "--target"])
        .arg(env::var_os("TARGET").unwrap())
        .output()
        .unwrap();
    let text = String::from_utf8(output.stdout).unwrap();
    let (name, version) = text.trim().split_once('=').unwrap();
    (name.to_string(), version.to_string())
}

/// The lines of the file at `path`, without the comments.
fn lines(path: &str) -> Vec<String> {
    let text = fs::read_to_string(path).unwrap_or_else(|error| panic!("{path}: {error}"));
    let lines = text.lines().filter(|line| !line.starts_with('#'));
    lines.map(str::to_string).collect()
}
