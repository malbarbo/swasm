//! The functions of the C, which `wasm_export.h` and `gc_export.h` in
//! `c/include/` describe.
#![expect(unsafe_code, reason = "the declarations of C functions")]

use std::ffi::{CStr, c_char, c_void};

/// `WASM_LOG_LEVEL_FATAL`.
pub(crate) const LOG_LEVEL_FATAL: u32 = 0;
/// `VALUE_TYPE_*` of `gc_export.h`, and `REF_TYPE_FUNCREF`, which `(ref null func)` is too.
pub(crate) const TYPE_I32: u8 = 0x7f;
pub(crate) const TYPE_I64: u8 = 0x7e;
pub(crate) const TYPE_F32: u8 = 0x7d;
pub(crate) const TYPE_F64: u8 = 0x7c;
pub(crate) const TYPE_FUNCREF: u8 = 0x70;
pub(crate) const TYPE_ANYREF: u8 = 0x6e;

/// Declares types that only the C knows.
macro_rules! opaque {
    ($($name:ident)*) => {
        $(#[repr(C)]
        pub(crate) struct $name {
            _opaque: [u8; 0],
        })*
    };
}
opaque!(Module Instance ExecEnv Function Memory FuncType InstantiationArgs);

/// `WASIDir` of `wasm_export.h`: the path of a directory of the host, and the one
/// that a module sees.
#[repr(C)]
pub(crate) struct WasiDir {
    pub host: *const c_char,
    pub guest: *const c_char,
}

/// `WASMName` of `wasm_name.h`: the bytes of a name, which no 0 has to end.
#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct Name {
    pub bytes: *const c_char,
    pub size: u32,
}

impl Name {
    /// The name `text`, for as long as it lives. One that does not fit in 32 bits is
    /// in no module that the C loaded.
    pub fn of(text: &[u8]) -> Name {
        Name {
            bytes: text.as_ptr().cast(),
            size: u32::try_from(text.len()).expect("a name of a module"),
        }
    }

    /// The bytes of the name.
    ///
    /// # Safety
    ///
    /// They are alive for as long as `'a`.
    pub unsafe fn bytes<'a>(self) -> &'a [u8] {
        if self.bytes.is_null() {
            return &[];
        }
        // SAFETY: the C gives the size with the bytes.
        unsafe { std::slice::from_raw_parts(self.bytes.cast(), self.size as usize) }
    }
}

impl Default for Name {
    fn default() -> Name {
        Name {
            bytes: std::ptr::null(),
            size: 0,
        }
    }
}

/// `LoadArgs`.
#[repr(C)]
pub(crate) struct LoadArgs {
    pub name: *const c_char,
    pub clone_wasm_binary: bool,
    pub wasm_binary_freeable: bool,
    pub no_resolve: bool,
    pub lazy_validation: bool,
    pub host_may_grow: bool,
}

/// `WASMImportRequest`.
#[repr(C)]
pub(crate) struct ImportRequest {
    pub index: u32,
    pub count: u32,
    pub module: Name,
    pub name: Name,
    pub kind: u32,
    /// Null if it is not a function.
    pub func_type: *mut FuncType,
}

/// `WASMImportValueKind`.
pub(crate) const VALUE_EXPORT: u32 = 0;
pub(crate) const VALUE_FUNCTION: u32 = 1;
pub(crate) const VALUE_WASI: u32 = 2;

/// `WASMImportValue`.
#[repr(C)]
pub(crate) struct ImportValue {
    pub kind: u32,
    pub of: ImportValueOf,
}

/// What a value has, by its kind. One of WASI has nothing.
#[repr(C)]
pub(crate) union ImportValueOf {
    pub export: ExportValue,
    pub function: FunctionValue,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct ExportValue {
    pub module: *mut Module,
    pub name: Name,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub(crate) struct FunctionValue {
    pub function: *mut c_void,
    pub attachment: *mut c_void,
}

/// `wasm_link_import_t`.
pub(crate) type LinkImport =
    unsafe extern "C" fn(*const ImportRequest, *mut ImportValue, *mut c_void) -> bool;

/// `WASM_NO_OFFSET`.
pub(crate) const NO_OFFSET: u32 = u32::MAX;

/// `wasm_frame_t`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(crate) struct CallFrame {
    pub instance: *mut Instance,
    pub module_offset: u32,
    pub func_index: u32,
    pub func_offset: u32,
    pub func_name: Name,
    pub sp: *mut u32,
    pub frame_ref: *mut u8,
    pub lp: *mut u32,
}

/// `wasm_export_t`.
#[repr(C)]
#[derive(Default)]
pub(crate) struct ExportType {
    pub name: Name,
    pub kind: u32,
    pub ty: *mut c_void,
}

/// `wasm_ref_type_t`.
#[repr(C)]
pub(crate) struct ValueType {
    pub value_type: u8,
    pub nullable: bool,
    pub heap_type: i32,
}

/// `WASMExceptionId` of `wasm_exception.h`: what stopped code.
#[repr(transparent)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct ExceptionId(pub u32);

/// Declares the numbers that the crate knows, each with its place in the list of
/// the C.
macro_rules! exceptions {
    ($($name:ident = $number:literal)*) => {
        impl ExceptionId {
            $(pub const $name: ExceptionId = ExceptionId($number);)*
            #[cfg(test)]
            pub const KNOWN: &[(ExceptionId, &str)] =
                &[$((ExceptionId::$name, concat!("WASM_EXCE_", stringify!($name)))),*];
        }
    };
}
exceptions! {
    NONE = 0
    UNREACHABLE = 1
    MEMORY_OUT_OF_BOUNDS = 2
    TABLE_OUT_OF_BOUNDS = 3
    INTEGER_DIVIDE_BY_ZERO = 6
    INTEGER_OVERFLOW = 7
    UNDEFINED_ELEMENT = 9
    UNINITIALIZED_ELEMENT = 10
    CALL_TYPE_MISMATCH = 11
    UNCAUGHT = 28
    OPERAND_STACK_OVERFLOW = 31
    NATIVE_STACK_OVERFLOW = 32
    ALLOCATE_MEMORY = 35
    OUT_OF_MEMORY = 36
    CREATE_RTT_TYPE = 37
    CREATE_RTT_OBJECT = 38
    CREATE_STRUCT = 39
    CREATE_ARRAY = 40
    CREATE_FUNC = 41
    CREATE_EXTERNREF = 42
    CREATE_EXTERN = 43
    CREATE_ANYREF = 44
    CREATE_EXCEPTION = 45
    CREATE_STRING = 46
    CREATE_STRINGREF = 47
    CREATE_STRINGVIEW_WTF8 = 48
    CREATE_STRINGVIEW_WTF16 = 49
    CREATE_STRINGVIEW_ITER = 50
    CREATE_EXEC_ENV = 51
}

/// `WASMException` of `wasm_runtime.h`.
#[repr(C)]
pub(crate) struct CException {
    pub id: ExceptionId,
    pub text: [u8; 128],
}

impl CException {
    pub fn new() -> CException {
        CException {
            id: ExceptionId::NONE,
            text: [0; 128],
        }
    }
}

/// `WASMErrorKind`, but for `WASM_ERROR_INVALID`, which is any other.
pub(crate) const ERROR_NO_MEMORY: u32 = 1;
pub(crate) const ERROR_TRAP: u32 = 2;
pub(crate) const ERROR_LIMIT: u32 = 3;
pub(crate) const ERROR_NO_IMPORT: u32 = 4;
pub(crate) const ERROR_IMPORT_TYPE: u32 = 5;

/// `WASMError` of `wasm_exception.h`.
#[repr(C)]
pub(crate) struct CError {
    pub kind: u32,
    /// Of an [`ERROR_TRAP`].
    pub exception: ExceptionId,
    /// `WASMLimit`, of an [`ERROR_LIMIT`].
    pub limit: u32,
    /// Where the reason begins in the text.
    pub reason: u32,
    pub text: [u8; 256],
}

impl CError {
    pub fn new() -> CError {
        CError {
            kind: 0,
            exception: ExceptionId::NONE,
            limit: 0,
            reason: 0,
            text: [0; 256],
        }
    }

    pub fn text(&self) -> String {
        text_of(&self.text)
    }

    /// The text without what failed.
    pub fn reason(&self) -> String {
        text_of(&self.text[self.reason as usize..])
    }
}

/// The text that the C wrote in `buffer`.
pub(crate) fn text_of(buffer: &[u8]) -> String {
    let text = CStr::from_bytes_until_nul(buffer).expect("the C ends a text with a 0");
    text.to_string_lossy().into_owned()
}

unsafe extern "C" {
    pub(crate) fn wasm_runtime_init() -> bool;
    pub(crate) fn wasm_runtime_set_log_level(level: u32);
    pub(crate) fn wasm_runtime_set_failed_call_callback(
        callback: Option<extern "C" fn(env: *mut ExecEnv)>,
    );
    pub(crate) fn wasm_runtime_get_function_attachment(env: *mut ExecEnv) -> *mut c_void;
    pub(crate) fn wasm_runtime_lookup_memory(instance: *mut Instance, name: Name) -> *mut Memory;
    pub(crate) fn wasm_memory_get_base_address(memory: *mut Memory) -> *mut u8;
    pub(crate) fn wasm_memory_get_cur_page_count(memory: *mut Memory) -> u64;
    pub(crate) fn wasm_memory_get_bytes_per_page(memory: *mut Memory) -> u64;

    pub(crate) fn wasm_runtime_load_linked(
        bytes: *mut u8,
        size: u32,
        args: *const LoadArgs,
        link: LinkImport,
        data: *mut c_void,
        error: *mut CError,
    ) -> *mut Module;
    pub(crate) fn wasm_runtime_unload_registered_module(module: *mut Module) -> bool;
    pub(crate) fn wasm_runtime_get_custom_section(
        module: *mut Module,
        name: Name,
        size: *mut u32,
    ) -> *const u8;
    pub(crate) fn wasm_runtime_get_export_count(module: *mut Module) -> i32;
    pub(crate) fn wasm_runtime_get_export_type(
        module: *mut Module,
        index: i32,
        export: *mut ExportType,
    );

    pub(crate) fn wasm_runtime_instantiation_args_create(args: *mut *mut InstantiationArgs)
    -> bool;
    pub(crate) fn wasm_runtime_instantiation_args_destroy(args: *mut InstantiationArgs);
    pub(crate) fn wasm_runtime_instantiation_args_set_default_stack_size(
        args: *mut InstantiationArgs,
        size: u32,
    );
    pub(crate) fn wasm_runtime_instantiation_args_set_linked_inst(
        args: *mut InstantiationArgs,
        first: *mut Instance,
    ) -> bool;
    pub(crate) fn wasm_runtime_instantiation_args_set_wasi_arg(
        args: *mut InstantiationArgs,
        argv: *mut *mut c_char,
        argc: i32,
    );
    pub(crate) fn wasm_runtime_instantiation_args_set_wasi_env(
        args: *mut InstantiationArgs,
        env: *mut *const c_char,
        count: u32,
    );
    pub(crate) fn wasm_runtime_instantiation_args_set_wasi_dir(
        args: *mut InstantiationArgs,
        dirs: *const WasiDir,
        count: u32,
    );
    pub(crate) fn wasm_runtime_instantiation_args_set_wasi_stdio(
        args: *mut InstantiationArgs,
        stdin: i64,
        stdout: i64,
        stderr: i64,
    );
    pub(crate) fn wasm_runtime_instantiate_ex2(
        module: *mut Module,
        args: *const InstantiationArgs,
        error: *mut CError,
    ) -> *mut Instance;
    pub(crate) fn wasm_runtime_deinstantiate(instance: *mut Instance);
    pub(crate) fn wasm_runtime_get_module(instance: *mut Instance) -> *mut Module;

    pub(crate) fn wasm_runtime_create_exec_env(instance: *mut Instance, stack: u32)
    -> *mut ExecEnv;
    pub(crate) fn wasm_runtime_destroy_exec_env(env: *mut ExecEnv);
    pub(crate) fn wasm_runtime_get_module_inst(env: *mut ExecEnv) -> *mut Instance;
    pub(crate) fn wasm_runtime_lookup_function(
        instance: *mut Instance,
        name: Name,
    ) -> *mut Function;
    pub(crate) fn wasm_func_get_param_count(
        function: *mut Function,
        instance: *mut Instance,
    ) -> u32;
    pub(crate) fn wasm_func_get_result_count(
        function: *mut Function,
        instance: *mut Instance,
    ) -> u32;
    pub(crate) fn wasm_runtime_call_wasm(
        env: *mut ExecEnv,
        function: *mut Function,
        argc: u32,
        argv: *mut u32,
    ) -> bool;
    pub(crate) fn wasm_runtime_call_func_ref(
        env: *mut ExecEnv,
        function: *mut c_void,
        argc: u32,
        argv: *mut u32,
    ) -> bool;
    pub(crate) fn wasm_func_obj_get_func_type(function: *mut c_void) -> *mut FuncType;
    pub(crate) fn wasm_func_type_get_param_count(ty: *mut FuncType) -> u32;
    pub(crate) fn wasm_func_type_get_result_count(ty: *mut FuncType) -> u32;
    pub(crate) fn wasm_func_type_get_param_type(ty: *mut FuncType, index: u32) -> ValueType;
    pub(crate) fn wasm_func_type_get_result_type(ty: *mut FuncType, index: u32) -> ValueType;

    pub(crate) fn wasm_runtime_set_exception(instance: *mut Instance, exception: *const c_char);
    pub(crate) fn wasm_runtime_clear_exception(instance: *mut Instance);
    /// Not in `wasm_export.h`, whose `wasm_runtime_terminate` needs the thread
    /// manager.
    pub(crate) fn wasm_exec_env_stop(env: *mut ExecEnv);
    /// Not in `wasm_export.h` either.
    pub(crate) fn wasm_exec_env_is_stopped(env: *mut ExecEnv) -> bool;
    /// Not in `wasm_export.h`, whose `wasm_runtime_get_exception` gives a
    /// pointer into the instance.
    pub(crate) fn wasm_runtime_copy_exception(
        instance: *mut Instance,
        exception: *mut CException,
    ) -> bool;
    /// The name of a number, or null if the C does not have it.
    #[cfg(test)]
    pub(crate) fn wasm_exception_name(id: ExceptionId) -> *const c_char;
    pub(crate) fn wasm_copy_callstack(
        env: *mut ExecEnv,
        frames: *mut CallFrame,
        length: u32,
        skip: u32,
        error: *mut CError,
    ) -> u32;
}

#[cfg(test)]
mod tests {
    use std::ffi::CStr;

    use super::{ExceptionId, wasm_exception_name};
    use crate::error::TrapKind;

    fn name(id: ExceptionId) -> Option<String> {
        // SAFETY: the C gives a constant text, or null.
        let name = unsafe {
            let name = wasm_exception_name(id);
            (!name.is_null()).then(|| CStr::from_ptr(name))
        };
        name.map(|name| name.to_str().expect("an identifier").to_string())
    }

    #[test]
    fn each_number_is_the_one_of_the_c() {
        for (id, expected) in ExceptionId::KNOWN {
            assert_eq!(name(*id).as_deref(), Some(*expected));
        }
    }

    #[test]
    fn what_the_c_does_not_create_is_a_full_heap() {
        let all: Vec<_> = (1..)
            .map(ExceptionId)
            .map_while(|id| name(id).map(|name| (id, name)))
            .collect();
        let created = all
            .iter()
            .filter(|(_, name)| name.starts_with("WASM_EXCE_CREATE_"));
        assert!(created.clone().count() > 0);
        for (id, name) in created {
            assert_eq!(TrapKind::of(*id), TrapKind::FullHeap, "{name}");
        }
    }
}
