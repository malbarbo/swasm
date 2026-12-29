//! The handle of a file, which each system has in a form of its own.

use std::fs::File;
use std::io;
#[cfg(unix)]
use std::os::fd::{AsFd, AsRawFd};
#[cfg(windows)]
use std::os::windows::io::{AsHandle, AsRawHandle};

/// Another handle of `stream`, which is one of the stdio of the process.
#[cfg(unix)]
pub(crate) fn duplicate(stream: &impl AsFd) -> io::Result<File> {
    stream.as_fd().try_clone_to_owned().map(File::from)
}

/// Another handle of `stream`, which is one of the stdio of the process.
#[cfg(windows)]
pub(crate) fn duplicate(stream: &impl AsHandle) -> io::Result<File> {
    stream.as_handle().try_clone_to_owned().map(File::from)
}

/// The handle of `file` as the C takes it.
pub(crate) fn raw(file: &File) -> i64 {
    #[cfg(unix)]
    return file.as_raw_fd().into();
    #[cfg(windows)]
    return file.as_raw_handle() as i64;
}
