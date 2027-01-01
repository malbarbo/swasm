//! What links a module to the instances before it.

use std::fmt::Write;

use swasm::{Error, Import, TrapKind};

use crate::{EMPTY, exports, instantiate, invalid, link, run, run_with, session, trap};

#[test]
fn a_null_global_starts_in_the_first_module() {
    let wat = r#"(module
        (type $t (struct))
        (global $g (export "g") (mut (ref null $t)) (ref.null $t))
        (func (export "run") (global.set $g (struct.new $t))))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
}

#[test]
fn an_import_that_the_host_lacks_is_named() {
    let wat = r#"(module (import "env" "nothing" (func)))"#;
    let why = instantiate(&mut session(), wat).map(drop).unwrap_err();
    assert_eq!(why.to_string(), "the host has no `env.nothing`");
    assert!(matches!(why, Error::NoImport { .. }), "{why:?}");
}

#[test]
fn a_custom_section_can_have_a_zero_in_its_name() {
    let wat = r#"(module (@custom "a\00b" "x") (func (export "run")))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
}

#[test]
fn an_import_of_another_type_is_named() {
    let mut session = session();
    let [f, t, m, g, e] = exports(
        &mut session,
        r#"(module (func (export "f")) (table (export "t") 1 funcref) (memory (export "m") 1)
            (global (export "g") i32 (i32.const 0)) (tag (export "e")))"#,
        ["f", "t", "m", "g", "e"],
    );
    for (value, ty) in [
        (&f, "(func (param i32))"),
        (&f, "(global i32)"),
        (&t, "(table 2 funcref)"),
        (&t, "(table 1 anyref)"),
        (&m, "(memory 2)"),
        (&g, "(global (mut i32))"),
        (&g, "(global i64)"),
        (&g, "(func)"),
        (&e, "(tag (param i32))"),
    ] {
        // It would trap if it ran.
        let wat = format!(
            r#"(module (import "repl" "x" {ty}) (func $start unreachable) (start $start))"#
        );
        let message = invalid(link(&mut session, &wat, &[value]));
        assert!(message.contains("`repl.x`"), "{ty}: {message}");
    }
}

/// The message has the names of the module, whatever the export is called.
#[test]
fn an_import_of_another_type_is_named_for_any_name_of_the_export() {
    // One has the start of a trap, and the others are longer than an error of the C, which
    // cuts one of them inside a character.
    let long = ["\u{e9}".repeat(200), format!("x{}", "\u{e9}".repeat(200))];
    for name in ["Exception: unreachable", &long[0], &long[1]] {
        for (export, ty) in [
            ("(func (export NAME))", "(func (param i32))"),
            ("(table (export NAME) 1 funcref)", "(table 2 funcref)"),
            ("(memory (export NAME) 1)", "(memory 2)"),
            (
                "(global (export NAME) i32 (i32.const 0))",
                "(global (mut i32))",
            ),
            ("(tag (export NAME))", "(tag (param i32))"),
        ] {
            let mut session = session();
            let export = export.replace("NAME", &format!("{name:?}"));
            let [value] = exports(&mut session, &format!("(module {export})"), [name]);
            let wat = format!(r#"(module (import "repl" "x" {ty}))"#);
            assert_eq!(
                link(&mut session, &wat, &[&value]),
                Err(Error::Invalid(
                    "the import `repl.x` has another type".to_string()
                )),
                "{export}"
            );
        }
    }
}

#[test]
fn a_module_that_is_not_valid_is_refused() {
    let message = invalid(session().instantiate(b"\0asm\x01\0\0\0\x01", &[]));
    assert!(message.contains("unexpected end"), "{message}");
    // The name of an import is not UTF-8.
    let wasm = b"\0asm\x01\0\0\0\x02\x08\x01\x01\xff\x01a\x02\0\x01";
    let message = invalid(session().instantiate(wasm, &[Import::Host]));
    assert!(message.contains("UTF-8"), "{message}");
}

#[test]
fn a_wrong_count_of_values_is_refused() {
    let none = wat::parse_str(EMPTY).unwrap();
    let two = r#"(module (import "host" "stop" (func (result i32))) (import "a" "b" (func))
        (func $start unreachable) (start $start))"#;
    let two = wat::parse_str(two).unwrap();
    let mut session = session();
    for (wasm, imports, given) in [(&none, 0, 1), (&two, 2, 0), (&two, 2, 1), (&two, 2, 3)] {
        let values: Vec<_> = (0..given).map(|_| Import::Host).collect();
        assert_eq!(
            invalid(session.instantiate(wasm, &values)),
            format!("{given} values for {imports} imports")
        );
    }
}

#[test]
fn the_first_import_that_is_refused_is_the_one_named() {
    let mut session = session();
    let [f] = exports(&mut session, r#"(module (func (export "f")))"#, ["f"]);
    let missing = r#"(import "host" "nothing" (func))"#;
    let wrong = r#"(import "repl" "f" (global i32))"#;
    let why = link(&mut session, &format!("(module {missing} {wrong})"), &[&f]);
    assert!(matches!(why, Err(Error::NoImport { .. })), "{why:?}");
    let why = link(&mut session, &format!("(module {wrong} {missing})"), &[&f]);
    assert_eq!(invalid(why), "the import `repl.f` has another type");
}

/// Two groups of the proposal of compact imports: `a` with a type for each import, and
/// `b` with one for all.
#[test]
fn a_group_of_imports_is_refused() {
    let groups: [&[u8]; 2] = [
        b"\x02\x10\x01\x01a\0\x7f\x02\x01x\x03\x7f\0\x01y\x02\0\x01",
        b"\x02\x0d\x01\x01b\0\x7e\x03\x7e\x01\x02\x01z\x01w",
    ];
    for group in groups {
        let wasm = [b"\0asm\x01\0\0\0", group].concat();
        let values = [Import::Host, Import::Host];
        let message = invalid(session().instantiate(&wasm, &values));
        assert!(message.contains("invalid import kind"), "{message}");
    }
}

#[test]
fn a_run_of_another_type_is_refused() {
    let wat = r#"(module (func (export "run") (param i32)))"#;
    invalid(run(&mut session(), wat));
    let wat = r#"(module (memory (export "run") 1))"#;
    assert_eq!(
        invalid(run(&mut session(), wat)),
        "a call of what is not a function"
    );
}

#[test]
fn a_function_of_a_module_that_trapped_can_be_called() {
    let mut session = session();
    let [f, run] = exports(
        &mut session,
        r#"(module (global $n (mut i32) (i32.const 0))
            (func $f (export "f") (result i32)
                (global.set $n (i32.add (global.get $n) (i32.const 1))) (global.get $n))
            (func (export "run") (drop (call $f)) unreachable))"#,
        ["f", "run"],
    );
    assert_eq!(trap(session.call(&run)).kind, TrapKind::Unreachable);
    let wat = r#"(module (import "repl" "f" (func $f (result i32)))
        (func (export "run")
            (if (i32.ne (call $f) (i32.const 2)) (then unreachable))))"#;
    assert_eq!(run_with(&mut session, wat, &[&f]), Ok(()));
}

#[test]
fn an_export_lives_after_its_instance_is_dropped() {
    let mut session = session();
    let [call] = exports(&mut session, r#"(module (func (export "f")))"#, ["f"]);
    for _ in 0..20 {
        assert_eq!(run(&mut session, EMPTY), Ok(()));
    }
    assert_eq!(session.call(&call), Ok(()));
    let instance = instantiate(&mut session, EMPTY).unwrap();
    assert!(session.export(instance, "f").is_none());
}

#[test]
fn two_sessions_run_in_two_threads() {
    let threads: Vec<_> = (0..4)
        .map(|_| {
            std::thread::spawn(|| {
                let mut session = session();
                let [mut last] = exports(
                    &mut session,
                    r#"(module (func (export "f") (result i32) (i32.const 0)))"#,
                    ["f"],
                );
                for i in 1..=100 {
                    let wat = format!(
                        r#"(module (import "repl" "f" (func $f (result i32)))
                            (func $g (export "f") (result i32) (i32.add (call $f) (i32.const 1)))
                            (func (export "run")
                                (if (i32.ne (call $g) (i32.const {i})) (then unreachable))))"#
                    );
                    let instance = link(&mut session, &wat, &[&last]).unwrap();
                    let run = session.export(instance, "run").unwrap();
                    assert_eq!(session.call(&run), Ok(()));
                    last = session.export(instance, "f").unwrap();
                }
            })
        })
        .collect();
    for thread in threads {
        thread.join().unwrap();
    }
}

#[test]
fn two_sessions_with_the_same_names_have_values_of_their_own() {
    let threads = [1, 2].map(|value| {
        std::thread::spawn(move || {
            for _ in 0..100 {
                let mut session = session();
                let first =
                    format!(r#"(module (func (export "f") (result i32) (i32.const {value})))"#);
                let [f] = exports(&mut session, &first, ["f"]);
                let second = format!(
                    r#"(module (import "repl" "f" (func $f (result i32)))
                        (func (export "run")
                            (if (i32.ne (call $f) (i32.const {value})) (then unreachable))))"#
                );
                assert_eq!(run_with(&mut session, &second, &[&f]), Ok(()));
            }
        })
    });
    for thread in threads {
        thread.join().unwrap();
    }
}

#[test]
fn a_memory_has_the_size_that_its_module_declares() {
    let mut session = session();
    // The globals by which the linker of C says where the heap starts.
    let wat = r#"(module (memory (export "memory") 2)
        (global (export "__data_end") i32 (i32.const 1024))
        (global $sp (mut i32) (i32.const 66560))
        (global (export "__heap_base") i32 (i32.const 66560)))"#;
    let [memory] = exports(&mut session, wat, ["memory"]);
    let wat = r#"(module (import "repl" "memory" (memory 2))
        (func (export "run")
            (if (i32.ne (memory.size) (i32.const 2)) (then unreachable))
            (i32.store (i32.const 100000) (i32.const 1))))"#;
    assert_eq!(run_with(&mut session, wat, &[&memory]), Ok(()));
}

#[test]
fn a_constant_expression_can_compute() {
    let wat = r#"(module
        (global $a i32 (i32.add (i32.const 1) (i32.mul (i32.const 2) (i32.const 3))))
        (global $b i64 (i64.sub (i64.const 1) (i64.const 2)))
        (memory 1)
        (data (offset (i32.add (i32.const 1) (i32.const 1))) "x")
        (func (export "run")
            (if (i32.ne (global.get $a) (i32.const 7)) (then unreachable))
            (if (i64.ne (global.get $b) (i64.const -1)) (then unreachable))
            (if (i32.ne (i32.load8_u (i32.const 2)) (i32.const 120)) (then unreachable))))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
}

#[test]
fn a_function_of_a_module_calls_one_of_an_earlier_module() {
    let mut session = session();
    let [double, count] = exports(
        &mut session,
        r#"(module (global $n (export "count") (mut i32) (i32.const 0))
            (func (export "double") (param i32) (result i32)
                (global.set $n (i32.add (global.get $n) (i32.const 1)))
                (i32.mul (local.get 0) (i32.const 2))))"#,
        ["double", "count"],
    );
    let wat = r#"(module (import "repl" "double" (func $double (param i32) (result i32)))
        (import "repl" "count" (global $count (mut i32)))
        (func (export "run")
            (if (i32.ne (call $double (call $double (i32.const 3))) (i32.const 12))
                (then unreachable))
            (if (i32.ne (global.get $count) (i32.const 2)) (then unreachable))))"#;
    assert_eq!(run_with(&mut session, wat, &[&double, &count]), Ok(()));
}

#[test]
#[should_panic(expected = "an instance of another session")]
fn an_instance_is_good_for_one_session() {
    let instance = instantiate(&mut session(), EMPTY).unwrap();
    session().export(instance, "run");
}

#[test]
fn a_zero_in_the_name_of_an_export_is_a_part_of_it() {
    let wat = r#"(module (func (export "a\00b")) (func (export "a\01b"))
        (func (export "a\010b")) (func (export "c\00")))"#;
    let mut session = session();
    let instance = link(&mut session, wat, &[]).unwrap();
    for name in ["a", "c", "a\u{1}"] {
        assert_eq!(session.export(instance, name), None, "{name:?}");
    }
    for name in ["a\0b", "a\u{1}b", "a\u{1}0b", "c\0"] {
        let func = session.export(instance, name).unwrap();
        assert_eq!(session.call(&func), Ok(()), "{name:?}");
    }
}

#[test]
fn bytes_after_the_last_entry_of_a_section_are_refused() {
    let head = b"\0asm\x01\0\0\0";
    let import = b"\x02\x03\0\0\0";
    // A type, a function, its export as `f`, and its code.
    let export =
        b"\x01\x04\x01\x60\0\0\x03\x02\x01\0\x07\x07\x01\x01f\0\0\xff\xff\x0a\x04\x01\x02\0\x0b";
    for wasm in [&import[..], export] {
        let wasm = [head, wasm].concat();
        let message = invalid(session().instantiate(&wasm, &[]));
        assert!(message.contains("section size mismatch"), "{message}");
    }
}

#[test]
fn a_memory_that_grows_by_a_page_keeps_what_it_has() {
    let wat = r#"(module (memory (export "memory") 1)
        (func (export "run") (local $i i32)
            (loop $grow
                (i32.store (i32.mul (local.get $i) (i32.const 0x10000)) (local.get $i))
                (if (i32.ne (memory.grow (i32.const 1)) (i32.add (local.get $i) (i32.const 1)))
                    (then unreachable))
                ;; The new page has only zeros.
                (if (i32.load offset=0x1fffc (i32.mul (local.get $i) (i32.const 0x10000)))
                    (then unreachable))
                (local.set $i (i32.add (local.get $i) (i32.const 1)))
                (br_if $grow (i32.lt_u (local.get $i) (i32.const 300))))
            (loop $check
                (local.set $i (i32.sub (local.get $i) (i32.const 1)))
                (if (i32.ne (i32.load (i32.mul (local.get $i) (i32.const 0x10000))) (local.get $i))
                    (then unreachable))
                (br_if $check (local.get $i)))))"#;
    assert_eq!(run(&mut session(), wat), Ok(()));
    // It ends where the memory does, also inside what is reserved.
    let wat = r#"(module (memory (export "memory") 1)
        (func (export "run") (drop (memory.grow (i32.const 1)))
            (drop (i32.load (i32.const 0x20000)))))"#;
    assert_eq!(
        trap(run(&mut session(), wat)).kind,
        TrapKind::MemoryOutOfBounds
    );
}

/// The first module gives `f` the type `$sub`, and the second one imports it as
/// `$super` and does not have `$sub`. In the third one it is a `$sub` again.
fn keeps_its_type(first: &str) {
    let mut session = session();
    let [f] = exports(&mut session, first, ["f"]);
    let second = link(
        &mut session,
        r#"(module
            (type $super (sub (func (result i32))))
            (import "repl" "f" (func $f (type $super)))
            (global (export "g") funcref (ref.func $f))
            (table (export "t") 1 funcref)
            (elem (i32.const 0) $f)
            (func (export "get") (result funcref) (ref.func $f)))"#,
        &[&f],
    )
    .unwrap();
    let [g, t, get] = ["g", "t", "get"].map(|name| session.export(second, name).unwrap());
    let third = r#"(module
        (type $super (sub (func (result i32))))
        (type $sub (sub $super (func (result i32))))
        (type $below (sub $sub (func (result i32))))
        (import "repl" "g" (global $g funcref))
        (import "repl" "t" (table $t 1 funcref))
        (import "repl" "get" (func $get (result funcref)))
        (func $check (param i32) (if (i32.eqz (local.get 0)) (then unreachable)))
        (func $is_sub (param funcref)
            (call $check (ref.test (ref $super) (local.get 0)))
            (call $check (ref.test (ref $sub) (local.get 0)))
            (call $check (i32.eqz (ref.test (ref $below) (local.get 0))))
            (call $check (i32.eqz
                (call_ref $sub (ref.cast (ref $sub) (local.get 0))))))
        (func (export "run")
            (call $is_sub (global.get $g))
            (call $is_sub (table.get $t (i32.const 0)))
            (call $is_sub (call $get))
            (call $check (i32.eqz (call_indirect $t (type $super) (i32.const 0))))
            (call $check (i32.eqz (call_indirect $t (type $sub) (i32.const 0)))))
        (func (export "below")
            (drop (call_indirect $t (type $below) (i32.const 0)))))"#;
    let third = link(&mut session, third, &[&g, &t, &get]).unwrap();
    let [run, below] = ["run", "below"].map(|name| session.export(third, name).unwrap());
    assert_eq!(session.call(&run), Ok(()));
    assert_eq!(
        trap(session.call(&below)).message,
        "indirect call type mismatch"
    );
}

#[test]
fn a_function_imported_under_a_super_type_keeps_its_type() {
    keeps_its_type(
        r#"(module
            (type $super (sub (func (result i32))))
            (type $sub (sub $super (func (result i32))))
            (func (export "f") (type $sub) (i32.const 0)))"#,
    );
}

/// The function `stop` of the host gives 0, as no stop was asked for.
#[test]
fn a_function_of_the_host_imported_under_a_super_type_keeps_its_type() {
    keeps_its_type(
        r#"(module
            (type $super (sub (func (result i32))))
            (type $sub (sub $super (func (result i32))))
            (import "host" "stop" (func $f (type $sub)))
            (export "f" (func $f)))"#,
    );
}

/// Each type is in a group of its own and refers to the one before it.
#[test]
fn the_type_of_an_import_can_refer_to_many_others() {
    let mut types = String::from("(type $t0 (func))");
    for i in 1..3000 {
        write!(types, "(type $t{i} (func (param (ref null $t{}))))", i - 1).unwrap();
    }
    let mut session = session();
    let first = format!(r#"(module {types} (func (export "f") (type $t2999)))"#);
    let [f] = exports(&mut session, &first, ["f"]);
    let second = format!(
        r#"(module {types} (import "repl" "f" (func $f (type $t2999)))
            (func (export "run") (call $f (ref.null $t2998))))"#
    );
    assert_eq!(run_with(&mut session, &second, &[&f]), Ok(()));
}

#[test]
fn a_tail_call_to_another_module_takes_no_stack() {
    let mut session = session();
    let first = r#"(module
        (type $f (func (param i32) (result i32)))
        (table $t (export "t") 1 funcref)
        (func $even (export "even") (type $f)
            (if (i32.eqz (local.get 0)) (then (return (i32.const 1))))
            (return_call_indirect $t (type $f)
                (i32.sub (local.get 0) (i32.const 1)) (i32.const 0))))"#;
    let [t, even] = exports(&mut session, first, ["t", "even"]);
    let second = r#"(module
        (type $f (func (param i32) (result i32)))
        (import "repl" "t" (table $t 1 funcref))
        (import "repl" "even" (func $even (type $f)))
        (elem (i32.const 0) $odd)
        (func $odd (type $f)
            (if (i32.eqz (local.get 0)) (then (return (i32.const 0))))
            (return_call $even (i32.sub (local.get 0) (i32.const 1))))
        (func (export "run")
            (if (i32.ne (call $even (i32.const 1000000)) (i32.const 1)) (then unreachable))
            (if (i32.ne (call $odd (i32.const 1000000)) (i32.const 0)) (then unreachable))))"#;
    assert_eq!(run_with(&mut session, second, &[&t, &even]), Ok(()));
}
