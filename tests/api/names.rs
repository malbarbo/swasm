//! The names of imports and exports that have a meaning for other hosts, or for the C,
//! and have none here.

use swasm::{Import, Session};

use crate::{exports, instantiate, run, session};

/// The toolchains give these to functions that the host calls by itself.
#[test]
fn no_export_is_called_by_its_name() {
    let names = [
        "_start",
        "_initialize",
        "__post_instantiate",
        "__wasm_call_ctors",
        "malloc",
        "free",
        "__new",
        "__pin",
        "__retain",
        "__unpin",
        "__release",
    ];
    let functions: String = names
        .map(|name| format!(r#"(func (export "{name}") (global.set $called (i32.const 1)))"#))
        .concat();
    // With a function of WASI, and without one.
    let wasi = r#"(import "wasi_snapshot_preview1" "proc_exit" (func (param i32)))"#;
    for import in ["", wasi] {
        let wat = format!(
            r#"(module {import} (memory (export "memory") 1)
                (global $called (mut i32) (i32.const 0)) {functions}
                (func (export "run") (if (global.get $called) (then unreachable))))"#
        );
        assert_eq!(run(&mut session(), &wat), Ok(()));
    }
}

/// A module of WASI has to export them as functions of type `[] -> []`, or not at all.
#[test]
fn an_export_with_a_name_of_wasi_can_be_anything() {
    for export in [
        r#"(func (export "_start") (param i32))"#,
        r#"(func (export "_initialize") (result i32) (i32.const 0))"#,
        r#"(func (export "_start")) (func (export "_initialize"))"#,
        r#"(global (export "_start") i32 (i32.const 0))"#,
        r#"(func (export "malloc") (param i64)) (func (export "free"))"#,
        r#"(func (export "__new")) (global (export "__pin") i32 (i32.const 0))"#,
    ] {
        let wat = format!(
            r#"(module (import "wasi_snapshot_preview1" "proc_exit" (func (param i32)))
                (memory (export "memory") 1) {export} (func (export "run")))"#
        );
        assert_eq!(run(&mut session(), &wat), Ok(()), "{export}");
    }
}

#[test]
fn a_memory_does_not_end_where_the_heap_starts() {
    let wat = r#"(module (memory (export "memory") 2)
        (global (export "__data_end") i32 (i32.const 1024))
        (global $sp (mut i32) (i32.const 66560))
        (global (export "__heap_base") i32 (i32.const 66560))
        (func (export "run")
            (if (i32.ne (memory.size) (i32.const 2)) (then unreachable))
            (i32.store (i32.const 131068) (i32.const 1))))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
}

/// A name with a dot before it is not the one without it.
#[test]
fn an_export_has_the_name_of_the_module() {
    let mut session = session();
    let wat = r#"(module (func (export "_start")) (func (export "._start") unreachable))"#;
    let [start, dotted] = exports(&mut session, wat, ["_start", "._start"]);
    assert_eq!(session.call(&start), Ok(()));
    assert!(session.call(&dotted).is_err());
    let instance = instantiate(&mut session, r#"(module (func (export "_start")))"#).unwrap();
    assert!(session.export(instance, "._start").is_none());
}

/// Links a module that imports from `module` what another one exports, and runs it.
fn imports_from(session: &mut Session, module: &str) {
    let exporter = r#"(module
        (func (export "f") (result i32) (i32.const 7))
        (table (export "table") 3 5 funcref)
        (memory (export "memory") 3 4)
        (global (export "global_i32") i32 (i32.const 8))
        (global (export "__heap_base") i32 (i32.const 9))
        (tag (export "e")))"#;
    let names = ["f", "table", "memory", "global_i32", "__heap_base", "e"];
    let values = exports(session, exporter, names);
    let wat = format!(
        r#"(module
            (import "{module}" "proc_exit" (func $f (result i32)))
            (import "{module}" "table" (table $t 3 5 funcref))
            (import "{module}" "memory" (memory 3 4))
            (import "{module}" "global_i32" (global $g i32))
            (import "{module}" "__heap_base" (global $h i32))
            (import "{module}" "e" (tag $e))
            (func $check (param i32 i32)
                (if (i32.ne (local.get 0) (local.get 1)) (then unreachable)))
            (func (export "run")
                (call $check (call $f) (i32.const 7))
                (call $check (table.size $t) (i32.const 3))
                (call $check (memory.size) (i32.const 3))
                (call $check (global.get $g) (i32.const 8))
                (call $check (global.get $h) (i32.const 9))
                (block $caught (try_table (catch $e $caught) (throw $e)) unreachable)))"#
    );
    let values: Vec<_> = values.iter().map(Import::Export).collect();
    let wasm = wat::parse_str(wat).unwrap();
    let instance = session.instantiate(&wasm, &values).unwrap();
    let run = session.export(instance, "run").unwrap();
    assert_eq!(session.call(&run), Ok(()), "{module:?}");
}

#[test]
fn an_import_from_any_module_has_the_value_given() {
    let mut session = session();
    for module in [
        "",
        "env",
        "spectest",
        "foo",
        "wasi_unstable",
        "wasi_snapshot_preview1",
    ] {
        imports_from(&mut session, module);
    }
}
