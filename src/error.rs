//! Why a module did not run to its end.

use std::fmt;

use crate::ffi::{self, CError, CException, ExceptionId};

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
    /// The interpreter had no memory for the module, or no number for its functions
    /// or its types, which it gives to those of all the modules. Nothing of the
    /// module ran. A smaller one can still fit. The text says what was full.
    Full(String),
    /// A valid module that passes a limit of the interpreter. Nothing of it ran.
    Limit(Limit),
}

/// A limit of the interpreter, which the specification does not have. A cell has 32
/// bits: an `i64` takes two of them, and so does a reference where a pointer has 64
/// bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Limit {
    /// The parameters of a function take more than 65,535 cells.
    Parameters,
    /// The results of a function take more than 65,535 cells.
    Results,
    /// A struct has more than 65,535 fields.
    Fields,
    /// More than 65,535 of the parameters and the results of a function are
    /// references with the index of a type.
    TypeReferences,
    /// More than 65,535 types are equal.
    EqualTypes,
    /// A recursive group has more than 65,535 types.
    GroupTypes,
    /// A type has more than 65,535 types over it.
    TypeDepth,
    /// The parameters and the locals of a function take more than 65,535 cells.
    Locals,
    /// The operands of a function take more than 65,535 cells at one time.
    OperandStack,
    /// A function has more than 65,535 blocks inside one another, with its own.
    Blocks,
    /// The parameters, the locals and the operands of a function take more than
    /// about 32,767 cells.
    FunctionSize,
}

impl Limit {
    /// The `WASMLimit` of the C.
    fn of(limit: u32) -> Limit {
        match limit {
            1 => Limit::Parameters,
            2 => Limit::Results,
            3 => Limit::Fields,
            4 => Limit::TypeReferences,
            5 => Limit::EqualTypes,
            6 => Limit::GroupTypes,
            7 => Limit::TypeDepth,
            8 => Limit::Locals,
            9 => Limit::OperandStack,
            10 => Limit::Blocks,
            11 => Limit::FunctionSize,
            _ => unreachable!("the C has no limit {limit}"),
        }
    }
}

impl fmt::Display for Limit {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            Limit::Parameters => "the parameters of a function",
            Limit::Results => "the results of a function",
            Limit::Fields => "the fields of a struct",
            Limit::TypeReferences => "the references to types in a function type",
            Limit::EqualTypes => "the types that are equal",
            Limit::GroupTypes => "the types of a recursive group",
            Limit::TypeDepth => "the types over a type",
            Limit::Locals => "the locals of a function",
            Limit::OperandStack => "the operands of a function",
            Limit::Blocks => "the blocks inside one another",
            Limit::FunctionSize => "the locals and the operands of a function",
        })
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Exit(code) => write!(f, "exit with code {code}"),
            Error::Trap(trap) => f.write_str(&trap.message),
            Error::Invalid(message) => f.write_str(message),
            Error::NoImport { module, name } => write!(f, "the host has no `{module}.{name}`"),
            Error::Full(limit) => write!(f, "the interpreter has no room for the module: {limit}"),
            Error::Limit(limit) => {
                write!(f, "the module passes a limit of the interpreter: {limit}")
            }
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

impl TrapKind {
    /// What the number of an exception of the C says.
    pub(crate) fn of(exception: ExceptionId) -> TrapKind {
        match exception {
            ExceptionId::OPERAND_STACK_OVERFLOW | ExceptionId::NATIVE_STACK_OVERFLOW => {
                TrapKind::StackOverflow
            }
            ExceptionId::MEMORY_OUT_OF_BOUNDS => TrapKind::MemoryOutOfBounds,
            ExceptionId::INTEGER_DIVIDE_BY_ZERO => TrapKind::IntegerDivisionByZero,
            ExceptionId::INTEGER_OVERFLOW => TrapKind::IntegerOverflow,
            ExceptionId::CALL_TYPE_MISMATCH => TrapKind::BadSignature,
            ExceptionId::UNINITIALIZED_ELEMENT => TrapKind::IndirectCallToNull,
            ExceptionId::UNDEFINED_ELEMENT | ExceptionId::TABLE_OUT_OF_BOUNDS => {
                TrapKind::TableOutOfBounds
            }
            ExceptionId::UNREACHABLE => TrapKind::Unreachable,
            ExceptionId::UNCAUGHT => TrapKind::UncaughtException,
            ExceptionId::ALLOCATE_MEMORY
            | ExceptionId::OUT_OF_MEMORY
            | ExceptionId::CREATE_RTT_TYPE
            | ExceptionId::CREATE_RTT_OBJECT
            | ExceptionId::CREATE_STRUCT
            | ExceptionId::CREATE_ARRAY
            | ExceptionId::CREATE_FUNC
            | ExceptionId::CREATE_EXTERNREF
            | ExceptionId::CREATE_EXTERN
            | ExceptionId::CREATE_ANYREF
            | ExceptionId::CREATE_EXCEPTION
            | ExceptionId::CREATE_STRING
            | ExceptionId::CREATE_STRINGREF
            | ExceptionId::CREATE_STRINGVIEW_WTF8
            | ExceptionId::CREATE_STRINGVIEW_WTF16
            | ExceptionId::CREATE_STRINGVIEW_ITER
            | ExceptionId::CREATE_EXEC_ENV => TrapKind::FullHeap,
            _ => TrapKind::Other,
        }
    }
}

/// An exception of the C, which ended code.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct Exception {
    pub id: ExceptionId,
    /// Only for who reads it.
    pub text: String,
}

impl Exception {
    fn new(id: ExceptionId, text: &str) -> Exception {
        // The C writes it before the text of an exception of an instance.
        let text = text.strip_prefix("Exception: ").unwrap_or(text);
        Exception {
            id,
            text: text.to_string(),
        }
    }

    pub fn of(exception: &CException) -> Exception {
        Exception::new(exception.id, &ffi::text_of(&exception.text))
    }

    pub fn kind(&self) -> TrapKind {
        TrapKind::of(self.id)
    }
}

/// Why a module was not loaded or instantiated.
#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Failure {
    /// Its code stopped, or what comes before it: a segment, or the initializer
    /// of a global.
    Ran(Exception),
    NoMemory(String),
    Limit(Limit),
    /// It is not valid, or does not link.
    Invalid(String),
}

impl Failure {
    pub fn of(error: &CError) -> Failure {
        match error.kind {
            ffi::ERROR_TRAP => Failure::Ran(Exception::new(error.exception, &error.reason())),
            ffi::ERROR_NO_MEMORY => Failure::NoMemory(error.reason()),
            ffi::ERROR_LIMIT => Failure::Limit(Limit::of(error.limit)),
            _ => Failure::Invalid(error.text()),
        }
    }

    /// What the host gets. `ran` says it of the exception of the code.
    pub fn into_error(self, ran: impl FnOnce(Exception) -> Error) -> Error {
        match self {
            Failure::Ran(exception) => ran(exception),
            Failure::NoMemory(text) => Error::Full(text),
            Failure::Limit(limit) => Error::Limit(limit),
            Failure::Invalid(text) => Error::Invalid(text),
        }
    }

    /// What a person reads.
    pub fn into_text(self) -> String {
        match self {
            Failure::Ran(exception) => exception.text,
            Failure::NoMemory(text) | Failure::Invalid(text) => text,
            Failure::Limit(limit) => limit.to_string(),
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
    /// Where the call that the function was making is in the bytes of the module,
    /// from its opcode on. The innermost frame has none, also when what failed is a
    /// call that had no stack, and neither does a function of the host.
    pub offset: Option<usize>,
}

#[cfg(test)]
mod tests {
    use super::*;

    /// An error of the C whose text is `text` from `reason` on, after what failed.
    fn error(kind: u32, exception: ExceptionId, failed: &str, reason: &str) -> CError {
        let mut error = CError::new();
        error.kind = kind;
        error.exception = exception;
        error.reason = failed.len() as u32;
        let text = format!("{failed}{reason}");
        error.text[..text.len()].copy_from_slice(text.as_bytes());
        error
    }

    #[test]
    fn a_failure_is_told_by_its_number_and_not_by_its_text() {
        // The path of a directory can have any text.
        let text = "a failed: Exception: unreachable";
        let failed = "WASM module instantiate failed: ";
        let of = |kind, exception| Failure::of(&error(kind, exception, failed, text));
        assert_eq!(
            of(0, ExceptionId::NONE),
            Failure::Invalid(format!("{failed}{text}"))
        );
        assert_eq!(
            of(ffi::ERROR_NO_MEMORY, ExceptionId::NONE),
            Failure::NoMemory(text.to_string())
        );
        let of_trap = error(
            ffi::ERROR_TRAP,
            ExceptionId::INTEGER_OVERFLOW,
            failed,
            "Exception: unreachable",
        );
        let Failure::Ran(exception) = Failure::of(&of_trap) else {
            panic!("not a trap");
        };
        assert_eq!(exception.kind(), TrapKind::IntegerOverflow);
        assert_eq!(exception.text, "unreachable");
    }

    #[test]
    fn a_number_that_is_not_known_is_another_trap() {
        for id in [ExceptionId::NONE, ExceptionId(u32::MAX)] {
            assert_eq!(TrapKind::of(id), TrapKind::Other);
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
            (
                Error::Limit(Limit::Fields),
                "the module passes a limit of the interpreter: the fields of a struct",
            ),
        ] {
            assert_eq!(error.to_string(), text);
        }
    }
}
