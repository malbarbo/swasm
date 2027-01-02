//! The offset of the call of each frame, which is the one that wasmparser gives.

use swasm::{Frame, HostFunction, Options, Session, Trap, TrapKind};
use wasmparser::{Operator, Parser, Payload};

use crate::{call_run, instantiate, link, run, session, trap, with};

/// The offsets of the calls that are no tail call in the function `index` of `wat`,
/// counted without the imports.
fn calls_of(wat: &str, index: usize) -> Vec<usize> {
    let wasm = wat::parse_str(wat).unwrap();
    let body = Parser::new(0)
        .parse_all(&wasm)
        .filter_map(|payload| match payload.unwrap() {
            Payload::CodeSectionEntry(body) => Some(body),
            _ => None,
        })
        .nth(index)
        .unwrap();
    let operators = body.get_operators_reader().unwrap();
    operators
        .into_iter_with_offsets()
        .map(Result::unwrap)
        .filter(|(operator, _)| {
            matches!(
                operator,
                Operator::Call { .. } | Operator::CallRef { .. } | Operator::CallIndirect { .. }
            )
        })
        .map(|(_, offset)| offset)
        .collect()
}

fn names_and_offsets(frames: &[Frame]) -> Vec<(&str, Option<usize>)> {
    let name = |frame: &Frame| frame.func.as_deref().unwrap().to_string().leak() as &str;
    frames.iter().map(|f| (name(f), f.offset)).collect()
}

/// Traps in each call that `code` makes, which are in the order of the text, and
/// compares the offset of its frame.
fn check_each_call(code: &str) {
    let wat = |left: usize| {
        format!(
            r#"(module
            (type $none (func))
            (type $one (func (param i32) (result i32)))
            (type $two (func (param i64 i32) (result i32 i64)))
            (table funcref (elem $none $one $two))
            (global $left (mut i32) (i32.const {left}))
            (func $count
                (if (i32.eqz (global.get $left)) (then unreachable))
                (global.set $left (i32.sub (global.get $left) (i32.const 1))))
            (func $none (type $none) (call $count))
            (func $one (type $one) (call $count) (local.get 0))
            (func $two (type $two) (call $count) (local.get 1) (local.get 0))
            (func $f (export "run") (local $x i32) (local $y i64) (local $z i32) {code}))"#
        )
    };
    let count = calls_of(&wat(0), 4).len();
    assert!(count > 0);
    for left in 0..count {
        let wat = wat(left);
        let trap = trap(run(&mut session(), &wat));
        assert_eq!(trap.kind, TrapKind::Unreachable);
        let [count, callee, f] = &trap.frames[..] else {
            panic!("{:?}", trap.frames);
        };
        assert_eq!(count.offset, None);
        assert!(callee.offset.is_some());
        assert_eq!(f.offset, Some(calls_of(&wat, 4)[left]), "call {left}");
    }
    assert_eq!(run(&mut session(), &wat(count)), Ok(()));
}

/// The code of a call of each kind to `$none`, `$one` and `$two`.
fn each_kind(code: impl Fn(&str, &str, &str) -> String) -> String {
    let direct = code("call $none", "call $one", "call $two");
    let by_ref = code(
        "ref.func $none call_ref $none",
        "ref.func $one call_ref $one",
        "ref.func $two call_ref $two",
    );
    let indirect = code(
        "i32.const 0 call_indirect (type $none)",
        "i32.const 1 call_indirect (type $one)",
        "i32.const 2 call_indirect (type $two)",
    );
    format!("{direct} {by_ref} {indirect}")
}

#[test]
fn each_call_has_its_offset() {
    check_each_call(&each_kind(|none, one, two| {
        format!(
            "{none} {none}
            i32.const 1 {one} drop
            local.get $x {one} local.set $x
            local.get $x {one} local.tee $z local.set $x
            local.get $x {one} {one} local.get $z {one} i32.add local.set $x
            local.get $y local.get $x {two} local.set $y local.set $x
            i64.const 3 i32.const 4 {two} drop drop"
        )
    }));
}

#[test]
fn a_call_at_the_end_of_a_block_has_its_offset() {
    check_each_call(&each_kind(|none, one, _| {
        format!(
            "block {none} end
            i32.const 1 if {none} end
            i32.const 0 if else {none} end
            loop {none} end
            block (result i32) i32.const 1 {one} end local.set $x
            block $b (result i32) i32.const 1 {one} br $b end local.set $x
            block $b {none} br $b end
            block $b i32.const 0 {one} br_if $b {none} end
            block $b try_table (catch_all $b) {none} end end
            try_table (result i32) i32.const 1 {one} end local.set $x"
        )
    }));
}

/// The loader makes the code again if it does not fit in the first buffer.
#[test]
fn a_call_in_code_that_is_made_again_has_its_offset() {
    let targets = "0 ".repeat(5_000);
    check_each_call(&format!(
        "call $none block i32.const 7 br_table {targets} end call $none"
    ));
    // Each of these needs a copy of the local, and an `int16` does not count so many.
    // The second code copies both `local.get`, so its calls are in other places.
    let copies =
        |times| "local.get $x local.get $x i32.const 1 local.set $x drop drop ".repeat(times);
    let calls = format!("{} call $none ", copies(10)).repeat(8);
    check_each_call(&format!("{calls} {} call $none", copies(33_000)));
}

#[test]
fn the_innermost_frame_has_no_offset() {
    for (code, calls) in [
        ("(func $f (export \"run\") (call $f))", 1),
        (
            "(func $f (param i32) (call $f (local.get 0)))
            (func (export \"run\") (call $f (i32.const 1)))",
            1,
        ),
    ] {
        let wat = format!("(module {code})");
        let trap = trap(run(&mut session(), &wat));
        assert_eq!(trap.kind, TrapKind::StackOverflow);
        assert_eq!(calls_of(&wat, 0).len(), calls);
        assert_eq!(trap.frames[0].offset, None);
        let call = Some(calls_of(&wat, 0)[0]);
        assert!(trap.frames[1..].iter().all(|frame| frame.offset == call));
    }
    let wat = r#"(module (func $g) (func (export "run") (call $g) unreachable))"#;
    let trap = trap(run(&mut session(), wat));
    assert_eq!(trap.frames[0].offset, None);
}

#[test]
fn a_tail_call_leaves_the_offset_of_the_call_of_its_caller() {
    let wat = r#"(module
        (func $run (export "run") (call $f))
        (func $f (return_call $g))
        (func $g unreachable))"#;
    let trap = trap(run(&mut session(), wat));
    assert_eq!(
        names_and_offsets(&trap.frames),
        [("g", None), ("run", Some(calls_of(wat, 0)[0]))]
    );
}

#[test]
fn a_call_of_another_instance_has_its_offset() {
    let inner = r#"(module (func $pad) (func $g unreachable)
        (func $inner (export "inner") (call $pad) (call $g)))"#;
    let outer = r#"(module (import "repl" "inner" (func $inner))
        (func $pad) (func $run (export "run") (call $pad) (call $pad) (call $inner)))"#;
    let mut session = session();
    let instance = instantiate(&mut session, inner).unwrap();
    let export = session.export(instance, "inner").unwrap();
    let instance = link(&mut session, outer, &[&export]).unwrap();
    let trap = trap(call_run(&mut session, instance));
    assert_eq!(
        names_and_offsets(&trap.frames),
        [
            ("g", None),
            ("inner", Some(calls_of(inner, 2)[1])),
            ("run", Some(calls_of(outer, 1)[2])),
        ]
    );
}

/// The host gets the overflow while the outer instance waits for the other one.
#[test]
fn an_overflow_inside_another_instance_has_all_the_offsets() {
    let locals = "i64 ".repeat(1_000);
    let inner = format!(
        r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (elem declare func $f)
        (func $f (param anyref) (local {locals}) (call $f (local.get 0)))
        (func $inner (export "inner") (drop (call $try (ref.func $f) (ref.null any)))))"#
    );
    let outer = r#"(module (import "repl" "inner" (func $inner))
        (func $pad) (func $run (export "run") (call $pad) (call $inner)))"#;
    let try_ = HostFunction::catch_overflow("host", "try", |seen: &mut Vec<Trap>, trap| {
        seen.push(trap);
        Ok(())
    });
    let options = Options {
        max_wasm_stack: 64 << 10,
        ..Options::default()
    };
    let mut session = Session::with_host(Vec::new(), options, vec![try_]).unwrap();
    let instance = instantiate(&mut session, &inner).unwrap();
    let export = session.export(instance, "inner").unwrap();
    let instance = link(&mut session, outer, &[&export]).unwrap();
    assert_eq!(call_run(&mut session, instance), Ok(()));
    let [trap] = &session.state_mut()[..] else {
        panic!("not one overflow");
    };
    let frames = names_and_offsets(&trap.frames);
    let of_f = Some(calls_of(&inner, 0)[0]);
    let (overflow, rest) = frames.split_at(frames.len() - 3);
    assert!(overflow.len() > 1);
    assert_eq!(overflow[0], ("f", None));
    assert!(overflow[1..].iter().all(|frame| *frame == ("f", of_f)));
    assert_eq!(
        rest,
        [
            ("try", None),
            ("inner", Some(calls_of(&inner, 1)[0])),
            ("run", Some(calls_of(outer, 1)[1])),
        ]
    );
}

#[test]
fn a_call_of_the_host_has_its_offset() {
    let wat = r#"(module
        (import "host" "try" (func $try (param funcref anyref) (result i32)))
        (func $pad) (func $run (export "run")
            (call $pad) (drop (call $try (ref.null func) (ref.null any)))))"#;
    let trap = trap(run(&mut with(Options::default()), wat));
    assert_eq!(
        names_and_offsets(&trap.frames),
        [("try", None), ("run", Some(calls_of(wat, 1)[1]))]
    );
}
