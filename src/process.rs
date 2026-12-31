//! The state that the C keeps for the whole process: its start, the functions of
//! the host, the registered modules, the level of the log and what gets a call
//! that fails.
#![expect(unsafe_code, reason = "calls the C functions")]

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::ffi::{CStr, c_char, c_void};
use std::ptr::null;
use std::rc::Rc;
use std::sync::{Mutex, MutexGuard, OnceLock, PoisonError};

use crate::error::StartError;
use crate::ffi::{self, Module, Name, NativeSymbol};
use crate::host::{Bound, HostFunction};
use crate::relink::Provided;
use crate::run;

/// Starts the C, once for the process.
pub(crate) fn init() -> Result<(), StartError> {
    static INIT: OnceLock<bool> = OnceLock::new();
    let started = *INIT.get_or_init(|| {
        // SAFETY: no other function of the C runs before these end. The log goes
        // to stdout, with the output of the modules.
        unsafe {
            if !ffi::wasm_runtime_init() {
                return false;
            }
            ffi::wasm_runtime_set_log_level(ffi::LOG_LEVEL_FATAL);
            ffi::wasm_runtime_set_failed_call_callback(Some(run::record_failed_call));
        }
        true
    });
    if started { Ok(()) } else { Err(no_memory()) }
}

fn no_memory() -> StartError {
    StartError("no memory".to_string())
}

/// Holds the list that the C has of the functions of the host, which the load of
/// a module reads. It has no lock of its own.
fn functions() -> MutexGuard<'static, ()> {
    static FUNCTIONS: Mutex<()> = Mutex::new(());
    FUNCTIONS.lock().unwrap_or_else(PoisonError::into_inner)
}

/// Says if the C has the function `name` of the module `module`.
pub(crate) fn has_function(module: &str, name: &str) -> bool {
    let _functions = functions();
    // SAFETY: the C has started, and only reads the names.
    unsafe {
        ffi::wasm_runtime_is_import_func_linked(
            Name::of(module.as_bytes()),
            Name::of(name.as_bytes()),
        )
    }
}

/// The functions of the host that the C knows by one name of a module. The C
/// keeps pointers to all that is here until it goes.
pub(crate) struct Registered {
    module: String,
    symbols: Box<[NativeSymbol]>,
    _names: Vec<String>,
    _functions: Box<[Attachment]>,
}

impl Drop for Registered {
    fn drop(&mut self) {
        let _functions = functions();
        // SAFETY: the two are those of the registration, and no module that
        // imports them is loaded.
        unsafe {
            ffi::wasm_runtime_unregister_natives(
                Name::of(self.module.as_bytes()),
                self.symbols.as_mut_ptr(),
            )
        };
    }
}

/// What the C gives back when a module calls a function of the host.
pub(crate) struct Attachment {
    pub function: Bound,
    /// How many values it takes and returns, whichever is more.
    pub slots: usize,
}

/// Gives `functions`, over `state`, to the C, under names of the session
/// `session`. The [`Registered`] go after the modules that import them.
pub(crate) fn register<T: 'static>(
    session: u64,
    functions: Vec<HostFunction<T>>,
    state: &Rc<RefCell<T>>,
) -> Result<(Vec<Provided>, Vec<Registered>), StartError> {
    let mut provided: Vec<Provided> = Vec::new();
    let mut modules: BTreeMap<String, Vec<(String, Attachment)>> = BTreeMap::new();
    for function in functions {
        let given = Provided {
            registered: format!("swasm-{session}-host-{}", function.module),
            module: function.module.clone(),
            name: function.name.clone(),
            params: function.params,
            results: function.results,
        };
        if provided
            .iter()
            .any(|other| (&other.module, &other.name) == (&given.module, &given.name))
        {
            let message = format!("two functions `{}.{}`", given.module, given.name);
            return Err(StartError(message));
        }
        // The C has 32 bits for the size of a name.
        if u32::try_from(given.registered.len().max(given.name.len())).is_err() {
            return Err(StartError("the name of a function is too long".into()));
        }
        let attachment = Attachment {
            slots: given.params.len().max(given.results.len()),
            function: function.bind(state.clone()),
        };
        modules
            .entry(given.registered.clone())
            .or_default()
            .push((given.name.clone(), attachment));
        provided.push(given);
    }
    let registered = modules
        .into_iter()
        .map(|(module, functions)| Registered::new(module, functions));
    Ok((provided, registered.collect::<Result<_, _>>()?))
}

impl Registered {
    fn new(module: String, functions: Vec<(String, Attachment)>) -> Result<Registered, StartError> {
        let (names, attachments): (Vec<_>, Vec<_>) = functions.into_iter().unzip();
        let attachments = attachments.into_boxed_slice();
        let mut symbols: Box<[NativeSymbol]> = names
            .iter()
            .zip(&attachments)
            .map(|(name, attachment)| NativeSymbol {
                symbol: Name::of(name.as_bytes()),
                function: run::call_host as *mut c_void,
                // `relink` checked the type.
                signature: null(),
                attachment: std::ptr::from_ref::<Attachment>(attachment)
                    .cast_mut()
                    .cast(),
            })
            .collect();
        let _functions = self::functions();
        // SAFETY: the C has started, and what it keeps a pointer to lives in the
        // `Registered` until the end of the registration.
        let done = unsafe {
            ffi::wasm_runtime_register_natives_raw(
                Name::of(module.as_bytes()),
                symbols.as_mut_ptr(),
                symbols.len() as u32,
            )
        };
        if !done {
            return Err(no_memory());
        }
        Ok(Registered {
            module,
            symbols,
            _names: names,
            _functions: attachments,
        })
    }
}

/// A module that the C loaded and registered, with the bytes, which the C writes
/// to and reads for as long as it has the module.
pub(crate) struct LoadedModule {
    module: *mut Module,
    _bytes: Vec<u8>,
}

impl LoadedModule {
    /// Loads a module and registers it as `name`. An `Err` is the text of the C.
    pub fn load(mut bytes: Vec<u8>, name: &str) -> Result<LoadedModule, String> {
        let mut error = ErrorText::new();
        let size = u32::try_from(bytes.len()).map_err(|_| "the module is too large")?;
        let functions = functions();
        // SAFETY: `bytes` and `error` have the sizes given, and `bytes` lives in
        // the module until it is unloaded.
        let module = unsafe {
            ffi::wasm_runtime_load(
                bytes.as_mut_ptr(),
                size,
                error.as_mut_ptr(),
                ErrorText::SIZE,
            )
        };
        drop(functions);
        if module.is_null() {
            return Err(error.text());
        }
        // SAFETY: the module is loaded, and the C copies the name.
        if !unsafe {
            ffi::wasm_runtime_register_module(
                Name::of(name.as_bytes()),
                module,
                error.as_mut_ptr(),
                ErrorText::SIZE,
            )
        } {
            // The C unloads only what is registered, and here it had no memory
            // for that.
            return Err(error.text());
        }
        Ok(LoadedModule {
            module,
            _bytes: bytes,
        })
    }

    /// The module of the C, which is loaded while `self` lives.
    pub fn as_ptr(&self) -> *mut Module {
        self.module
    }
}

impl Drop for LoadedModule {
    fn drop(&mut self) {
        // SAFETY: the module is registered, and who has a `LoadedModule` ends its
        // instance before.
        unsafe { ffi::wasm_runtime_unload_registered_module(self.module) };
    }
}

/// The text of an error of the C.
pub(crate) struct ErrorText([u8; ErrorText::SIZE as usize]);

impl ErrorText {
    /// The one of an exception is half as long, and the C writes it whole.
    pub const SIZE: u32 = 256;

    pub fn new() -> ErrorText {
        ErrorText([0; ErrorText::SIZE as usize])
    }

    pub fn as_mut_ptr(&mut self) -> *mut c_char {
        self.0.as_mut_ptr().cast()
    }

    pub fn text(&self) -> String {
        let text = CStr::from_bytes_until_nul(&self.0).expect("the C ends a text with a 0");
        text.to_string_lossy().into_owned()
    }
}
