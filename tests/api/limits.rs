//! The limits of the interpreter, which a valid module can pass.

use swasm::{Error, Limit};

use crate::{EMPTY, instantiate, run, session};

#[test]
fn a_valid_module_that_passes_a_limit_is_not_an_invalid_one() {
    let blocks = 65_536;
    let wat = format!(
        "(module (func {}{}))",
        "block ".repeat(blocks),
        "end ".repeat(blocks)
    );
    let mut session = session();
    let result = instantiate(&mut session, &wat);
    assert_eq!(result.map(drop), Err(Error::Limit(Limit::Blocks)));
    assert_eq!(run(&mut session, EMPTY), Ok(()));
}
