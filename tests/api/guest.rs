//! A module that calls the functions of WASI with what a test gives, and the
//! directory that it sees.

use std::collections::HashMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};

use swasm::{Dir, Export, HostFunction, Options, Session};

use crate::{exports, with_wasi};

/// An error of WASI, by its number.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Errno(pub i32);

pub const EBADF: Errno = Errno(8);
pub const EEXIST: Errno = Errno(20);
pub const EINVAL: Errno = Errno(28);
pub const EISDIR: Errno = Errno(31);
#[cfg(windows)]
pub const ENAMETOOLONG: Errno = Errno(37);
pub const ENOENT: Errno = Errno(44);
pub const ENOTDIR: Errno = Errno(54);
pub const ENOTEMPTY: Errno = Errno(55);
#[cfg(windows)]
pub const ENOTSUP: Errno = Errno(58);
pub const EPIPE: Errno = Errno(64);
pub const ESPIPE: Errno = Errno(70);
pub const ENOTCAPABLE: Errno = Errno(76);

/// The functions that the tests call, with the types of their arguments: `i` is
/// an `i32`, and `I` an `i64`.
const FUNCTIONS: &[(&str, &str)] = &[
    ("clock_res_get", "ii"),
    ("clock_time_get", "iIi"),
    ("fd_allocate", "iII"),
    ("fd_close", "i"),
    ("fd_datasync", "i"),
    ("fd_fdstat_get", "ii"),
    ("fd_fdstat_set_flags", "ii"),
    ("fd_filestat_get", "ii"),
    ("fd_filestat_set_size", "iI"),
    ("fd_filestat_set_times", "iIIi"),
    ("fd_pread", "iiiIi"),
    ("fd_prestat_dir_name", "iii"),
    ("fd_prestat_get", "ii"),
    ("fd_pwrite", "iiiIi"),
    ("fd_read", "iiii"),
    ("fd_readdir", "iiiIi"),
    ("fd_renumber", "ii"),
    ("fd_seek", "iIii"),
    ("fd_sync", "i"),
    ("fd_tell", "ii"),
    ("fd_write", "iiii"),
    ("path_create_directory", "iii"),
    ("path_filestat_get", "iiiii"),
    ("path_filestat_set_times", "iiiiIIi"),
    ("path_link", "iiiiiii"),
    ("path_open", "iiiiiIIii"),
    ("path_remove_directory", "iii"),
    ("path_rename", "iiiiii"),
    ("path_unlink_file", "iii"),
    ("poll_oneoff", "iiii"),
    ("random_get", "ii"),
];

/// A call of a function of WASI, which the module takes from the host.
struct Call {
    args: Vec<i64>,
    /// The memory of the module, before the call and after it.
    memory: Vec<u8>,
    result: Option<i32>,
}

/// Where a call has its arguments and its results in the memory.
const OUT: usize = 0;
const VECTORS: usize = 0x100;
const PATH: usize = 0x1000;
const OTHER_PATH: usize = 0x2000;
const DATA: usize = 0x4000;
const MEMORY: usize = 0x10000;

/// The directory of the test: the first descriptor after the stdio.
pub const DIR: i32 = 3;

pub const CREATE: i32 = 1;
pub const DIRECTORY: i32 = 2;
pub const EXCLUSIVE: i32 = 4;
pub const TRUNCATE: i32 = 8;

pub const APPEND: i32 = 1;
pub const SYNC: i32 = 16;

/// What can be done with a file, and with a directory to list it.
const READ: i64 = 1 << 1;
const WRITE: i64 = 1 << 6;
const FILE: i64 = (1 << 0)     // fd_datasync
    | READ | WRITE
    | (1 << 2)                 // fd_seek
    | (1 << 3)                 // fd_fdstat_set_flags
    | (1 << 4)                 // fd_sync
    | (1 << 5)                 // fd_tell
    | (1 << 8)                 // fd_allocate
    | (1 << 21)                // fd_filestat_get
    | (1 << 22)                // fd_filestat_set_size
    | (1 << 23)                // fd_filestat_set_times
    | (1 << 27); // poll_oneoff
const LIST: i64 = (1 << 14) | (1 << 21);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Device,
    Directory,
    File,
    Link,
    Other(u8),
}

impl Kind {
    fn new(number: u8) -> Kind {
        match number {
            2 => Kind::Device,
            3 => Kind::Directory,
            4 => Kind::File,
            7 => Kind::Link,
            other => Kind::Other(other),
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct Stat {
    pub inode: u64,
    pub kind: Kind,
    pub links: u64,
    pub size: u64,
    pub accessed: u64,
    pub modified: u64,
}

/// What a module waits for in `poll_oneoff`.
#[derive(Clone, Copy)]
pub enum Wait {
    /// So many nanoseconds of the monotonic clock.
    Time(u64),
    Read(i32),
    Write(i32),
}

/// What it gets: the place in the list of what it waited for, and the error.
pub type Event = (u64, Errno);

/// The session, and the `run` of the module of each function that was called.
pub struct Guest(Session<Call>, HashMap<&'static str, Export>);

impl Guest {
    pub fn new(options: Options) -> Guest {
        let functions = vec![
            HostFunction::new("host", "enter", |memory, call: &mut Call, ()| {
                memory.copy_from_slice(&call.memory);
                Ok(())
            }),
            HostFunction::new("host", "arg", |_, call: &mut Call, (index,): (i32,)| {
                Ok(call.args[index as usize])
            }),
            HostFunction::new("host", "leave", |memory, call: &mut Call, (r,): (i32,)| {
                call.memory.copy_from_slice(memory);
                call.result = Some(r);
                Ok(())
            }),
        ];
        let call = Call {
            args: Vec::new(),
            memory: vec![0; MEMORY],
            result: None,
        };
        let mut session = Session::with_host(call, options, functions).unwrap();
        session.start();
        Guest(session, HashMap::new())
    }

    /// One that sees `dir`.
    pub fn in_dir(dir: &Path) -> Guest {
        Guest::new(with_wasi(|wasi| {
            wasi.dirs = vec![Dir {
                host: dir.to_path_buf(),
                guest: "/".to_string(),
            }];
        }))
    }

    pub fn call(&mut self, name: &str, args: &[i64]) -> Result<(), Errno> {
        let &(name, types) = FUNCTIONS.iter().find(|(other, _)| *other == name).unwrap();
        assert_eq!(types.len(), args.len(), "{name}");
        {
            let mut call = self.0.state_mut();
            call.args = args.to_vec();
            call.result = None;
        }
        let run = self.1.entry(name).or_insert_with(|| {
            let [run] = exports(&mut self.0, &module(name, types), ["run"]);
            run
        });
        self.0.call(run).unwrap();
        let result = self.0.state_mut().result;
        match result.unwrap() {
            0 => Ok(()),
            error => Err(Errno(error)),
        }
    }

    fn put(&mut self, at: usize, bytes: &[u8]) -> i64 {
        self.0.state_mut().memory[at..at + bytes.len()].copy_from_slice(bytes);
        at as i64
    }

    fn get(&mut self, at: usize, size: usize) -> Vec<u8> {
        self.0.state_mut().memory[at..at + size].to_vec()
    }

    fn u16(&mut self, at: usize) -> u16 {
        u16::from_le_bytes(self.get(at, 2).try_into().unwrap())
    }

    fn u32(&mut self, at: usize) -> u32 {
        u32::from_le_bytes(self.get(at, 4).try_into().unwrap())
    }

    fn u64(&mut self, at: usize) -> u64 {
        u64::from_le_bytes(self.get(at, 8).try_into().unwrap())
    }

    /// The path that the module sees for the directory `fd`, which it was given.
    pub fn directory_name(&mut self, fd: i32) -> Result<String, Errno> {
        self.call("fd_prestat_get", &[fd.into(), OUT as i64])?;
        let size = self.u32(OUT + 4) as usize;
        let args = [fd.into(), PATH as i64, size as i64];
        self.call("fd_prestat_dir_name", &args)?;
        Ok(String::from_utf8(self.get(PATH, size)).unwrap())
    }

    /// A call whose arguments are a directory, a path and `more`.
    fn at_path(&mut self, name: &str, path: &str, more: &[i64]) -> Result<(), Errno> {
        let at = self.put(PATH, path.as_bytes());
        let args = [&[DIR.into(), at, path.len() as i64], more].concat();
        self.call(name, &args)
    }

    pub fn open(&mut self, path: &str, how: i32, flags: i32) -> Result<i32, Errno> {
        let rights = if how & DIRECTORY == 0 { FILE } else { LIST };
        let at = self.put(PATH, path.as_bytes());
        let size = path.len() as i64;
        let (how, flags) = (how.into(), flags.into());
        let args = [DIR.into(), 1, at, size, how, rights, 0, flags, OUT as i64];
        self.call("path_open", &args)?;
        Ok(self.u32(OUT) as i32)
    }

    /// Puts in the memory the list of buffers of these sizes.
    fn vectors(&mut self, sizes: impl Iterator<Item = usize>) -> [i64; 2] {
        let (mut at, mut count) = (DATA, 0);
        for size in sizes {
            let vector = [(at as u32).to_le_bytes(), (size as u32).to_le_bytes()].concat();
            self.put(VECTORS + 8 * count, &vector);
            (at, count) = (at + size, count + 1);
        }
        [VECTORS as i64, count as i64]
    }

    fn give(&mut self, buffers: &[&str]) -> [i64; 2] {
        self.put(DATA, buffers.concat().as_bytes());
        self.vectors(buffers.iter().map(|buffer| buffer.len()))
    }

    /// Writes the buffers in one call, and says how many bytes it took.
    pub fn write(&mut self, fd: i32, buffers: &[&str]) -> Result<u32, Errno> {
        let [at, count] = self.give(buffers);
        self.call("fd_write", &[fd.into(), at, count, OUT as i64])?;
        Ok(self.u32(OUT))
    }

    pub fn write_at(&mut self, fd: i32, buffers: &[&str], place: i64) -> Result<u32, Errno> {
        let [at, count] = self.give(buffers);
        self.call("fd_pwrite", &[fd.into(), at, count, place, OUT as i64])?;
        Ok(self.u32(OUT))
    }

    fn text(&mut self) -> String {
        let size = self.u32(OUT) as usize;
        String::from_utf8(self.get(DATA, size)).unwrap()
    }

    /// Reads into buffers of these sizes in one call.
    pub fn read(&mut self, fd: i32, sizes: &[usize]) -> Result<String, Errno> {
        let [at, count] = self.vectors(sizes.iter().copied());
        self.call("fd_read", &[fd.into(), at, count, OUT as i64])?;
        Ok(self.text())
    }

    pub fn read_at(&mut self, fd: i32, sizes: &[usize], place: i64) -> Result<String, Errno> {
        let [at, count] = self.vectors(sizes.iter().copied());
        self.call("fd_pread", &[fd.into(), at, count, place, OUT as i64])?;
        Ok(self.text())
    }

    /// Moves from the start (0), the place (1) or the end (2), and says the place.
    pub fn seek(&mut self, fd: i32, by: i64, from: i64) -> Result<u64, Errno> {
        self.call("fd_seek", &[fd.into(), by, from, OUT as i64])?;
        Ok(self.u64(OUT))
    }

    pub fn tell(&mut self, fd: i32) -> Result<u64, Errno> {
        self.call("fd_tell", &[fd.into(), OUT as i64])?;
        Ok(self.u64(OUT))
    }

    pub fn close(&mut self, fd: i32) -> Result<(), Errno> {
        self.call("fd_close", &[fd.into()])
    }

    pub fn create_dir(&mut self, path: &str) -> Result<(), Errno> {
        self.at_path("path_create_directory", path, &[])
    }

    pub fn remove_dir(&mut self, path: &str) -> Result<(), Errno> {
        self.at_path("path_remove_directory", path, &[])
    }

    pub fn unlink(&mut self, path: &str) -> Result<(), Errno> {
        self.at_path("path_unlink_file", path, &[])
    }

    pub fn rename(&mut self, from: &str, to: &str) -> Result<(), Errno> {
        let at = self.put(OTHER_PATH, to.as_bytes());
        let more = [DIR.into(), at, to.len() as i64];
        self.at_path("path_rename", from, &more)
    }

    /// Makes the hard link `to` to `from`.
    pub fn link(&mut self, from: &str, to: &str) -> Result<(), Errno> {
        let (at, other) = (
            self.put(PATH, from.as_bytes()),
            self.put(OTHER_PATH, to.as_bytes()),
        );
        let (dir, size) = (DIR.into(), from.len() as i64);
        let args = [dir, 0, at, size, dir, other, to.len() as i64];
        self.call("path_link", &args)
    }

    fn stat_there(&mut self) -> Stat {
        Stat {
            inode: self.u64(OUT + 8),
            kind: Kind::new(self.get(OUT + 16, 1)[0]),
            links: self.u64(OUT + 24),
            size: self.u64(OUT + 32),
            accessed: self.u64(OUT + 40),
            modified: self.u64(OUT + 48),
        }
    }

    /// Follows a link if `follow`.
    pub fn stat(&mut self, path: &str, follow: bool) -> Result<Stat, Errno> {
        let at = self.put(PATH, path.as_bytes());
        let (dir, size) = (DIR.into(), path.len() as i64);
        let args = [dir, follow.into(), at, size, OUT as i64];
        self.call("path_filestat_get", &args)?;
        Ok(self.stat_there())
    }

    pub fn stat_of(&mut self, fd: i32) -> Result<Stat, Errno> {
        self.call("fd_filestat_get", &[fd.into(), OUT as i64])?;
        Ok(self.stat_there())
    }

    /// The kind of a descriptor and its flags.
    pub fn descriptor(&mut self, fd: i32) -> Result<(Kind, i32), Errno> {
        self.call("fd_fdstat_get", &[fd.into(), OUT as i64])?;
        Ok((Kind::new(self.get(OUT, 1)[0]), self.u16(OUT + 2).into()))
    }

    pub fn set_times(
        &mut self,
        path: &str,
        accessed: u64,
        modified: u64,
        flags: i64,
    ) -> Result<(), Errno> {
        let at = self.put(PATH, path.as_bytes());
        let (dir, size) = (DIR.into(), path.len() as i64);
        let (accessed, modified) = (accessed as i64, modified as i64);
        let args = [dir, 1, at, size, accessed, modified, flags];
        self.call("path_filestat_set_times", &args)
    }

    /// The names and the kinds of a directory, read through a buffer of `size`
    /// bytes from the place that the entry before gives.
    pub fn list(&mut self, fd: i32, size: usize) -> Result<Vec<(String, Kind)>, Errno> {
        self.list_and(fd, size, |_, _| {})
    }

    /// The same, and calls `then` with each name after the call that gave it.
    pub fn list_and(
        &mut self,
        fd: i32,
        size: usize,
        mut then: impl FnMut(&mut Guest, &str),
    ) -> Result<Vec<(String, Kind)>, Errno> {
        const HEADER: usize = 24;
        let (mut entries, mut place) = (Vec::new(), 0);
        loop {
            let args = [fd.into(), DATA as i64, size as i64, place, OUT as i64];
            self.call("fd_readdir", &args)?;
            let used = self.u32(OUT) as usize;
            let (mut at, before) = (0, entries.len());
            while at + HEADER <= used {
                let name = self.u32(DATA + at + 16) as usize;
                if at + HEADER + name > used {
                    break;
                }
                place = self.u64(DATA + at) as i64;
                let kind = Kind::new(self.get(DATA + at + 20, 1)[0]);
                let name = self.get(DATA + at + HEADER, name);
                at += HEADER + name.len();
                entries.push((String::from_utf8(name).unwrap(), kind));
            }
            for (name, _) in &entries[before..] {
                then(self, name);
            }
            if used < size {
                return Ok(entries);
            }
            assert!(at > 0, "no entry fits in {size} bytes");
        }
    }

    pub fn poll(&mut self, waits: &[Wait]) -> Result<Vec<Event>, Errno> {
        const SIZE: usize = 48;
        for (index, wait) in waits.iter().enumerate() {
            let (kind, start, time) = match *wait {
                Wait::Time(time) => (0, 1, time),
                Wait::Read(fd) => (1, fd, 0),
                Wait::Write(fd) => (2, fd, 0),
            };
            let mut bytes = [0; SIZE];
            bytes[..8].copy_from_slice(&(index as u64).to_le_bytes());
            bytes[8] = kind;
            bytes[16..20].copy_from_slice(&start.to_le_bytes());
            bytes[24..32].copy_from_slice(&time.to_le_bytes());
            self.put(DATA + SIZE * index, &bytes);
        }
        let events = PATH;
        let count = waits.len() as i64;
        let args = [DATA as i64, events as i64, count, OUT as i64];
        self.call("poll_oneoff", &args)?;
        let got = self.u32(OUT);
        let event = |index| {
            let at = events + 32 * index as usize;
            (self.u64(at), Errno(self.u16(at + 8).into()))
        };
        Ok((0..got).map(event).collect())
    }

    /// The time of a clock: the real one (0), the monotonic one (1), or the one of
    /// the process (2) or of the thread (3).
    pub fn time(&mut self, clock: i64) -> Result<u64, Errno> {
        self.call("clock_time_get", &[clock, 1, OUT as i64])?;
        Ok(self.u64(OUT))
    }

    pub fn resolution(&mut self, clock: i64) -> Result<u64, Errno> {
        self.call("clock_res_get", &[clock, OUT as i64])?;
        Ok(self.u64(OUT))
    }

    /// `size` random bytes, and the byte after them, which was 0.
    pub fn random(&mut self, size: usize) -> Result<(Vec<u8>, u8), Errno> {
        self.put(DATA, &vec![0; size + 1]);
        self.call("random_get", &[DATA as i64, size as i64])?;
        let bytes = self.get(DATA, size + 1);
        Ok((bytes[..size].to_vec(), bytes[size]))
    }
}

/// A module whose `run` calls the function `name` of WASI.
fn module(name: &str, types: &str) -> String {
    let (mut params, mut args) = (String::new(), String::new());
    for (index, ty) in types.chars().enumerate() {
        let arg = format!("(call $arg (i32.const {index}))");
        if ty == 'i' {
            params += " i32";
            args += &format!("(i32.wrap_i64 {arg})");
        } else {
            params += " i64";
            args += &arg;
        }
    }
    format!(
        r#"(module
            (import "wasi_snapshot_preview1" "{name}" (func $f (param{params}) (result i32)))
            (import "host" "enter" (func $enter))
            (import "host" "arg" (func $arg (param i32) (result i64)))
            (import "host" "leave" (func $leave (param i32)))
            (memory (export "memory") 1)
            (func (export "run") (call $enter) (call $leave (call $f {args}))))"#
    )
}

/// A new directory, which goes with the value.
pub struct Temporary(PathBuf);

impl Temporary {
    pub fn new() -> Temporary {
        static COUNT: AtomicU32 = AtomicU32::new(0);
        let count = COUNT.fetch_add(1, Ordering::Relaxed);
        let name = format!("swasm-{}-{count}", std::process::id());
        let path = std::env::temp_dir().join(name);
        fs::create_dir(&path).unwrap();
        Temporary(path)
    }

    pub fn path(&self) -> &Path {
        &self.0
    }
}

impl Drop for Temporary {
    fn drop(&mut self) {
        let removed = fs::remove_dir_all(&self.0);
        if !std::thread::panicking() {
            removed.unwrap();
        }
    }
}
