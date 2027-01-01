//! Many modules, each linked to instances that ran before it.
#![expect(unsafe_code, reason = "calls the C functions")]

use std::cell::{RefCell, RefMut};
use std::fs::File;
use std::ptr::null_mut;
use std::rc::Rc;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use crate::error::{Error, Exception, Failure, StartError, Trap};
use crate::ffi::{self, ExceptionId, ExportType, ImportType, Instance, Module, Name};
use crate::frames::NameSections;
use crate::host::{Exit, HostFunction};
use crate::instance::{Env, InstanceArgs, exception};
use crate::options::{Options, WasiTexts};
use crate::process::{self, LoadedModule, Registered};
use crate::relink::{
    Kind, Linked, Origin, Origins, Provided, Source, another_type, exported, relink,
};
use crate::run::{Running, State};

/// Many modules, each linked to what the instances before it export. They share
/// one heap and one state of WASI, and go together. `T` is the state that the
/// functions of the host see.
pub struct Session<T: 'static = ()> {
    /// Every module that was loaded, also one that failed after it could leave a
    /// function in an earlier one. The first is empty, and its instance owns what
    /// the others share.
    modules: Vec<SessionModule>,
    /// The name section of each module.
    name_sections: Rc<NameSections>,
    state: Rc<RefCell<T>>,
    /// The functions of the host, for the imports of the modules.
    provided: Vec<Provided>,
    /// What the C has of them. It goes after `modules`, which `drop` empties.
    _registered: Vec<Registered>,
    number: u64,
    max_wasm_stack: u32,
    start_stack: u32,
    /// A stop that no `start` forgot yet.
    stop: Arc<AtomicBool>,
    /// The call that a [`Session::stopper`] ends.
    running: Arc<Running>,
    /// The WASI of the modules, if they have one, uses their descriptors.
    stdio: Option<[File; 3]>,
}

struct SessionModule {
    loaded: LoadedModule,
    /// `None` if it failed, or did not start yet.
    instance: Option<*mut Instance>,
}

/// An instance of a [`Session`], good for no other.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InstanceId {
    session: u64,
    /// The index of its module.
    index: usize,
}

/// What an instance exports: a function, a global, a memory, a table or a tag. It
/// is good for no other [`Session`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    instance: InstanceId,
    /// The one that the C knows it by.
    name: String,
}

/// The value of an import of [`Session::instantiate`].
#[derive(Clone, Copy, Debug)]
pub enum Import<'a> {
    /// What the host has for the name of the import: a [`HostFunction`], or a
    /// function of WASI.
    Host,
    /// An export of an earlier instance.
    Export(&'a Export),
}

/// The modules of WASI. The first is the name that preview 1 had before.
const WASI_MODULES: [&str; 2] = ["wasi_unstable", "wasi_snapshot_preview1"];

impl Session {
    /// A session whose modules have only the WASI of `options`.
    pub fn new(options: Options) -> Result<Session, StartError> {
        Session::with_host((), options, Vec::new())
    }
}

impl<T: 'static> Session<T> {
    /// A session whose modules also have `functions`, over `state`, before the
    /// functions of WASI with the same names.
    pub fn with_host(
        state: T,
        options: Options,
        mut functions: Vec<HostFunction<T>>,
    ) -> Result<Session<T>, StartError> {
        static SESSIONS: AtomicU64 = AtomicU64::new(0);
        process::init()?;
        for module in WASI_MODULES {
            // The one of the C needs the memory and the rest of WASI.
            if !functions
                .iter()
                .any(|f| (f.module.as_str(), f.name.as_str()) == (module, "proc_exit"))
            {
                let exit = |_: &mut [u8], _: &mut T, (code,): (i32,)| Err::<(), _>(Exit(code));
                functions.push(HostFunction::new(module, "proc_exit", exit));
            }
        }
        let number = SESSIONS.fetch_add(1, Ordering::Relaxed);
        let state = Rc::new(RefCell::new(state));
        let (provided, registered) = process::register(number, functions, &state)?;
        let mut session = Session {
            modules: Vec::new(),
            name_sections: Rc::default(),
            state,
            provided,
            _registered: registered,
            number,
            max_wasm_stack: options.max_wasm_stack,
            start_stack: options.start_stack,
            stop: Arc::new(AtomicBool::new(false)),
            running: Arc::default(),
            stdio: None,
        };
        let empty = b"\0asm\x01\0\0\0".to_vec();
        let loaded = LoadedModule::load(empty, &session.name(0))
            .map_err(|failure| StartError(failure.into_text()))?;
        let args = InstanceArgs::new(options.start_stack);
        let args = args.map_err(|error| StartError(error.to_string()))?;
        let instance = match options.wasi {
            None => args.instantiate(&loaded),
            Some(wasi) => {
                let texts = WasiTexts::new(&wasi)?;
                let stdio = session.stdio.insert([wasi.stdin, wasi.stdout, wasi.stderr]);
                args.instantiate_with_wasi(&loaded, &texts, stdio)
            }
        };
        session.modules.push(SessionModule {
            loaded,
            instance: Some(instance.map_err(|failure| StartError(failure.into_text()))?),
        });
        Ok(session)
    }

    /// The state that the functions of the host see.
    pub fn state_mut(&mut self) -> RefMut<'_, T> {
        self.state.borrow_mut()
    }

    /// Ends the session, and gives the state back.
    pub(crate) fn into_state(self) -> T {
        let state = self.state.clone();
        drop(self);
        let state = Rc::into_inner(state).expect("the functions of the host are gone");
        state.into_inner()
    }

    /// The flag of the stop. A `true` in it stops the code that asks a function of
    /// [`HostFunction::stop_asked`], and what would run until the next
    /// [`Session::start`]. It can be written in the handler of a signal.
    pub fn stop_flag(&self) -> Arc<AtomicBool> {
        self.stop.clone()
    }

    /// A function that stops the code of this session, from any thread: that of a
    /// call, also in a loop that asks nothing, and what would run until the next
    /// [`Session::start`]. One call is enough. A start function ends only if it
    /// asks, and a function of the host returns first.
    pub fn stopper(&self) -> impl Fn() + Send + Sync + 'static {
        let (stop, running) = (self.stop.clone(), self.running.clone());
        move || {
            stop.store(true, Ordering::Relaxed);
            running.strike();
        }
    }

    /// Forgets a stop that came before. One that comes from here on stops the code
    /// of any instantiation and call, until the next `start`.
    pub fn start(&mut self) {
        self.stop.store(false, Ordering::Relaxed);
    }

    /// Loads a module and instantiates it with `imports`, one for each import of
    /// the module, in its order.
    pub fn instantiate(
        &mut self,
        wasm: &[u8],
        imports: &[Import<'_>],
    ) -> Result<InstanceId, Error> {
        let origins = imports.iter().map(|import| match import {
            Import::Host => None,
            Import::Export(export) => {
                self.module(export.instance);
                Some(Origin {
                    module: self.name(export.instance.index),
                    export: export.name.clone(),
                })
            }
        });
        let origins = Origins::Each(origins.collect());
        self.instantiate_from(wasm, origins)
    }

    pub(crate) fn instantiate_from(
        &mut self,
        wasm: &[u8],
        origins: Origins,
    ) -> Result<InstanceId, Error> {
        let relinked = relink(wasm, origins, &self.provided).map_err(Error::Invalid)?;
        let imports = relinked.imports;
        wasi_has(&imports, self.stdio.is_some())?;
        let index = self.modules.len();
        let loaded =
            LoadedModule::load(relinked.wasm, &self.name(index)).map_err(
                |failure| match failure {
                    Failure::Ran(exception) => Error::Invalid(exception.text),
                    Failure::Invalid(message) => Error::Invalid(message),
                    Failure::NoMemory(message) => Error::Full(message),
                    Failure::Limit(limit) => Error::Limit(limit),
                },
            )?;
        check_linked(&loaded, &imports)?;
        let args = InstanceArgs::new(self.start_stack)?;
        let first = self.modules[0].instance.expect("the session started");
        // SAFETY: the first instance lives as long as the session.
        unsafe { args.link_to(first)? };
        self.stopped_before()?;
        // From here on the module stays, also if it fails.
        self.name_sections
            .borrow_mut()
            .insert(loaded.as_ptr(), relinked.names);
        self.modules.push(SessionModule {
            loaded,
            instance: None,
        });
        let module = &self.modules[index].loaded;
        let (result, state) = self.run_state().during(|| args.instantiate(module));
        let instance = result.map_err(|failure| match failure {
            Failure::Ran(exception) => state.ended(exception),
            Failure::NoMemory(message) => Error::Full(message),
            Failure::Limit(limit) => Error::Limit(limit),
            Failure::Invalid(message) => Error::Invalid(message),
        })?;
        self.modules[index].instance = Some(instance);
        Ok(InstanceId {
            session: self.number,
            index,
        })
    }

    /// What `instance` exports as `name`.
    pub fn export(&self, instance: InstanceId, name: &str) -> Option<Export> {
        let module = self.module(instance).loaded.as_ptr();
        let name = exported(name);
        // SAFETY: the module is loaded, the indices are of its exports, and the
        // name of each is a text that lives as long as the module.
        let found = unsafe {
            (0..ffi::wasm_runtime_get_export_count(module)).any(|index| {
                let mut export = ExportType::default();
                ffi::wasm_runtime_get_export_type(module, index, &mut export);
                export.name.is(name.as_bytes())
            })
        };
        found.then_some(Export { instance, name })
    }

    /// Calls `func`, a function of type `[] -> []`.
    pub fn call(&mut self, func: &Export) -> Result<(), Error> {
        let instance = self.module(func.instance).instance;
        let instance = instance.expect("an instance that started");
        // SAFETY: the instance is alive, and so is the name.
        let function =
            unsafe { ffi::wasm_runtime_lookup_function(instance, Name::of(func.name.as_bytes())) };
        if function.is_null() {
            return Err(Error::Invalid("a call of what is not a function".into()));
        }
        // SAFETY: the function is of the instance, which is alive.
        let (params, results) = unsafe {
            (
                ffi::wasm_func_get_param_count(function, instance),
                ffi::wasm_func_get_result_count(function, instance),
            )
        };
        if (params, results) != (0, 0) {
            return Err(Error::Invalid(format!(
                "a call with no values of a function with {params} parameters and {results} results"
            )));
        }
        // SAFETY: the instance lives as long as the session.
        let env = unsafe { Env::new(instance, self.max_wasm_stack)? };
        self.running.begin(&env);
        // After `begin`: a stop that comes before it finds no call to end.
        let stopped = self.stop.load(Ordering::Relaxed);
        // SAFETY: the function is of the instance of `env`, and takes and gives
        // nothing.
        let (returned, state) = self.run_state().during(|| unsafe {
            !stopped && ffi::wasm_runtime_call_wasm(env.as_ptr(), function, 0, null_mut())
        });
        let stopped = self.running.end() || stopped;
        // SAFETY: the instance is alive.
        let exception = unsafe {
            let exception = exception(instance);
            // Or the next call into this instance ends with it.
            ffi::wasm_runtime_clear_exception(instance);
            exception
        };
        // Also if the code ended by itself before it saw the stop.
        if stopped && state.exit().is_none() {
            return Err(Error::Trap(Trap::interrupt()));
        }
        if returned {
            return Ok(());
        }
        Err(state.ended(exception.unwrap_or_else(|| Exception {
            id: ExceptionId::NONE,
            text: "unknown exception".to_string(),
        })))
    }

    /// The name of the module `index` of this session, which no other of the
    /// process has. The C finds a module by it.
    fn name(&self, index: usize) -> String {
        format!("swasm-{}-{index}", self.number)
    }

    /// The module of an instance of this session.
    fn module(&self, id: InstanceId) -> &SessionModule {
        assert_eq!(id.session, self.number, "an instance of another session");
        &self.modules[id.index]
    }

    /// The state of code that is going to run.
    fn run_state(&self) -> State {
        State::new(self.stop.clone(), self.name_sections.clone())
    }

    /// A stop that came before the code starts.
    fn stopped_before(&self) -> Result<(), Error> {
        if self.stop.load(Ordering::Relaxed) {
            Err(Error::Trap(Trap::interrupt()))
        } else {
            Ok(())
        }
    }
}

impl<T> Drop for Session<T> {
    fn drop(&mut self) {
        if let Some(first) = self.modules.first().and_then(|module| module.instance) {
            // SAFETY: the instance is alive, and no code of it runs. The others
            // go with it, and no one uses them after. The modules go later.
            unsafe { ffi::wasm_runtime_deinstantiate(first) };
        }
        // The C looks for a module from the last one that it registered.
        while self.modules.pop().is_some() {}
    }
}

/// Refuses an import that the host was asked for and does not have. The C would
/// run the module until it called it.
fn wasi_has(imports: &[Linked], has_wasi: bool) -> Result<(), Error> {
    for import in imports.iter().filter(|i| i.source == Source::Wasi) {
        let has = has_wasi
            && import.kind == Kind::Func
            && WASI_MODULES.contains(&import.module.as_str())
            // The C gives `f` for `_f` too.
            && !import.name.starts_with('_')
            && process::has_function(&import.module, &import.name);
        if !has {
            return Err(Error::NoImport {
                module: import.module.clone(),
                name: import.name.clone(),
            });
        }
    }
    Ok(())
}

/// Refuses an import whose value has another type, which the C did not link. In the
/// instantiation the C refuses it too, but of a function it says nothing.
fn check_linked(module: &LoadedModule, imports: &[Linked]) -> Result<(), Error> {
    let module: *mut Module = module.as_ptr();
    // SAFETY: the module is loaded, and the indices are of its imports.
    let count = unsafe { ffi::wasm_runtime_get_import_count(module) };
    let types: Vec<_> = (0..count)
        .map(|index| {
            let mut import = ImportType::default();
            // SAFETY: as above.
            unsafe { ffi::wasm_runtime_get_import_type(module, index, &mut import) };
            import
        })
        .collect();
    // The C has the imports by kind, and those of a kind in the order of the module.
    for kind in [
        Kind::Func,
        Kind::Table,
        Kind::Memory,
        Kind::Global,
        Kind::Tag,
    ] {
        let types = types.iter().filter(|import| import.kind == kind as u32);
        let imports = imports.iter().filter(|import| import.kind == kind);
        if let Some((_, import)) = types.zip(imports).find(|(ty, _)| !ty.linked) {
            return Err(Error::Invalid(another_type(import)));
        }
    }
    Ok(())
}
