//! The limits of the interpreter, which a valid module can pass.

use swasm::{Error, Limit};

use crate::{EMPTY, instantiate, run, session};

/// One more than 16 bits have.
const TOO_MANY: usize = 65_536;

/// The type of a function with `params` and `results`.
fn types(params: &str, results: &str) -> String {
    format!("(type (func (param {params}) (result {results})))")
}

fn function(body: &str) -> String {
    format!("(func {body})")
}

#[test]
fn a_module_that_passes_a_limit_says_which() {
    let mut session = session();
    let i32s = "i32 ".repeat(TOO_MANY);
    let half_of_the_references = "(ref null 0) ".repeat(TOO_MANY / 2);
    let chain: String = (1..=TOO_MANY)
        .map(|i| format!("(type (sub {} (func)))", i - 1))
        .collect();
    let locals = |count: usize| function(&format!("(local {})", "i32 ".repeat(count)));
    let started = |function: String| function + "(start 0)";
    for (fields, limit) in [
        (types(&i32s, ""), Limit::Parameters),
        (types("", &i32s), Limit::Results),
        (
            format!("(type (struct (field {})))", "i8 ".repeat(TOO_MANY)),
            Limit::Fields,
        ),
        (
            "(type (func))".to_string() + &types(&half_of_the_references, &half_of_the_references),
            Limit::TypeReferences,
        ),
        ("(type (func))".repeat(TOO_MANY), Limit::EqualTypes),
        (
            format!("(rec {})", "(type (func))".repeat(TOO_MANY)),
            Limit::GroupTypes,
        ),
        (format!("(type (sub (func))){chain}"), Limit::TypeDepth),
        (locals(TOO_MANY), Limit::Locals),
        (
            function(&("i32.const 0 ".repeat(TOO_MANY) + &"drop ".repeat(TOO_MANY))),
            Limit::OperandStack,
        ),
        (
            function(&("block ".repeat(TOO_MANY) + &"end ".repeat(TOO_MANY))),
            Limit::Blocks,
        ),
        (started(locals(TOO_MANY / 2)), Limit::FunctionSize),
    ] {
        let result = instantiate(&mut session, &format!("(module {fields})"));
        assert_eq!(result.map(drop), Err(Error::Limit(limit)));
    }
    assert_eq!(run(&mut session, EMPTY), Ok(()));
}

/// Other tools refuse these sizes, which the specification allows.
#[test]
fn a_large_module_within_the_limits_runs() {
    let name = "n".repeat(100_001);
    let wat = format!(
        r#"(module {} {}
            (type (struct (field {})))
            (func (export "{name}"))
            (func (export "run")))"#,
        types(&"i32 ".repeat(1_001), ""),
        types("", &"i32 ".repeat(1_001)),
        "i8 ".repeat(10_001),
    );
    assert_eq!(run(&mut session(), &wat), Ok(()));
}
