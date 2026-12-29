//! The arguments of an instantiation, the stack of a call, and what the C says of
//! an instance that failed.
#![expect(unsafe_code, reason = "calls the C functions")]

use std::ffi::{CString, c_char};
use std::fs::File;
use std::os::fd::AsRawFd;
use std::ptr::null_mut;

use crate::error::{Error, TrapKind};
use crate::ffi::{self, ExecEnv, Instance, InstantiationArgs};
use crate::options::WasiTexts;
use crate::process::{ErrorText, LoadedModule};
use crate::relink::{Kind, Linked, Source, another_type};

/// The arguments of an instantiation.
pub(crate) struct InstanceArgs(*mut InstantiationArgs);

impl InstanceArgs {
    /// The ones of an instantiation with `stack` bytes of stack.
    pub fn new(stack: u32) -> Result<InstanceArgs, Error> {
        let mut args = null_mut();
        // SAFETY: the C writes `args` if it returns `true`.
        if !unsafe { ffi::wasm_runtime_instantiation_args_create(&mut args) } {
            return Err(Error::Full("no memory for the arguments".to_string()));
        }
        // SAFETY: the arguments are alive.
        unsafe { ffi::wasm_runtime_instantiation_args_set_default_stack_size(args, stack) };
        Ok(InstanceArgs(args))
    }

    /// Makes the instance share what `first` owns.
    ///
    /// # Safety
    ///
    /// `first` is alive, also when the instance is made.
    pub unsafe fn link_to(&self, first: *mut Instance) -> Result<(), Error> {
        // SAFETY: the arguments and the instance are alive.
        if unsafe { ffi::wasm_runtime_instantiation_args_set_linked_inst(self.0, first) } {
            Ok(())
        } else {
            Err(Error::Invalid(
                "the module does not link to this session".to_string(),
            ))
        }
    }

    /// Makes an instance of `module`, which owns the WASI of `texts` and `stdio`.
    /// An `Err` is the text of the C.
    pub fn instantiate_with_wasi(
        &self,
        module: &LoadedModule,
        texts: &WasiTexts,
        stdio: &[File; 3],
    ) -> Result<*mut Instance, String> {
        let pointers = |texts: &[CString]| -> Vec<*const c_char> {
            texts.iter().map(|t| t.as_ptr()).collect()
        };
        let [mut args, mut env, mut dirs] =
            [&texts.args, &texts.env, &texts.dirs].map(|texts| pointers(texts));
        let [stdin, stdout, stderr] = stdio.each_ref().map(|file| file.as_raw_fd().into());
        // SAFETY: the arguments are alive, and each list has the length given.
        // The C only reads the texts, and only in the instantiation.
        unsafe {
            let p = self.0;
            ffi::wasm_runtime_instantiation_args_set_wasi_arg(
                p,
                args.as_mut_ptr().cast(),
                args.len() as i32,
            );
            ffi::wasm_runtime_instantiation_args_set_wasi_env(
                p,
                env.as_mut_ptr(),
                env.len() as u32,
            );
            ffi::wasm_runtime_instantiation_args_set_wasi_dir(
                p,
                null_mut(),
                0,
                dirs.as_mut_ptr(),
                dirs.len() as u32,
            );
            ffi::wasm_runtime_instantiation_args_set_wasi_stdio(p, stdin, stdout, stderr);
        }
        self.instantiate(module)
    }

    /// Makes an instance of `module`. An `Err` is the text of the C.
    pub fn instantiate(&self, module: &LoadedModule) -> Result<*mut Instance, String> {
        let mut error = ErrorText::new();
        // SAFETY: the module is loaded, the arguments are alive, and `error` has
        // the size given.
        let instance = unsafe {
            ffi::wasm_runtime_instantiate_ex2(
                module.as_ptr(),
                self.0,
                error.as_mut_ptr(),
                ErrorText::SIZE,
            )
        };
        if instance.is_null() {
            Err(error.text())
        } else {
            Ok(instance)
        }
    }
}

impl Drop for InstanceArgs {
    fn drop(&mut self) {
        // SAFETY: the arguments are alive.
        unsafe { ffi::wasm_runtime_instantiation_args_destroy(self.0) };
    }
}

/// The stack of a call.
pub(crate) struct Env(*mut ExecEnv);

impl Env {
    /// A stack of `stack` bytes for calls into `instance`.
    ///
    /// # Safety
    ///
    /// `instance` is alive while the `Env` is.
    pub unsafe fn new(instance: *mut Instance, stack: u32) -> Result<Env, Error> {
        // SAFETY: the instance is alive.
        let env = unsafe { ffi::wasm_runtime_create_exec_env(instance, stack) };
        if env.is_null() {
            return Err(Error::Full("no memory for the stack".to_string()));
        }
        Ok(Env(env))
    }

    /// The one of the C, which is alive while `self` is.
    pub fn as_ptr(&self) -> *mut ExecEnv {
        self.0
    }
}

impl Drop for Env {
    fn drop(&mut self) {
        // SAFETY: the `ExecEnv` is alive, and no call runs on it.
        unsafe { ffi::wasm_runtime_destroy_exec_env(self.0) };
    }
}

/// What the C writes before the text of an exception.
const EXCEPTION: &str = "Exception: ";

/// The text of the exception of `instance`, if it has one.
///
/// # Safety
///
/// `instance` is alive.
pub(crate) unsafe fn exception(instance: *mut Instance) -> Option<String> {
    let mut error = ErrorText::new();
    // SAFETY: the instance is alive, and the text of an exception fits.
    unsafe { ffi::wasm_runtime_copy_exception(instance, error.as_mut_ptr()) }.then(|| {
        let text = error.text();
        text.strip_prefix(EXCEPTION).unwrap_or(&text).to_string()
    })
}

/// Why a module was not loaded or instantiated, of which the C says only a text.
#[derive(Debug, PartialEq, Eq)]
pub(crate) enum Failure {
    /// Its code stopped, or what comes before it: a segment, or the initializer
    /// of a global.
    Ran(String),
    NoMemory(String),
    NotLinked(String),
}

impl Failure {
    pub fn of(error: &str, imports: &[Linked]) -> Failure {
        if let Some((_, exception)) = error.split_once(EXCEPTION) {
            return Failure::Ran(exception.to_string());
        }
        let text = error
            .split_once(" failed: ")
            .map_or(error, |(_, text)| text);
        if let Some(what) = text.strip_prefix("failed to link import ") {
            // The names of the C, which cuts a long one.
            let import = imports.iter().find(|import| {
                matches!(&import.source, Source::Instance(origin) if {
                    let kind = match import.kind {
                        Kind::Func => "function",
                        Kind::Table => "table",
                        Kind::Memory => "memory",
                        Kind::Global => "global",
                        Kind::Tag => "tag",
                    };
                    let export = origin.export.to_string_lossy();
                    format!("{kind} ({}, {export})", origin.module).starts_with(what)
                })
            });
            return Failure::NotLinked(import.map_or_else(|| error.to_string(), another_type));
        }
        match text {
            "allocate memory failed"
            | "allocate linear memory failed"
            | "failed to allocate bitmaps"
            | "too many linked functions" => Failure::NoMemory(text.to_string()),
            _ if TrapKind::of(text) != TrapKind::Other => Failure::Ran(text.to_string()),
            _ => Failure::NotLinked(error.to_string()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::relink::Origin;

    #[test]
    fn a_failure_is_named_with_the_names_of_the_module() {
        let long = "x".repeat(200);
        let import = |name: &str, export: &str| Linked {
            module: "repl".to_string(),
            name: name.to_string(),
            kind: Kind::Global,
            source: Source::Instance(Origin {
                module: "swasm-0-1".to_string(),
                export: CString::new(export).unwrap(),
            }),
        };
        let imports = [import("a", "b"), import("c", &long)];
        let of =
            |text: &str| Failure::of(&format!("WASM module instantiate failed: {text}"), &imports);
        for (text, name) in [
            (
                "failed to link import global (swasm-0-1, b)".to_string(),
                "a",
            ),
            // The C cuts a long text.
            (
                format!("failed to link import global (swasm-0-1, {}", &long[..50]),
                "c",
            ),
        ] {
            let message = format!("the import `repl.{name}` has another type");
            assert_eq!(of(&text), Failure::NotLinked(message));
        }
        let ran = |text: &str| Failure::Ran(text.to_string());
        assert_eq!(of("Exception: unreachable"), ran("unreachable"));
        for text in ["out of bounds table access", "create struct object failed"] {
            assert_eq!(of(text), ran(text));
        }
        for text in [
            "allocate memory failed",
            "allocate linear memory failed",
            "failed to allocate bitmaps",
            "too many linked functions",
        ] {
            assert_eq!(of(text), Failure::NoMemory(text.to_string()));
        }
    }
}
