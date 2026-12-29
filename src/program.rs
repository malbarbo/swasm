//! One module that runs to its end.

use std::sync::Arc;
use std::sync::atomic::AtomicBool;

use crate::error::{Error, StartError};
use crate::host::HostFunction;
use crate::options::Options;
use crate::relink::Origins;
use crate::session::Session;

/// One module that runs to its end. The host gives all its imports. `T` is the
/// state that the functions of the host see.
pub struct Program<T: 'static = ()> {
    session: Session<T>,
    wasm: Vec<u8>,
}

impl<T: 'static> Program<T> {
    /// The program of the module `wasm`, which has `functions`, over `state`,
    /// before the functions of WASI with the same names. Nothing of it runs yet.
    pub fn new(
        wasm: Vec<u8>,
        state: T,
        options: Options,
        functions: Vec<HostFunction<T>>,
    ) -> Result<Program<T>, StartError> {
        Ok(Program {
            session: Session::with_host(state, options, functions)?,
            wasm,
        })
    }

    /// The flag of the stop. A `true` in it stops the program if it asks a function
    /// of [`HostFunction::stop_asked`], or if it did not start yet. It can be
    /// written in the handler of a signal.
    pub fn stop_flag(&self) -> Arc<AtomicBool> {
        self.session.stop_flag()
    }

    /// A function that stops the program, from any thread, also in a loop that asks
    /// nothing. The program can catch an exception at the moment that a stop comes,
    /// so call it again until the program ends. A start function ends only if it
    /// asks, and a function of the host returns first.
    pub fn stopper(&self) -> impl Fn() + Send + Sync + 'static {
        self.session.stopper()
    }

    /// Instantiates the module and calls its `_start`: how it ended, and the state.
    pub fn run(mut self) -> (Result<(), Error>, T) {
        let result = self.call_start();
        (result, self.session.into_state())
    }

    fn call_start(&mut self) -> Result<(), Error> {
        // The session has its own copy, and the program can run for long.
        let wasm = std::mem::take(&mut self.wasm);
        let instance = self.session.instantiate_from(&wasm, Origins::Host)?;
        drop(wasm);
        let start = self
            .session
            .export(instance, "_start")
            .ok_or_else(|| Error::Invalid("the program has no `_start`".to_string()))?;
        self.session.call(&start)
    }
}
