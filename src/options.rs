//! How a [`Session`](crate::Session) and a [`Program`](crate::Program) are
//! configured.

use std::ffi::CString;
use std::fs::File;
use std::io;
#[cfg(unix)]
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};

use crate::error::StartError;
use crate::stdio::duplicate;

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
        Ok(Wasi {
            stdin: duplicate(&io::stdin())?,
            stdout: duplicate(&io::stdout())?,
            stderr: duplicate(&io::stderr())?,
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
    pub dirs: Vec<DirTexts>,
}

/// The two paths of a [`Dir`].
pub(crate) struct DirTexts {
    pub host: CString,
    pub guest: CString,
}

impl WasiTexts {
    pub fn new(wasi: &Wasi) -> Result<WasiTexts, StartError> {
        let args = wasi.args.iter().cloned().map(text);
        let env = wasi.env.iter();
        let env = env.map(|(name, value)| text(format!("{name}={value}")));
        Ok(WasiTexts {
            args: args.collect::<Result<_, _>>()?,
            env: env.collect::<Result<_, _>>()?,
            dirs: wasi
                .dirs
                .iter()
                .map(DirTexts::new)
                .collect::<Result<_, _>>()?,
        })
    }
}

impl DirTexts {
    fn new(dir: &Dir) -> Result<DirTexts, StartError> {
        Ok(DirTexts {
            host: text(path_bytes(&dir.host)?)?,
            guest: text(dir.guest.as_str())?,
        })
    }
}

fn text(text: impl Into<Vec<u8>>) -> Result<CString, StartError> {
    CString::new(text).map_err(|error| StartError(error.to_string()))
}

/// The bytes that the C takes for `path`: any, as the system does.
#[cfg(unix)]
fn path_bytes(path: &Path) -> Result<&[u8], StartError> {
    Ok(path.as_os_str().as_bytes())
}

/// The bytes that the C takes for `path`: UTF-8, which it changes to UTF-16.
#[cfg(windows)]
fn path_bytes(path: &Path) -> Result<&[u8], StartError> {
    path.to_str()
        .map(str::as_bytes)
        .ok_or_else(|| StartError(format!("the path {path:?} is not Unicode")))
}
