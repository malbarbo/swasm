//! A WebAssembly interpreter for languages that compile to WebAssembly with
//! garbage collection. It has nothing to compile before a module starts.
//!
//! - [`Session`] is for a REPL: it runs many modules, each linked to instances
//!   that ran before.
//! - [`Program`] runs one module to its end.
//!
//! Both take functions of the host ([`HostFunction`]) over a state, and WASI
//! preview 1 ([`Wasi`]). A run that fails says why in an [`Error`], with the
//! calls that were running.
//!
//! A module can use the GC, exceptions, tail calls, the extended constant
//! expressions and the bulk memory, and has a single memory.
//!
//! ```
//! use swasm::{Error, Exit, HostFunction, Options, Program};
//!
//! // (module (import "host" "add" (func $add (param i32)))
//! //   (func (export "_start") (call $add (i32.const 7))))
//! let wasm = b"\0asm\x01\0\0\0\x01\x08\x02\x60\x01\x7f\0\x60\0\0\
//!     \x02\x0c\x01\x04host\x03add\0\0\x03\x02\x01\x01\
//!     \x07\x0a\x01\x06_start\0\x01\x0a\x08\x01\x06\0\x41\x07\x10\0\x0b";
//! let add = HostFunction::new("host", "add", |_memory, sum: &mut i32, (n,): (i32,)| {
//!     *sum += n;
//!     Ok(())
//! });
//! let program = Program::new(wasm.to_vec(), 35, Options::default(), vec![add])?;
//! let (result, sum) = program.run();
//! assert_eq!((result, sum), (Ok(()), 42));
//! # Ok::<(), swasm::StartError>(())
//! ```

mod error;
mod ffi;
mod frames;
mod host;
mod instance;
mod options;
mod process;
mod program;
mod relink;
mod run;
mod session;
mod stdio;

pub use error::{Error, Frame, Limit, StartError, Trap, TrapKind};
pub use host::{Exit, HostFunction, HostResult, Number, Params};
pub use options::{Dir, Options, Wasi};
pub use program::Program;
pub use session::{Export, Import, InstanceId, Session};
