//! The start of the C, which is of the whole process, and the load of a module.
#![expect(unsafe_code, reason = "calls the C functions")]

use std::ffi::c_void;
use std::marker::PhantomData;
use std::ptr::null_mut;
use std::sync::OnceLock;

use crate::error::{Failure, StartError};
use crate::ffi::{self, CError, ExportValue, FunctionValue, ImportRequest, ImportValue};
use crate::ffi::{ImportValueOf, LoadArgs, Module, Name, ValueType};
use crate::host::ValType;
use crate::link::{Linker, LoadFailure, Request, Value};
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
    if started {
        Ok(())
    } else {
        Err(StartError("no memory".to_string()))
    }
}

/// A module that the C loaded, with the bytes, which the C writes to and reads for as
/// long as it has the module.
pub(crate) struct LoadedModule {
    module: *mut Module,
    _bytes: Vec<u8>,
}

impl LoadedModule {
    /// Loads a module with the imports that `linker` gives.
    ///
    /// # Safety
    ///
    /// The modules and the functions that `linker` gives live for as long as this
    /// module and the ones that import from it.
    pub unsafe fn load(
        mut bytes: Vec<u8>,
        linker: &mut Linker<'_>,
    ) -> Result<LoadedModule, LoadFailure> {
        let mut error = CError::new();
        let size = u32::try_from(bytes.len()).map_err(|_| {
            LoadFailure::Other(Failure::Invalid("the module is too large".to_string()))
        })?;
        let args = LoadArgs {
            name: c"".as_ptr(),
            clone_wasm_binary: false,
            wasm_binary_freeable: false,
            no_resolve: false,
            lazy_validation: false,
            host_may_grow: false,
        };
        // SAFETY: `bytes` has the size given, and lives in the module until it is
        // unloaded. `link_import` gets the linker, which nothing else uses until the
        // load ends, and what it gives lives by the contract of this function.
        let module = unsafe {
            ffi::wasm_runtime_load_linked(
                bytes.as_mut_ptr(),
                size,
                &args,
                link_import,
                std::ptr::from_mut(linker).cast(),
                &mut error,
            )
        };
        if module.is_null() {
            return Err(match error.kind {
                ffi::ERROR_NO_IMPORT => LoadFailure::NoImport,
                ffi::ERROR_IMPORT_TYPE => LoadFailure::ImportType,
                _ => LoadFailure::Other(Failure::of(&error)),
            });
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
        // SAFETY: the C has the module in its list, and who has a `LoadedModule` ends
        // its instance before.
        unsafe { ffi::wasm_runtime_unload_registered_module(self.module) };
    }
}

/// Gives the C the value of an import.
///
/// # Safety
///
/// The C gives the request and a place for the value, and `linker` is the [`Linker`]
/// of the load, which nothing else uses.
unsafe extern "C" fn link_import(
    request: *const ImportRequest,
    value: *mut ImportValue,
    linker: *mut c_void,
) -> bool {
    // SAFETY: by the contract of this function. The names live as long as the
    // module, which is loading.
    let (request, linker, module, name) = unsafe {
        let request = &*request;
        let [module, name] = [request.module, request.name].map(|name| name.bytes());
        (request, &mut *linker.cast::<Linker<'_>>(), module, name)
    };
    let text = |name| std::str::from_utf8(name).expect("the C checks the names");
    let request = Request {
        index: request.index as usize,
        count: request.count as usize,
        module: text(module),
        name: text(name),
        func: (!request.func_type.is_null()).then_some(FuncType {
            ty: request.func_type,
            module: PhantomData,
        }),
    };
    let Some(given) = linker.value(&request) else {
        return false;
    };
    let given = match given {
        Value::Export(origin) => ImportValue {
            kind: ffi::VALUE_EXPORT,
            of: ImportValueOf {
                export: ExportValue {
                    module: origin.module.as_ptr(),
                    name: Name::of(origin.export.as_bytes()),
                },
            },
        },
        Value::Function(provided) => ImportValue {
            kind: ffi::VALUE_FUNCTION,
            of: ImportValueOf {
                function: FunctionValue {
                    function: run::call_host as *mut c_void,
                    attachment: std::ptr::from_ref(provided).cast_mut().cast(),
                },
            },
        },
        // The C reads only the kind.
        Value::Wasi => ImportValue {
            kind: ffi::VALUE_WASI,
            of: ImportValueOf {
                function: FunctionValue {
                    function: null_mut(),
                    attachment: null_mut(),
                },
            },
        },
    };
    // SAFETY: the C gives a place for it.
    unsafe { value.write(given) };
    true
}

/// The type of a function that a module imports, while the module is loading.
pub(crate) struct FuncType<'a> {
    ty: *mut ffi::FuncType,
    module: PhantomData<&'a Module>,
}

impl FuncType<'_> {
    /// Says if the type has these parameters and results.
    pub fn is(&self, params: &[ValType], results: &[ValType]) -> bool {
        // SAFETY: the type is of a module that is alive, and the indices are of its
        // parameters and results.
        unsafe {
            ffi::wasm_func_type_get_param_count(self.ty) as usize == params.len()
                && ffi::wasm_func_type_get_result_count(self.ty) as usize == results.len()
                && (0..).zip(params).all(|(index, param)| {
                    val_type(&ffi::wasm_func_type_get_param_type(self.ty, index)) == Some(*param)
                })
                && (0..).zip(results).all(|(index, result)| {
                    val_type(&ffi::wasm_func_type_get_result_type(self.ty, index)) == Some(*result)
                })
        }
    }
}

/// The type, if a function of the host can have it.
fn val_type(ty: &ValueType) -> Option<ValType> {
    match ty.value_type {
        ffi::TYPE_I32 => Some(ValType::I32),
        ffi::TYPE_I64 => Some(ValType::I64),
        ffi::TYPE_F32 => Some(ValType::F32),
        ffi::TYPE_F64 => Some(ValType::F64),
        ffi::TYPE_FUNCREF => Some(ValType::FuncRef),
        ffi::TYPE_ANYREF => Some(ValType::AnyRef),
        _ => None,
    }
}
