//! Why a module did not run to its end.

use std::fmt;

/// Why a [`Session`](crate::Session) or a [`Program`](crate::Program) did not
/// start.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StartError(pub(crate) String);

impl fmt::Display for StartError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "the interpreter did not start: {}", self.0)
    }
}

impl std::error::Error for StartError {}

/// Why a module did not run to its end.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// `proc_exit` of WASI, or an [`Exit`](crate::Exit) of a function of the
    /// host, with its code.
    Exit(i32),
    /// A trap, an exception that nothing caught, or a stop.
    Trap(Trap),
    /// A module that is not valid or does not link. The text says what is wrong,
    /// with the name of the import.
    Invalid(String),
    /// An import that the host was asked for and does not have. Nothing of the
    /// module ran.
    NoImport {
        /// The module of the import.
        module: String,
        /// Its name.
        name: String,
    },
    /// The interpreter had no memory for the module, or reached a limit of its own.
    /// Nothing of the module ran. A smaller one can still fit. The text says what
    /// was full.
    Full(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Exit(code) => write!(f, "exit with code {code}"),
            Error::Trap(trap) => f.write_str(&trap.message),
            Error::Invalid(message) => f.write_str(message),
            Error::NoImport { module, name } => write!(f, "the host has no `{module}.{name}`"),
            Error::Full(limit) => write!(f, "the interpreter has no room for the module: {limit}"),
        }
    }
}

impl std::error::Error for Error {}

/// Code that stopped before its end.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Trap {
    /// What stopped it.
    pub kind: TrapKind,
    /// The words of the interpreter.
    pub message: String,
    /// The calls that were running, innermost first, with those of the functions
    /// of the host, and without those after the first 1,024. There is none for an
    /// exception that nothing caught, or for a stop of a `stopper`.
    pub frames: Vec<Frame>,
}

impl Trap {
    /// The end of code that a stop did not let finish.
    pub(crate) fn interrupt() -> Trap {
        Trap {
            kind: TrapKind::Interrupt,
            message: "interrupt".to_string(),
            frames: Vec::new(),
        }
    }
}

/// What stopped the code.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TrapKind {
    /// A stop, or an `unreachable` after a function of
    /// [`HostFunction::stop_asked`](crate::HostFunction::stop_asked) told the
    /// code of one.
    Interrupt,
    /// The calls filled the stack.
    StackOverflow,
    /// An access outside a linear memory.
    MemoryOutOfBounds,
    /// An integer division by zero.
    IntegerDivisionByZero,
    /// An integer division whose result does not fit.
    IntegerOverflow,
    /// An indirect call of a function of another type.
    BadSignature,
    /// An indirect call of an empty element of a table.
    IndirectCallToNull,
    /// An access outside a table.
    TableOutOfBounds,
    /// The instruction `unreachable`.
    Unreachable,
    /// An object that does not fit in the heap of the collector.
    FullHeap,
    /// An exception that nothing caught.
    UncaughtException,
    /// Anything else, which the message says.
    Other,
}

/// The exception of a `throw` that nothing caught yet.
pub(crate) const UNCAUGHT: &str = "uncaught wasm exception";

impl TrapKind {
    /// What stopped the code, of which the C says only a text.
    pub(crate) fn of(exception: &str) -> TrapKind {
        match exception {
            "wasm operand stack overflow" | "native stack overflow" => TrapKind::StackOverflow,
            "out of bounds memory access" => TrapKind::MemoryOutOfBounds,
            "integer divide by zero" => TrapKind::IntegerDivisionByZero,
            "integer overflow" => TrapKind::IntegerOverflow,
            "indirect call type mismatch" => TrapKind::BadSignature,
            "uninitialized element" => TrapKind::IndirectCallToNull,
            "undefined element" | "out of bounds table access" => TrapKind::TableOutOfBounds,
            "unreachable" => TrapKind::Unreachable,
            UNCAUGHT => TrapKind::UncaughtException,
            "out of memory" | "allocate memory failed" => TrapKind::FullHeap,
            // Such as "create struct object failed".
            _ if exception.starts_with("create ") && exception.ends_with(" failed") => {
                TrapKind::FullHeap
            }
            _ => TrapKind::Other,
        }
    }
}

/// A call that was running when the code stopped.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    /// The name of the module, from its name section.
    pub module: Option<String>,
    /// The name of the function, from the name section.
    pub func: Option<String>,
    /// The index of the function in the module.
    pub index: u32,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_the_c_says_of_a_full_heap_is_known() {
        for exception in [
            "allocate memory failed",
            "create array object failed",
            "create exception object failed",
            "create externref object failed",
            "create rtt type failed",
            "create struct object failed",
            "out of memory",
        ] {
            assert_eq!(TrapKind::of(exception), TrapKind::FullHeap, "{exception}");
        }
    }

    #[test]
    fn an_error_says_what_happened() {
        let import = Error::NoImport {
            module: "m".to_string(),
            name: "f".to_string(),
        };
        for (error, text) in [
            (Error::Exit(3), "exit with code 3"),
            (Error::Trap(Trap::interrupt()), "interrupt"),
            (Error::Invalid("bad".to_string()), "bad"),
            (import, "the host has no `m.f`"),
            (
                Error::Full("no memory".to_string()),
                "the interpreter has no room for the module: no memory",
            ),
        ] {
            assert_eq!(error.to_string(), text);
        }
    }
}
