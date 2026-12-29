//! Compiles the C of `c/` with the definitions of `c/crate.txt`.
#![expect(
    clippy::unwrap_used,
    reason = "a failure here ends the build, with its message"
)]

use std::env;
use std::fs;
use std::process::Command;

fn main() {
    // c/crate.txt and c/sources.txt are there too.
    println!("cargo::rerun-if-changed=c");
    println!("cargo::rerun-if-env-changed=SWASM_SPEC_TEST");
    let [arch, os] =
        ["ARCH", "OS"].map(|part| env::var(format!("CARGO_CFG_TARGET_{part}")).unwrap());
    let (target, assembly) = match (arch.as_str(), os.as_str()) {
        ("x86_64", "linux" | "macos") => ("X86_64", Some("em64")),
        ("aarch64", "linux" | "macos") => ("AARCH64", Some("aarch64")),
        // A file of C, in c/sources.txt.
        ("x86_64", "windows") => ("X86_64", None),
        _ => panic!(
            "swasm runs on Linux and macOS, on x86_64 and aarch64, and on Windows on x86_64, \
             and not on {os} on {arch}"
        ),
    };

    let mut build = cc::Build::new();
    build
        // Also in a debug build, where a debug interpreter would be too slow.
        .opt_level(3)
        .force_frame_pointer(false)
        // The tests compile these files with the warnings on.
        .warnings(false)
        .include("c")
        .define(&format!("BUILD_TARGET_{target}"), None);
    if env::var("CARGO_CFG_TARGET_ENV").unwrap() == "msvc" {
        build.prefer_clang_cl_over_msvc(true);
        let compiler = build.get_compiler();
        assert!(
            compiler.is_like_clang_cl(),
            "swasm needs clang-cl on Windows, and not {}. It comes with LLVM, and with the \
             component \"C++ Clang tools for Windows\" of Visual Studio.",
            compiler.path().display()
        );
        // It ignores the -std of `cc`.
        build.flag("/clang:-std=gnu99");
    } else {
        build.std("gnu99");
    }
    if os == "macos" {
        // Before `get_compiler`, which keeps the version that it finds.
        let (name, version) = deployment_target();
        build.env(name, version);
    }
    if arch == "x86_64" && build.get_compiler().is_like_gnu() {
        // The jumps of the dispatch take no memory operand.
        build.flag("-mindirect-branch-register");
    }

    let definitions = lines("c/crate.txt");
    for definition in &definitions {
        match definition.split_once('=') {
            Some((name, value)) => build.define(name, value),
            None => build.define(definition, None),
        };
    }
    for source in lines("c/sources.txt") {
        let mut words = source.split(' ');
        let file = words.next().unwrap();
        let is_on = words.all(|word| match word {
            "unix" => os != "windows",
            "windows" => os == "windows",
            feature => definitions.contains(&format!("WASM_ENABLE_{feature}=1")),
        });
        if is_on {
            build.file(format!("c/{file}"));
        }
    }
    if let Some(assembly) = assembly {
        build.file(format!("c/runtime/arch/invokeNative_{assembly}.s"));
    }
    // Only for tests/spec/run.py: what the suites import from the host.
    if env::var_os("SWASM_SPEC_TEST").is_some() {
        println!("cargo::rerun-if-changed=tests/libs");
        build
            .define("WASM_ENABLE_SPEC_TEST", "1")
            .define("WASM_ENABLE_LIBC_BUILTIN", "1")
            .file("tests/libs/libc_builtin_wrapper.c");
    }
    build.compile("swasm");
    if os == "windows" {
        // The files from the handle of their directory, and the random numbers.
        println!("cargo::rustc-link-lib=ntdll");
        println!("cargo::rustc-link-lib=bcrypt");
    }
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
