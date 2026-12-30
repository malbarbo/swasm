//! What the fuzzers in C ask of Rust: what wasmparser says of a module, for
//! `fuzz_loader.c`, and a module to run and what it does in wasmtime, for `fuzz_run.c`.
//! `reference.h` declares the same types.

mod execute;
mod generate;

use std::ffi::c_char;

use wasmparser::{
    CompositeInnerType, ExternalKind, Operator, Parser, Payload, TypeRef, Validator, WasmFeatures,
};

/// The answer for a module.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verdict {
    /// It is not valid.
    Refused = 0,
    /// It is valid.
    Accepted = 1,
    /// It passes a limit of wasmparser, or of its time, which the specification does
    /// not have.
    PastLimit = 2,
}

/// The module has a name with a 0.
const ZERO_IN_NAME: u32 = 1 << 0;
/// It imports a table or a memory of `spectest`.
const SPECTEST: u32 = 1 << 1;
/// It imports a table whose references can not be null.
const NON_NULL_TABLE: u32 = 1 << 2;
/// It imports something of WASI.
const WASI: u32 = 1 << 3;
/// It imports something of WASI, and has no memory exported as `memory`.
const WASI_WITHOUT_MEMORY: u32 = 1 << 4;
/// It imports a function by its exact type, of a proposal that is off.
const EXACT_FUNC: u32 = 1 << 5;
/// It has a function that may need more cells than an offset of 16 bits reaches.
const LARGE_FUNC: u32 = 1 << 6;

/// The cells that the offsets of the fast interpreter reach.
const MAX_CELLS: u64 = i16::MAX as u64;

/// What wasmparser says when a module passes one of its limits.
const LIMITS: [&str; 7] = [
    "exceeds limit of",
    "exceeds the limit of",
    " size is out of bounds",
    "string size out of bounds",
    "sub type hierarchy too deep",
    "too many locals",
    "implementation limit",
];

/// The most elements of an `array.new_fixed` that wasmparser is asked about. In dead
/// code it takes a step for each one, and there may be 4 Gi of them.
const MAX_FIXED_ELEMENTS: u32 = 1_000_000;

/// Whether a function has an `array.new_fixed` past `MAX_FIXED_ELEMENTS`, as far as
/// the module can be read.
fn has_large_array(module: &[u8]) -> bool {
    let bodies = Parser::new(0)
        .parse_all(module)
        .map_while(Result::ok)
        .filter_map(|payload| match payload {
            Payload::CodeSectionEntry(body) => body.get_operators_reader().ok(),
            _ => None,
        });
    bodies
        .flat_map(|operators| operators.into_iter().map_while(Result::ok))
        .any(|operator| {
            matches!(operator, Operator::ArrayNewFixed { array_size, .. }
                if array_size > MAX_FIXED_ELEMENTS)
        })
}

/// The features of `c/crate.txt`, and the legacy exceptions, which only the classic
/// interpreter has.
fn features(classic: bool) -> WasmFeatures {
    let features = WasmFeatures::WASM1
        | WasmFeatures::BULK_MEMORY
        | WasmFeatures::BULK_MEMORY_OPT
        | WasmFeatures::CALL_INDIRECT_OVERLONG
        | WasmFeatures::EXCEPTIONS
        | WasmFeatures::EXTENDED_CONST
        | WasmFeatures::FUNCTION_REFERENCES
        | WasmFeatures::GC
        | WasmFeatures::GC_TYPES
        | WasmFeatures::MULTI_VALUE
        | WasmFeatures::REFERENCE_TYPES
        | WasmFeatures::SATURATING_FLOAT_TO_INT
        | WasmFeatures::SIGN_EXTENSION
        | WasmFeatures::TAIL_CALL;
    if classic {
        features | WasmFeatures::LEGACY_EXCEPTIONS
    } else {
        features
    }
}

/// The answer for a module, with the message of a refusal.
fn validate(module: &[u8], classic: bool) -> (Verdict, String) {
    if has_large_array(module) {
        return (Verdict::PastLimit, String::new());
    }
    match Validator::new_with_features(features(classic)).validate_all(module) {
        Ok(_) => (Verdict::Accepted, String::new()),
        Err(error) => {
            let message = error.to_string();
            let limit = LIMITS.iter().any(|limit| message.contains(limit));
            let verdict = if limit {
                Verdict::PastLimit
            } else {
                Verdict::Refused
            };
            (verdict, message)
        }
    }
}

/// The cause of a name, if it has a 0.
fn zero_in_name(name: &str) -> u32 {
    if name.contains('\0') { ZERO_IN_NAME } else { 0 }
}

/// What a valid module has that the loader may refuse.
fn causes(module: &[u8]) -> wasmparser::Result<u32> {
    let mut causes = 0;
    let mut most_params = 0;
    let mut exports_memory = false;
    for payload in Parser::new(0).parse_all(module) {
        match payload? {
            Payload::TypeSection(types) => {
                for ty in types.into_iter().flatten().flat_map(|g| g.into_types()) {
                    if let CompositeInnerType::Func(func) = ty.composite_type.inner {
                        most_params = most_params.max(func.params().len() as u64);
                    }
                }
            }
            Payload::ImportSection(imports) => {
                for import in imports.into_imports() {
                    let import = import?;
                    causes |= zero_in_name(import.module) | zero_in_name(import.name);
                    let spectest = import.module == "spectest";
                    causes |= match import.ty {
                        TypeRef::Table(table) => {
                            (if spectest { SPECTEST } else { 0 })
                                | (if table.element_type.is_nullable() {
                                    0
                                } else {
                                    NON_NULL_TABLE
                                })
                        }
                        TypeRef::Memory(_) if spectest => SPECTEST,
                        TypeRef::FuncExact(_) => EXACT_FUNC,
                        _ => 0,
                    };
                    if ["wasi_unstable", "wasi_snapshot_preview1"].contains(&import.module) {
                        causes |= WASI;
                    }
                }
            }
            Payload::ExportSection(exports) => {
                for export in exports {
                    let export = export?;
                    causes |= zero_in_name(export.name);
                    exports_memory |=
                        export.kind == ExternalKind::Memory && export.name == "memory";
                }
            }
            Payload::CodeSectionEntry(body) => {
                let mut locals = most_params;
                for local in body.get_locals_reader()? {
                    locals += u64::from(local?.0);
                }
                // A value takes up to 2 cells, and an instruction leaves one or takes a
                // constant.
                if 2 * (locals + body.range().len() as u64) > MAX_CELLS {
                    causes |= LARGE_FUNC;
                }
            }
            Payload::CustomSection(custom) => {
                causes |= zero_in_name(custom.name());
            }
            _ => {}
        }
    }
    if causes & WASI != 0 && !exports_memory {
        causes |= WASI_WITHOUT_MEMORY;
    }
    Ok(causes)
}

/// The answer of wasmparser, for C.
#[repr(C)]
#[derive(Debug)]
pub struct Answer {
    verdict: Verdict,
    /// Of a module that is accepted.
    causes: u32,
    /// Ends in a 0.
    message: [c_char; 256],
}

/// Validates the module of `size` bytes at `module`.
///
/// # Safety
///
/// `module` points to `size` bytes, which nothing writes to during the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn reference_answer(module: *const u8, size: usize, classic: bool) -> Answer {
    // SAFETY: the caller gives the bytes.
    let module = unsafe { std::slice::from_raw_parts(module, size) };
    let (verdict, text) = validate(module, classic);
    let mut message = [0; 256];
    for (to, from) in message.iter_mut().zip(text.bytes().take(255)) {
        *to = from as c_char;
    }
    let causes = match verdict {
        Verdict::Accepted => causes(module).expect("a valid module parses"),
        Verdict::Refused | Verdict::PastLimit => 0,
    };
    Answer {
        verdict,
        causes,
        message,
    }
}

/// Writes at `module` the one that the choices of the generator make, and returns its
/// size. It is 0 if they make none, or one of over `capacity` bytes.
///
/// # Safety
///
/// `choices` points to `size` bytes, and `module` to `capacity` ones that nothing else
/// uses during the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn generate_module(
    choices: *const u8,
    size: usize,
    fuel: u32,
    module: *mut u8,
    capacity: usize,
) -> usize {
    // libFuzzer may give a null pointer for no bytes.
    if size == 0 {
        return 0;
    }
    // SAFETY: the caller gives the bytes of both.
    let (choices, module) = unsafe {
        (
            std::slice::from_raw_parts(choices, size),
            std::slice::from_raw_parts_mut(module, capacity),
        )
    };
    let Some(bytes) = generate::generate(choices, fuel) else {
        return 0;
    };
    let Some(to) = module.get_mut(..bytes.len()) else {
        return 0;
    };
    to.copy_from_slice(&bytes);
    bytes.len()
}

/// Writes at `record` what the module of `size` bytes does in wasmtime, with a 0 at the
/// end. A record that does not fit in `capacity` bytes is cut.
///
/// # Safety
///
/// `module` points to `size` bytes, and `record` to `capacity` ones, at least one, that
/// nothing else uses during the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn run_wasmtime(
    module: *const u8,
    size: usize,
    fuel: i32,
    record: *mut u8,
    capacity: usize,
) {
    // SAFETY: the caller gives the bytes of both.
    let (module, record) = unsafe {
        (
            std::slice::from_raw_parts(module, size),
            std::slice::from_raw_parts_mut(record, capacity),
        )
    };
    let text = execute::execute(module, fuel);
    let length = text.len().min(capacity - 1);
    record[..length].copy_from_slice(&text.as_bytes()[..length]);
    record[length] = 0;
}
