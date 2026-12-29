//! How a [`Session`](crate::Session) and a [`Program`](crate::Program) are
//! configured.

use std::ffi::CString;
use std::fs::File;
use std::io;
use std::os::fd::AsFd;
use std::path::PathBuf;

use crate::error::StartError;

/// The sizes of the stacks, and the WASI of the modules.
#[derive(Debug)]
pub struct Options {
    /// The bytes of stack for the code of the modules. Only the part that the
    /// calls touch takes memory. A call from an instance to another, and one of
    /// [`HostFunction::catch_overflow`](crate::HostFunction::catch_overflow), also
    /// take the stack of the thread.
    pub max_wasm_stack: u32,
    /// The bytes of stack for the instantiation of a module, with its start
    /// function and its constants. An instance whose functions another one calls
    /// keeps as many bytes of address space.
    pub start_stack: u32,
    /// The WASI of the modules. Without it a module has of WASI only
    /// `proc_exit`.
    pub wasi: Option<Wasi>,
}

/// What the modules see through WASI.
#[derive(Debug)]
pub struct Wasi {
    /// Their stdin.
    pub stdin: File,
    /// Their stdout.
    pub stdout: File,
    /// Their stderr.
    pub stderr: File,
    /// Their arguments, with the name of the program first.
    pub args: Vec<String>,
    /// The variables of their environment, each with its value.
    pub env: Vec<(String, String)>,
    /// The directories that they can open.
    pub dirs: Vec<Dir>,
}

/// A directory that the modules can open.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Dir {
    /// Its path.
    pub host: PathBuf,
    /// The path that the modules see.
    pub guest: String,
}

impl Default for Options {
    /// 64 MiB of stack, 64 KiB of it for an instantiation, and no WASI.
    fn default() -> Options {
        Options {
            max_wasm_stack: 64 << 20,
            start_stack: 64 << 10,
            wasi: None,
        }
    }
}

impl Options {
    /// The default ones, with [`Wasi::inherit_stdio`].
    pub fn inherit_stdio() -> io::Result<Options> {
        Ok(Options {
            wasi: Some(Wasi::inherit_stdio()?),
            ..Options::default()
        })
    }
}

impl Wasi {
    /// The stdin, the stdout and the stderr of the process, and no argument,
    /// variable or directory.
    pub fn inherit_stdio() -> io::Result<Wasi> {
        let file = |fd: &dyn AsFd| fd.as_fd().try_clone_to_owned().map(File::from);
        Ok(Wasi {
            stdin: file(&io::stdin())?,
            stdout: file(&io::stdout())?,
            stderr: file(&io::stderr())?,
            args: Vec::new(),
            env: Vec::new(),
            dirs: Vec::new(),
        })
    }
}

/// The texts of a [`Wasi`], as the C takes them.
pub(crate) struct WasiTexts {
    pub args: Vec<CString>,
    pub env: Vec<CString>,
    pub dirs: Vec<CString>,
}

impl WasiTexts {
    pub fn new(wasi: &Wasi) -> Result<WasiTexts, StartError> {
        let args = wasi.args.iter().cloned().map(text);
        let env = wasi.env.iter();
        let env = env.map(|(name, value)| text(format!("{name}={value}")));
        Ok(WasiTexts {
            args: args.collect::<Result<_, _>>()?,
            env: env.collect::<Result<_, _>>()?,
            dirs: wasi.dirs.iter().map(dir_text).collect::<Result<_, _>>()?,
        })
    }
}

pub(crate) fn text(text: String) -> Result<CString, StartError> {
    CString::new(text).map_err(|error| StartError(error.to_string()))
}

/// The two paths of `dir` in one text, which the C cuts at the first `::`.
fn dir_text(dir: &Dir) -> Result<CString, StartError> {
    dir.host
        .to_str()
        .map(|host| format!("{}::{host}", dir.guest))
        .filter(|dirs| dirs.find("::") == Some(dir.guest.len()))
        .ok_or_else(|| StartError(format!("the paths of {dir:?} can not be given")))
        .and_then(text)
}
