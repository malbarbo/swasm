//! What the functions of WASI do, on every system. The results are those of
//! Linux.

use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::path::Path;
use std::thread;
use std::time::{Duration, Instant, SystemTime};

use crate::guest::{
    APPEND, CREATE, DIR, DIRECTORY, EBADF, EEXIST, EINVAL, EISDIR, ENOENT, ENOTCAPABLE, ENOTDIR,
    ENOTEMPTY, EPIPE, ESPIPE, EXCLUSIVE, Errno, Guest, Kind, SYNC, TRUNCATE, Temporary, Wait,
};
use crate::{file, run, with, with_wasi};

const START: i64 = 0;
const PLACE: i64 = 1;
const END: i64 = 2;

fn guest() -> (Temporary, Guest) {
    let dir = Temporary::new();
    let guest = Guest::in_dir(dir.path());
    (dir, guest)
}

/// The nanoseconds from 1970 to `time`.
fn nanoseconds(time: SystemTime) -> u64 {
    let since = time.duration_since(SystemTime::UNIX_EPOCH).unwrap();
    since.as_nanos().try_into().unwrap()
}

#[test]
fn a_file_has_what_was_written() {
    let (dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write(fd, &["one ", "", "two"]), Ok(7));
    assert_eq!(fs::read(dir.path().join("a")).unwrap(), b"one two");
    assert_eq!(guest.read(fd, &[8]), Ok(String::new()));
    assert_eq!(guest.seek(fd, 0, START), Ok(0));
    assert_eq!(guest.read(fd, &[2, 0, 3]), Ok("one t".to_string()));
    assert_eq!(guest.read(fd, &[1, 9]), Ok("wo".to_string()));
    assert_eq!(guest.call("fd_sync", &[fd.into()]), Ok(()));
    assert_eq!(guest.call("fd_datasync", &[fd.into()]), Ok(()));
    assert_eq!(guest.close(fd), Ok(()));
    assert_eq!(guest.read(fd, &[1]), Err(EBADF));
    assert_eq!(guest.close(fd), Err(EBADF));
}

#[test]
fn a_file_opens_as_its_flags_say() {
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    assert_eq!(guest.open("a", 0, 0), Err(ENOENT));
    assert_eq!(guest.open("none/a", CREATE, 0), Err(ENOENT));
    fs::write(&path, "abc").unwrap();
    assert_eq!(guest.open("a", CREATE | EXCLUSIVE, 0), Err(EEXIST));
    assert_eq!(guest.open("a", DIRECTORY, 0), Err(ENOTDIR));
    assert_eq!(guest.open("a/b", 0, 0), Err(ENOTDIR));
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.read(fd, &[9]), Ok("abc".to_string()));
    let fd = guest.open("a", TRUNCATE, 0).unwrap();
    assert_eq!(guest.read(fd, &[9]), Ok(String::new()));
    assert_eq!(fs::read(&path).unwrap(), b"");
}

#[test]
fn a_file_with_sync_takes_any_size() {
    let (dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, SYNC).unwrap();
    assert_eq!(guest.write(fd, &["abc"]), Ok(3));
    assert_eq!(guest.write(fd, &["d"]), Ok(1));
    assert_eq!(fs::read(dir.path().join("a")).unwrap(), b"abcd");
}

#[test]
fn an_append_goes_to_the_end() {
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    fs::write(&path, "abc").unwrap();
    let fd = guest.open("a", 0, APPEND).unwrap();
    assert_eq!(guest.descriptor(fd), Ok((Kind::File, APPEND)));
    assert_eq!(guest.write(fd, &["d", "e"]), Ok(2));
    assert_eq!(guest.tell(fd), Ok(5));
    assert_eq!(guest.seek(fd, 0, START), Ok(0));
    // Another program writes too.
    let mut other = File::options().append(true).open(&path).unwrap();
    other.write_all(b"f").unwrap();
    assert_eq!(guest.write(fd, &["g"]), Ok(1));
    assert_eq!(fs::read(&path).unwrap(), b"abcdefg");
    assert_eq!(guest.tell(fd), Ok(7));
}

#[test]
fn the_flag_of_append_can_change() {
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    fs::write(&path, "abc").unwrap();
    let fd = guest.open("a", 0, 0).unwrap();
    assert_eq!(guest.descriptor(fd), Ok((Kind::File, 0)));
    let set = |guest: &mut Guest, flags| guest.call("fd_fdstat_set_flags", &[fd.into(), flags]);
    assert_eq!(set(&mut guest, APPEND.into()), Ok(()));
    assert_eq!(guest.descriptor(fd), Ok((Kind::File, APPEND)));
    assert_eq!(guest.write(fd, &["d"]), Ok(1));
    assert_eq!(set(&mut guest, 0), Ok(()));
    assert_eq!(guest.seek(fd, 0, START), Ok(0));
    assert_eq!(guest.write(fd, &["A"]), Ok(1));
    assert_eq!(fs::read(&path).unwrap(), b"Abcd");
}

#[test]
fn a_read_and_a_write_at_a_place_do_not_move_the_file() {
    let (dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write(fd, &["0123456789"]), Ok(10));
    assert_eq!(guest.seek(fd, 4, START), Ok(4));
    assert_eq!(guest.write_at(fd, &["ab", "", "c"], 6), Ok(3));
    assert_eq!(guest.tell(fd), Ok(4));
    assert_eq!(guest.read_at(fd, &[1, 0, 2], 5), Ok("5ab".to_string()));
    assert_eq!(guest.read_at(fd, &[2, 9, 9], 6), Ok("abc9".to_string()));
    assert_eq!(guest.read_at(fd, &[2], 50), Ok(String::new()));
    assert_eq!(guest.tell(fd), Ok(4));
    assert_eq!(guest.read(fd, &[2]), Ok("45".to_string()));
    assert_eq!(guest.write_at(fd, &["z"], 12), Ok(1));
    assert_eq!(fs::read(dir.path().join("a")).unwrap(), b"012345abc9\0\0z");
}

#[test]
fn a_seek_goes_from_the_start_the_place_and_the_end() {
    let (_dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write(fd, &["0123456789"]), Ok(10));
    assert_eq!(guest.seek(fd, -3, END), Ok(7));
    assert_eq!(guest.seek(fd, -2, PLACE), Ok(5));
    assert_eq!(guest.read(fd, &[1]), Ok("5".to_string()));
    assert_eq!(guest.seek(fd, -7, PLACE), Err(EINVAL));
    assert_eq!(guest.seek(fd, 0, 3), Err(EINVAL));
    assert_eq!(guest.tell(fd), Ok(6));
    assert_eq!(guest.seek(fd, 5, END), Ok(15));
}

#[test]
fn an_argument_is_cut_to_its_type() {
    // The whence of WASI has 8 bits, and the flags have 16.
    let (_dir, mut guest) = guest();
    let fd = guest.open("a", 0x10000 | CREATE, 0x10000 | APPEND).unwrap();
    assert_eq!(guest.descriptor(fd), Ok((Kind::File, APPEND)));
    assert_eq!(guest.write(fd, &["0123456789"]), Ok(10));
    assert_eq!(guest.seek(fd, -3, 0x700 | END), Ok(7));
    let set = guest.call("fd_fdstat_set_flags", &[fd.into(), 0x50000]);
    assert_eq!(set, Ok(()));
    assert_eq!(guest.set_times("a", 5000, 7000, 0x30000 | 4), Ok(()));
    assert_eq!(guest.stat_of(fd).unwrap().modified, 7000);
}

#[test]
fn the_size_of_a_file_changes() {
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    fs::write(&path, "abc").unwrap();
    let fd = guest.open("a", 0, 0).unwrap();
    let id = i64::from(fd);
    assert_eq!(guest.call("fd_filestat_set_size", &[id, 5]), Ok(()));
    assert_eq!(fs::read(&path).unwrap(), b"abc\0\0");
    assert_eq!(guest.call("fd_filestat_set_size", &[id, 2]), Ok(()));
    assert_eq!(fs::read(&path).unwrap(), b"ab");
    assert_eq!(guest.call("fd_allocate", &[id, 1, 3]), Ok(()));
    assert_eq!(fs::read(&path).unwrap(), b"ab\0\0");
    assert_eq!(guest.call("fd_allocate", &[id, 0, 1]), Ok(()));
    assert_eq!(fs::read(&path).unwrap(), b"ab\0\0");
    assert_eq!(guest.call("fd_allocate", &[id, 0, 0]), Err(EINVAL));
    assert_eq!(guest.tell(fd), Ok(0));
}

#[test]
fn a_list_has_each_entry_once() {
    let (dir, mut guest) = guest();
    let mut expected = vec![
        (".".to_string(), Kind::Directory),
        ("..".to_string(), Kind::Directory),
        ("dir".to_string(), Kind::Directory),
        ("maçã λ 🍎".to_string(), Kind::File),
    ];
    fs::create_dir(dir.path().join("dir")).unwrap();
    fs::write(dir.path().join("maçã λ 🍎"), "").unwrap();
    for index in 0..60 {
        let name = format!("{index:0width$}", width = 1 + index);
        fs::write(dir.path().join(&name), "").unwrap();
        expected.push((name, Kind::File));
    }
    expected.sort_by(|(one, _), (other, _)| one.cmp(other));
    let fd = guest.open(".", DIRECTORY, 0).unwrap();
    // Each list begins again at the start. The first has a call for each entry or
    // two, and the last has one call.
    for size in [90, 300, 20_000] {
        let mut entries = guest.list(fd, size).unwrap();
        entries.sort_by(|(one, _), (other, _)| one.cmp(other));
        assert_eq!(entries, expected, "{size}");
    }
}

#[test]
fn a_list_goes_on_after_any_entry() {
    let (dir, mut guest) = guest();
    for name in ["a", "b", "c", "d"] {
        fs::write(dir.path().join(name), "").unwrap();
    }
    let fd = guest.open(".", DIRECTORY, 0).unwrap();
    // One entry fits in each call.
    let entries = guest.list(fd, 27).unwrap();
    let mut names: Vec<_> = entries.into_iter().map(|(name, _)| name).collect();
    names.sort();
    assert_eq!(names, [".", "..", "a", "b", "c", "d"]);
}

#[test]
fn a_list_misses_nothing_when_its_files_go() {
    let (dir, mut guest) = guest();
    for index in 0..200 {
        fs::write(dir.path().join(format!("{index:03}")), "").unwrap();
    }
    let fd = guest.open(".", DIRECTORY, 0).unwrap();
    // A buffer has some entries and a part of another, as those of wasi-libc.
    let mut seen = Vec::new();
    let list = guest.list_and(fd, 500, |guest, name| {
        if !name.starts_with('.') {
            assert_eq!(guest.unlink(name), Ok(()));
            seen.push(name.to_string());
        }
    });
    assert!(list.is_ok());
    seen.sort();
    let all: Vec<_> = (0..200).map(|index| format!("{index:03}")).collect();
    assert_eq!(seen, all);
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 0);
    // A new list sees the directory as it is now.
    assert_eq!(guest.list(fd, 500).unwrap().len(), 2);
}

#[test]
fn a_call_with_no_buffer_does_nothing() {
    let (_dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write(fd, &[]), Ok(0));
    assert_eq!(guest.read(fd, &[]), Ok(String::new()));
    for place in [0, 50] {
        assert_eq!(guest.write_at(fd, &[], place), Ok(0));
        assert_eq!(guest.read_at(fd, &[], place), Ok(String::new()));
    }
    assert_eq!(guest.stat("a", false).unwrap().size, 0);
}

#[test]
fn a_call_with_no_buffer_checks_its_other_arguments() {
    let (_dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write_at(fd, &[], -1), Err(EINVAL));
    assert_eq!(guest.read_at(fd, &[], -1), Err(EINVAL));
    assert_eq!(guest.close(fd), Ok(()));
    assert_eq!(guest.write_at(fd, &[], 0), Err(EBADF));
    assert_eq!(guest.read_at(fd, &[], 0), Err(EBADF));

    let (stdin, _to_stdin) = io::pipe().unwrap();
    let (_from_stdout, stdout) = io::pipe().unwrap();
    let mut guest = Guest::new(with_wasi(|wasi| {
        (wasi.stdin, wasi.stdout) = (file(stdin), file(stdout));
    }));
    assert_eq!(guest.write_at(1, &[], 0), Err(ESPIPE));
    assert_eq!(guest.read_at(0, &[], 0), Err(ESPIPE));
}

/// A system has a limit of buffers in a call, which is 1,024 on Linux and macOS.
#[test]
fn a_call_can_have_any_number_of_buffers() {
    let (dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    let some = 1024..=1025;
    let digits: Vec<String> = (0..1025).map(|i| (i % 10).to_string()).collect();
    let digits: Vec<&str> = digits.iter().map(String::as_str).collect();
    let all = digits.concat();
    assert!(some.contains(&guest.write(fd, &digits).unwrap()));
    assert!(some.contains(&guest.write_at(fd, &digits, 0).unwrap()));
    let written = fs::read_to_string(dir.path().join("a")).unwrap();
    assert!(some.contains(&(written.len() as u32)) && all.starts_with(&written));

    assert_eq!(guest.seek(fd, 0, START), Ok(0));
    let read = guest.read(fd, &[1; 1025]).unwrap();
    assert!(read.len() >= 1024 && written.starts_with(&read));
    let read = guest.read_at(fd, &[1; 1025], 0).unwrap();
    assert!(read.len() >= 1024 && written.starts_with(&read));
}

/// No bytes would say that the file ended.
#[test]
fn the_empty_buffers_at_the_start_do_not_end_a_read() {
    let (_dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    let mut texts = [""; 1025];
    texts[1024] = "ab";
    assert_eq!(guest.write(fd, &texts), Ok(2));
    assert_eq!(guest.write_at(fd, &texts, 1), Ok(2));
    assert_eq!(guest.seek(fd, 0, START), Ok(0));
    let sizes = texts.map(str::len);
    assert_eq!(guest.read(fd, &sizes), Ok("aa".to_string()));
    assert_eq!(guest.read_at(fd, &sizes, 1), Ok("ab".to_string()));
}

#[test]
fn a_buffer_can_have_more_than_two_gib() {
    let dir = Temporary::new();
    let path = dir.path().join("in");
    fs::write(&path, "abc").unwrap();
    let mut session = with(with_wasi(|wasi| wasi.stdin = File::open(&path).unwrap()));
    // The second list has a small buffer, and with the next more than 2 GiB. The
    // third has an empty one before that of 2 GiB.
    let wat = r#"(module (import "wasi_snapshot_preview1" "fd_read"
            (func $read (param i32 i32 i32 i32) (result i32)))
        (import "wasi_snapshot_preview1" "fd_pread"
            (func $pread (param i32 i32 i32 i64 i32) (result i32)))
        (import "wasi_snapshot_preview1" "fd_seek"
            (func $fd_seek (param i32 i64 i32 i32) (result i32)))
        (memory (export "memory") 0x8002)
        (data (i32.const 0) "\00\00\01\00\00\00\00\80")
        (data (i32.const 8) "\00\00\01\00\01\00\00\00\00\00\01\00\ff\ff\ff\7f")
        (data (i32.const 40) "\00\00\01\00\00\00\00\00\00\00\01\00\00\00\00\80")
        (func $got (param $error i32) (param $size i32)
            (if (local.get $error) (then unreachable))
            (if (i32.ne (i32.load (i32.const 32)) (local.get $size)) (then unreachable)))
        (func $seek (if (call $fd_seek (i32.const 0) (i64.const 0) (i32.const 0) (i32.const 32))
            (then unreachable)))
        (func (export "run")
            (call $got (call $pread (i32.const 0) (i32.const 0) (i32.const 1) (i64.const 1)
                (i32.const 32)) (i32.const 2))
            (call $got (call $pread (i32.const 0) (i32.const 40) (i32.const 2) (i64.const 1)
                (i32.const 32)) (i32.const 2))
            (call $got (call $read (i32.const 0) (i32.const 40) (i32.const 2) (i32.const 32))
                (i32.const 3))
            (call $seek)
            (call $got (call $read (i32.const 0) (i32.const 0) (i32.const 1) (i32.const 32))
                (i32.const 3))
            (call $got (call $read (i32.const 0) (i32.const 8) (i32.const 2) (i32.const 32))
                (i32.const 0))))"#;
    assert_eq!(run(&mut session, wat), Ok(()));
}

#[test]
fn a_file_is_not_a_directory() {
    let (_dir, mut guest) = guest();
    let file = guest.open("a", CREATE, 0).unwrap();
    assert!(guest.list(file, 100).is_err());
    assert_eq!(guest.create_dir("a"), Err(EEXIST));
    assert_eq!(guest.create_dir("a/b"), Err(ENOTDIR));
    assert_eq!(guest.remove_dir("a"), Err(ENOTDIR));
    assert_eq!(guest.stat("a/b", true), Err(ENOTDIR));
}

#[test]
fn directories_come_and_go() {
    let (dir, mut guest) = guest();
    assert_eq!(guest.create_dir("d"), Ok(()));
    assert_eq!(guest.create_dir("d"), Err(EEXIST));
    assert_eq!(guest.create_dir("none/d"), Err(ENOENT));
    assert_eq!(guest.create_dir("d/e"), Ok(()));
    assert!(dir.path().join("d/e").is_dir());
    assert_eq!(guest.remove_dir("d"), Err(ENOTEMPTY));
    assert_eq!(guest.unlink("d/e"), Err(EISDIR));
    assert_eq!(guest.remove_dir("d/e"), Ok(()));
    assert_eq!(guest.remove_dir("d/e"), Err(ENOENT));
    assert_eq!(guest.remove_dir("d"), Ok(()));
    assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 0);
}

#[test]
fn a_rename_moves_and_replaces() {
    let (dir, mut guest) = guest();
    let at = |name: &str| dir.path().join(name);
    fs::write(at("a"), "a").unwrap();
    fs::write(at("b"), "b").unwrap();
    fs::create_dir(at("d")).unwrap();
    assert_eq!(guest.rename("none", "c"), Err(ENOENT));
    assert_eq!(guest.rename("a", "b"), Ok(()));
    assert!(!at("a").exists());
    assert_eq!(fs::read(at("b")).unwrap(), b"a");
    assert_eq!(guest.rename("b", "d/b"), Ok(()));
    assert_eq!(fs::read(at("d/b")).unwrap(), b"a");
    assert_eq!(guest.rename("d", "e"), Ok(()));
    assert_eq!(fs::read(at("e/b")).unwrap(), b"a");
    fs::write(at("a"), "a").unwrap();
    assert_eq!(guest.rename("a", "e"), Err(EISDIR));
    assert_eq!(guest.rename("e", "a"), Err(ENOTDIR));
    fs::create_dir(at("f")).unwrap();
    assert_eq!(guest.rename("f", "e"), Err(ENOTEMPTY));
    if is_wine("a rename over an empty directory") {
        return;
    }
    assert_eq!(guest.rename("e", "f"), Ok(()));
    assert_eq!(fs::read(at("f/b")).unwrap(), b"a");
}

#[test]
fn an_open_file_can_be_renamed_and_removed() {
    let (dir, mut guest) = guest();
    let fd = guest.open("a", CREATE, 0).unwrap();
    assert_eq!(guest.write(fd, &["abc"]), Ok(3));
    assert_eq!(guest.rename("a", "b"), Ok(()));
    assert_eq!(guest.unlink("b"), Ok(()));
    assert_eq!(guest.unlink("b"), Err(ENOENT));
    assert!(!dir.path().join("b").exists());
    assert_eq!(guest.read_at(fd, &[9], 0), Ok("abc".to_string()));
    // The name is free, also with the file open.
    assert!(guest.open("b", CREATE | EXCLUSIVE, 0).is_ok());
}

#[test]
fn a_hard_link_is_the_same_file() {
    let (dir, mut guest) = guest();
    fs::write(dir.path().join("a"), "abc").unwrap();
    assert_eq!(guest.link("a", "b"), Ok(()));
    assert_eq!(guest.link("a", "b"), Err(EEXIST));
    assert_eq!(guest.link("none", "c"), Err(ENOENT));
    let (one, other) = (guest.stat("a", true), guest.stat("b", true));
    assert_eq!(one, other);
    assert_eq!(one.unwrap().links, 2);
    assert_eq!(guest.unlink("a"), Ok(()));
    assert_eq!(fs::read(dir.path().join("b")).unwrap(), b"abc");
}

#[test]
fn a_file_says_its_kind_its_size_and_its_times() {
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    fs::write(&path, "abc").unwrap();
    let fd = guest.open("a", 0, 0).unwrap();
    let stat = guest.stat("a", true).unwrap();
    assert_eq!(guest.stat_of(fd).as_ref(), Ok(&stat));
    assert_eq!((stat.kind, stat.links, stat.size), (Kind::File, 1, 3));
    let modified = fs::metadata(&path).unwrap().modified().unwrap();
    assert_eq!(stat.modified, nanoseconds(modified));
    let other = guest.stat(".", true).unwrap();
    assert_eq!(other.kind, Kind::Directory);
    assert_ne!(other.inode, stat.inode);
    assert_eq!(guest.descriptor(DIR).unwrap().0, Kind::Directory);
    assert_eq!(guest.stat("none", true), Err(ENOENT));
}

#[test]
fn the_times_of_a_file_change() {
    const ACCESSED: i64 = 1;
    const MODIFIED: i64 = 4;
    const MODIFIED_NOW: i64 = 8;
    // Windows counts the time by 100 nanoseconds.
    const ONE: u64 = 1_000_000_000_123_456_700;
    const OTHER: u64 = 1_500_000_000_000_000_000;
    let (dir, mut guest) = guest();
    let path = dir.path().join("a");
    fs::write(&path, "abc").unwrap();
    let times = |guest: &mut Guest| {
        let stat = guest.stat("a", true).unwrap();
        (stat.accessed, stat.modified)
    };
    let both = ACCESSED | MODIFIED;
    assert_eq!(guest.set_times("a", ONE, OTHER, both), Ok(()));
    assert_eq!(times(&mut guest), (ONE, OTHER));
    let modified = fs::metadata(&path).unwrap().modified().unwrap();
    assert_eq!(nanoseconds(modified), OTHER);
    assert_eq!(guest.set_times("a", OTHER, ONE, MODIFIED), Ok(()));
    assert_eq!(times(&mut guest), (ONE, ONE));
    let fd = guest.open("a", 0, 0).unwrap();
    let args = [fd.into(), OTHER as i64, 0, ACCESSED];
    assert_eq!(guest.call("fd_filestat_set_times", &args), Ok(()));
    assert_eq!(times(&mut guest), (OTHER, ONE));
    let now = nanoseconds(SystemTime::now());
    assert_eq!(guest.set_times("a", 0, 0, MODIFIED_NOW), Ok(()));
    let (accessed, modified) = times(&mut guest);
    assert_eq!(accessed, OTHER);
    // The clock of the files can be some milliseconds late.
    assert!(modified.abs_diff(now) < 10_000_000_000, "{modified} {now}");
    let bad = guest.set_times("a", 0, 0, MODIFIED | MODIFIED_NOW);
    assert_eq!(bad, Err(EINVAL));
    // A directory has times too.
    fs::create_dir(dir.path().join("d")).unwrap();
    assert_eq!(guest.set_times("d", ONE, OTHER, both), Ok(()));
    assert_eq!(guest.stat("d", true).unwrap().modified, OTHER);
}

#[test]
fn a_descriptor_moves_over_another() {
    let (_dir, mut guest) = guest();
    let one = guest.open("a", CREATE, 0).unwrap();
    let other = guest.open("b", CREATE, 0).unwrap();
    assert_eq!(guest.write(one, &["abc"]), Ok(3));
    let args = [one.into(), other.into()];
    assert_eq!(guest.call("fd_renumber", &args), Ok(()));
    assert_eq!(guest.tell(one), Err(EBADF));
    assert_eq!(guest.tell(other), Ok(3));
}

/// The paths that leave the directory `in`, whose brother is `out`.
const OUTSIDE: [&str; 6] = [
    "..",
    "../out",
    "../out/a",
    "d/../../out/a",
    "./../in/d",
    "/a",
];

/// The directory `in` with a file `a` and a directory `d`, beside `out` with a
/// file `a`.
fn inside_and_outside() -> (Temporary, Guest) {
    let dir = Temporary::new();
    let (inside, outside) = (dir.path().join("in"), dir.path().join("out"));
    fs::create_dir_all(inside.join("d")).unwrap();
    fs::create_dir(&outside).unwrap();
    fs::write(outside.join("a"), "secret").unwrap();
    fs::write(inside.join("a"), "a").unwrap();
    let guest = Guest::in_dir(&inside);
    (dir, guest)
}

/// Whether this is Wine, whose shell sets the variable. It does not have `what`,
/// which only a real Windows tests.
fn is_wine(what: &str) -> bool {
    let is_wine = std::env::var_os("SWASM_IN_WINE").is_some();
    if is_wine {
        println!("skipped: {what}");
    }
    is_wine
}

/// Every function that takes a path gives `error` for this one.
fn is_refused(guest: &mut Guest, path: &str, error: Errno) {
    for how in [0, CREATE, CREATE | EXCLUSIVE, TRUNCATE, DIRECTORY] {
        assert_eq!(guest.open(path, how, 0), Err(error), "{path} {how}");
    }
    for follow in [false, true] {
        assert_eq!(guest.stat(path, follow), Err(error), "{path}");
    }
    assert_eq!(guest.set_times(path, 0, 0, 5), Err(error), "{path}");
    assert_eq!(guest.create_dir(path), Err(error), "{path}");
    assert_eq!(guest.remove_dir(path), Err(error), "{path}");
    assert_eq!(guest.unlink(path), Err(error), "{path}");
    assert_eq!(guest.rename(path, "b"), Err(error), "{path}");
    assert_eq!(guest.rename("a", path), Err(error), "{path}");
    assert_eq!(guest.link(path, "b"), Err(error), "{path}");
    assert_eq!(guest.link("a", path), Err(error), "{path}");
}

#[test]
fn no_path_leaves_its_directory() {
    let (dir, mut guest) = inside_and_outside();
    let (inside, outside) = (dir.path().join("in"), dir.path().join("out"));
    for path in OUTSIDE {
        is_refused(&mut guest, path, ENOTCAPABLE);
    }
    assert_eq!(fs::read(outside.join("a")).unwrap(), b"secret");
    assert_eq!(names(&outside), ["a"]);
    assert_eq!(names(&inside), ["a", "d"]);
    assert_eq!(names(dir.path()), ["in", "out"]);
    // These stay in it.
    assert!(guest.open("d/../a", 0, 0).is_ok());
    assert!(guest.open("./d/.././/a", 0, 0).is_ok());
}

/// The names in a directory, in order.
fn names(path: &Path) -> Vec<String> {
    let entries = fs::read_dir(path).unwrap();
    let name = |entry: io::Result<fs::DirEntry>| entry.unwrap().file_name().into_string();
    let mut names: Vec<_> = entries.map(|entry| name(entry).unwrap()).collect();
    names.sort();
    names
}

#[test]
fn the_clocks_go_on() {
    const REAL: i64 = 0;
    const MONOTONIC: i64 = 1;
    const PROCESS: i64 = 2;
    const THREAD: i64 = 3;
    let (_dir, mut guest) = guest();
    for clock in [REAL, MONOTONIC, PROCESS, THREAD] {
        let resolution = guest.resolution(clock).unwrap();
        assert!((1..100_000_000).contains(&resolution), "{clock}");
    }
    let before = nanoseconds(SystemTime::now());
    let real = guest.time(REAL).unwrap();
    let after = nanoseconds(SystemTime::now());
    // A system can have a clock with less of the time in Rust.
    let margin = 100_000_000;
    assert!((before - margin..after + margin).contains(&real));

    let start = Instant::now();
    let first = guest.time(MONOTONIC).unwrap();
    let busy = guest.time(THREAD).unwrap();
    thread::sleep(Duration::from_millis(50));
    let slept = guest.time(MONOTONIC).unwrap() - first;
    let passed = start.elapsed().as_nanos() as u64;
    // The system can adjust the pace of one of the two clocks, as macOS does.
    let most = passed + passed / 100;
    assert!((45_000_000..=most).contains(&slept), "{slept} {passed}");
    // A thread that sleeps has no time of its own.
    let busy = guest.time(THREAD).unwrap() - busy;
    assert!(busy < slept, "{busy} {slept}");

    // The clock of the system that has the least detail goes by 16 ms.
    let (process, thread) = (guest.time(PROCESS).unwrap(), guest.time(THREAD).unwrap());
    while guest.time(THREAD).unwrap() < thread + 40_000_000 {}
    let process = guest.time(PROCESS).unwrap() - process;
    assert!(process >= 20_000_000, "{process}");
    // Less than a day: it does not count from a date.
    assert!(guest.time(PROCESS).unwrap() < 86_400_000_000_000);
    assert_eq!(guest.time(9), Err(EINVAL));
}

#[test]
fn a_poll_sleeps_and_sees_a_file_ready() {
    let (_dir, mut guest) = guest();
    let start = Instant::now();
    let time = Wait::Time(30_000_000);
    assert_eq!(guest.poll(&[time]), Ok(vec![(0, Errno(0))]));
    let slept = start.elapsed();
    assert!(slept >= Duration::from_millis(29), "{slept:?}");
    // The first of two ends the wait.
    let events = guest.poll(&[Wait::Time(3_600_000_000_000), time]);
    assert_eq!(events, Ok(vec![(1, Errno(0))]));
    let fd = guest.open("a", CREATE, 0).unwrap();
    let events = guest.poll(&[Wait::Read(fd), Wait::Write(fd)]);
    assert_eq!(events, Ok(vec![(0, Errno(0)), (1, Errno(0))]));
    let events = guest.poll(&[Wait::Read(99)]);
    assert_eq!(events, Ok(vec![(0, EBADF)]));
}

#[test]
fn the_random_bytes_differ_and_end_where_asked() {
    let (_dir, mut guest) = guest();
    let (one, after) = guest.random(64).unwrap();
    assert_eq!(after, 0);
    assert_ne!(one, guest.random(64).unwrap().0);
    // More than the 256 bytes that a system gives in one call.
    let (many, after) = guest.random(20_000).unwrap();
    assert_eq!(after, 0);
    assert!(
        many.chunks(64)
            .all(|part| part.iter().any(|byte| *byte != 0))
    );
}

#[test]
fn the_stdio_can_be_files() {
    let dir = Temporary::new();
    let at = |name: &str| dir.path().join(name);
    fs::write(at("in"), "a line\nand more").unwrap();
    let mut guest = Guest::new(with_wasi(|wasi| {
        wasi.stdin = File::open(at("in")).unwrap();
        wasi.stdout = File::create(at("out")).unwrap();
        wasi.stderr = File::create(at("err")).unwrap();
    }));
    assert_eq!(guest.read(0, &[4, 9]), Ok("a line\nand mo".to_string()));
    assert_eq!(guest.read(0, &[9]), Ok("re".to_string()));
    assert_eq!(guest.read(0, &[9]), Ok(String::new()));
    assert_eq!(guest.write(1, &["o", "u"]), Ok(2));
    assert_eq!(guest.write(1, &["t"]), Ok(1));
    assert_eq!(guest.write(2, &["err"]), Ok(3));
    assert_eq!(guest.descriptor(1).unwrap().0, Kind::File);
    assert_eq!(fs::read(at("out")).unwrap(), b"out");
    assert_eq!(fs::read(at("err")).unwrap(), b"err");
}

#[test]
fn the_stdio_can_be_pipes() {
    let (stdin, mut to_stdin) = io::pipe().unwrap();
    let (mut from_stdout, stdout) = io::pipe().unwrap();
    let mut guest = Guest::new(with_wasi(|wasi| {
        wasi.stdin = file(stdin);
        wasi.stdout = file(stdout);
    }));
    // A read gives what is there, and does not wait to fill the buffers.
    to_stdin.write_all(b"abc").unwrap();
    assert_eq!(guest.read(0, &[2]), Ok("ab".to_string()));
    assert_eq!(guest.read(0, &[5, 5]), Ok("c".to_string()));
    drop(to_stdin);
    assert_eq!(guest.read(0, &[5]), Ok(String::new()));
    // It has no right to it.
    assert_eq!(guest.seek(0, 0, START), Err(ENOTCAPABLE));

    assert_eq!(guest.write(1, &["on", "e"]), Ok(3));
    let mut bytes = [0; 9];
    assert_eq!(from_stdout.read(&mut bytes).unwrap(), 3);
    assert_eq!(&bytes[..3], b"one");
    drop(from_stdout);
    assert_eq!(guest.write(1, &["two"]), Err(EPIPE));
}

/// What Windows does not have, or has in another form.
#[cfg(unix)]
mod unix {
    use std::os::unix::fs::symlink;

    use super::*;

    #[test]
    fn a_link_is_followed_only_inside() {
        let (dir, mut guest) = inside_and_outside();
        let (inside, outside) = (dir.path().join("in"), dir.path().join("out"));
        for (target, link) in [
            ("a", "good"),
            ("../a", "d/good"),
            ("../out/a", "file"),
            ("../out", "dir"),
        ] {
            symlink(target, inside.join(link)).unwrap();
        }
        symlink(outside.join("a"), inside.join("whole")).unwrap();
        for path in ["good", "d/good"] {
            let fd = guest.open(path, 0, 0).unwrap();
            assert_eq!(guest.read(fd, &[9]), Ok("a".to_string()), "{path}");
        }
        assert_eq!(guest.stat("good", false).unwrap().kind, Kind::Link);
        assert_eq!(guest.stat("good", true).unwrap().kind, Kind::File);
        for path in ["file", "dir/a", "whole"] {
            assert_eq!(guest.open(path, 0, 0), Err(ENOTCAPABLE), "{path}");
            assert_eq!(guest.stat(path, true), Err(ENOTCAPABLE), "{path}");
        }
        assert_eq!(guest.unlink("dir/a"), Err(ENOTCAPABLE));
        assert_eq!(guest.unlink("file"), Ok(()));
        assert_eq!(fs::read(outside.join("a")).unwrap(), b"secret");
    }

    #[test]
    fn a_poll_sees_a_directory_and_a_device_ready() {
        let null = || File::options().read(true).write(true).open("/dev/null");
        let dir = Temporary::new();
        let mut guest = Guest::new(with_wasi(|wasi| {
            (wasi.stdin, wasi.stdout) = (null().unwrap(), null().unwrap());
            wasi.stderr = File::open(dir.path()).unwrap();
        }));
        for wait in [Wait::Read(0), Wait::Write(1), Wait::Read(2)] {
            assert_eq!(guest.poll(&[wait]), Ok(vec![(0, Errno(0))]));
        }
        assert_eq!(guest.descriptor(0).unwrap().0, Kind::Device);
    }

    #[test]
    fn a_poll_waits_for_a_pipe() {
        let (stdin, mut to_stdin) = io::pipe().unwrap();
        let mut guest = Guest::new(with_wasi(|wasi| {
            wasi.stdin = file(stdin);
        }));
        let waits = [Wait::Read(0), Wait::Time(20_000_000)];
        assert_eq!(guest.poll(&waits), Ok(vec![(1, Errno(0))]));
        to_stdin.write_all(b"a").unwrap();
        assert_eq!(guest.poll(&waits[..1]), Ok(vec![(0, Errno(0))]));
    }
}

#[test]
fn a_slash_at_the_end_asks_for_a_directory() {
    let (dir, mut guest) = guest();
    fs::write(dir.path().join("a"), "a").unwrap();
    fs::create_dir(dir.path().join("d")).unwrap();
    // macOS refuses them too, with errors of its own.
    let (to_none, to_dir) = if cfg!(target_os = "macos") {
        (ENOENT, EISDIR)
    } else {
        (ENOTDIR, ENOTDIR)
    };
    assert_eq!(guest.rename("a", "b/"), Err(to_none));
    assert_eq!(guest.rename("a", "d/"), Err(to_dir));
    assert_eq!(guest.link("a", "b/"), Err(ENOENT));
    assert_eq!(guest.link("a", "d/"), Err(EEXIST));
    assert_eq!(names(dir.path()), ["a", "d"]);
    assert_eq!(guest.rename("d", "e/"), Ok(()));
    assert_eq!(names(dir.path()), ["a", "e"]);
}

#[test]
fn a_rename_to_the_same_file_changes_nothing() {
    let (dir, mut guest) = guest();
    fs::create_dir(dir.path().join("d")).unwrap();
    fs::write(dir.path().join("d/a"), "a").unwrap();
    assert_eq!(guest.link("d/a", "d/b"), Ok(()));
    assert_eq!(guest.link("d/a", "a"), Ok(()));
    assert_eq!(guest.rename("d", "d"), Ok(()));
    assert_eq!(guest.rename("d/a", "d/a"), Ok(()));
    assert_eq!(guest.rename("d/a", "d/b"), Ok(()));
    assert_eq!(guest.rename("d/a", "a"), Ok(()));
    assert_eq!(names(dir.path()), ["a", "d"]);
    assert_eq!(names(&dir.path().join("d")), ["a", "b"]);
}

#[test]
fn a_rename_that_fails_keeps_the_directory_it_would_replace() {
    let (dir, mut guest) = guest();
    fs::create_dir_all(dir.path().join("d/e")).unwrap();
    assert_eq!(guest.rename("d", "d/e"), Err(EINVAL));
    assert_eq!(guest.rename("d", "d/e/f"), Err(EINVAL));
    assert_eq!(guest.rename("d", "d/f"), Err(EINVAL));
    // What is there does not change the error.
    fs::write(dir.path().join("d/e/x"), "").unwrap();
    fs::write(dir.path().join("d/f"), "").unwrap();
    assert_eq!(guest.rename("d", "d/e"), Err(EINVAL));
    // macOS looks first at the kind of what is there.
    let error = if cfg!(target_os = "macos") {
        ENOTDIR
    } else {
        EINVAL
    };
    assert_eq!(guest.rename("d", "d/f"), Err(error));
    assert_eq!(names(&dir.path().join("d")), ["e", "f"]);
}

/// What only Windows has. No other system says what the results are.
#[cfg(windows)]
mod windows {
    use std::os::windows::fs::{symlink_dir, symlink_file};
    use std::process::Command;

    use super::*;
    use crate::guest::{ENAMETOOLONG, ENOTSUP};

    /// The names of a drive, a share, a stream or a device.
    const OUTSIDE: [&str; 25] = [
        "..\\out\\a",
        "d\\..\\..\\out\\a",
        "d/..\\../out\\a",
        "\\a",
        "C:",
        "C:a",
        "C:\\a",
        "d/C:a",
        "\\\\server\\a",
        "\\\\?\\C:\\a",
        "\\??\\C:\\a",
        "\\\\.\\NUL",
        "a:b",
        "a::$DATA",
        "d::$INDEX_ALLOCATION",
        "NUL",
        "nul.txt",
        "nul .txt",
        "d/NUL",
        "d\\Con",
        "NUL/a",
        "COM1",
        "lpt9.a.b",
        "COM\u{b9}",
        "CONIN$",
    ];

    /// The names that the system does not take, or that it changes.
    const BAD: [&str; 9] = [
        "a.", "a ", "...", "d/a. .", "a?", "a*", "a\"", "a<b", "a\tb",
    ];

    #[test]
    fn no_name_of_windows_leaves_its_directory() {
        let (dir, mut guest) = inside_and_outside();
        for path in OUTSIDE {
            is_refused(&mut guest, path, ENOTCAPABLE);
        }
        for path in BAD {
            is_refused(&mut guest, path, EINVAL);
        }
        let (inside, outside) = (dir.path().join("in"), dir.path().join("out"));
        assert_eq!(fs::read(outside.join("a")).unwrap(), b"secret");
        assert_eq!(fs::read(inside.join("a")).unwrap(), b"a");
        assert_eq!(names(&outside), ["a"]);
        assert_eq!(names(&inside), ["a", "d"]);
        assert_eq!(names(&inside.join("d")), [""; 0]);
        // These are plain names.
        for name in [".a", "nulo", "com", "com10", "a b", "d\\console"] {
            assert!(guest.open(name, CREATE, 0).is_ok(), "{name}");
        }
        assert!(guest.open("d\\..\\A", 0, 0).is_ok());
    }

    #[test]
    fn a_link_of_windows_is_followed_only_inside() {
        let (dir, mut guest) = inside_and_outside();
        let (inside, outside) = (dir.path().join("in"), dir.path().join("out"));
        symlink_file("a", inside.join("good")).unwrap();
        symlink_file("..\\a", inside.join("d\\good")).unwrap();
        symlink_dir("d", inside.join("good_dir")).unwrap();
        symlink_file("..\\out\\a", inside.join("file")).unwrap();
        symlink_dir("..\\out", inside.join("dir")).unwrap();
        symlink_file(outside.join("a"), inside.join("whole")).unwrap();
        symlink_dir(&outside, inside.join("whole_dir")).unwrap();
        let mut command = Command::new("cmd");
        command.args(["/c", "mklink", "/J"]);
        let made = command.arg(inside.join("junction")).arg(&outside).output();
        assert!(made.unwrap().status.success());

        for path in ["good", "d/good", "good_dir/good"] {
            let fd = guest.open(path, 0, 0).unwrap();
            assert_eq!(guest.read(fd, &[9]), Ok("a".to_string()), "{path}");
        }
        assert_eq!(guest.stat("good", false).unwrap().kind, Kind::Link);
        assert_eq!(guest.stat("good", true).unwrap().kind, Kind::File);
        assert_eq!(guest.stat("junction", false).unwrap().kind, Kind::Link);
        if !is_wine("the kind of a link in a list") {
            let list = guest.open(".", DIRECTORY, 0).unwrap();
            let entries = guest.list(list, 4096).unwrap();
            for name in ["file", "dir", "junction"] {
                assert!(entries.contains(&(name.to_string(), Kind::Link)), "{name}");
            }
        }

        for path in ["file", "whole", "dir/a", "whole_dir/a", "junction/a"] {
            for how in [0, CREATE, TRUNCATE] {
                assert!(guest.open(path, how, 0).is_err(), "{path} {how}");
            }
            assert_eq!(guest.open(path, 0, 0), Err(ENOTCAPABLE), "{path}");
            assert_eq!(guest.stat(path, true), Err(ENOTCAPABLE), "{path}");
        }
        for dir in ["dir", "whole_dir", "junction"] {
            let path = format!("{dir}/a");
            assert_eq!(guest.open(dir, DIRECTORY, 0), Err(ENOTCAPABLE), "{dir}");
            assert_eq!(guest.unlink(&path), Err(ENOTCAPABLE), "{dir}");
            assert_eq!(guest.rename(&path, "b"), Err(ENOTCAPABLE), "{dir}");
            assert_eq!(guest.rename("a", &path), Err(ENOTCAPABLE), "{dir}");
            assert_eq!(guest.create_dir(&format!("{dir}/b")), Err(ENOTCAPABLE));
            assert_eq!(guest.remove_dir(dir), Err(ENOTDIR), "{dir}");
        }
        // The link goes, and not what it names.
        for link in ["file", "whole", "dir", "whole_dir", "junction"] {
            assert_eq!(guest.unlink(link), Ok(()), "{link}");
        }
        assert_eq!(fs::read(outside.join("a")).unwrap(), b"secret");
        assert_eq!(names(&outside), ["a"]);
    }

    #[test]
    fn a_path_can_be_long_and_not_ascii() {
        let dir = Temporary::new();
        let deep = dir
            .path()
            .join("ma\u{e7}\u{e3} \u{3bb}")
            .join("x".repeat(200));
        fs::create_dir_all(deep.join("y".repeat(200))).unwrap();
        assert!(deep.as_os_str().len() > 200);
        let mut guest = Guest::in_dir(&deep);
        let path = format!("{}/{}", "y".repeat(200), "z".repeat(200));
        let fd = guest.open(&path, CREATE, 0).unwrap();
        assert_eq!(guest.write(fd, &["abc"]), Ok(3));
        assert_eq!(guest.rename(&path, "\u{1f34e}"), Ok(()));
        assert_eq!(fs::read(deep.join("\u{1f34e}")).unwrap(), b"abc");
        // The directory itself, of more than 260 characters.
        let mut guest = Guest::in_dir(&deep.join("y".repeat(200)));
        assert!(guest.open("a", CREATE, 0).is_ok());
        let long = "z".repeat(300);
        assert_eq!(guest.open(&long, CREATE, 0), Err(ENAMETOOLONG));
    }

    #[test]
    fn a_rename_changes_the_case() {
        let (dir, mut guest) = guest();
        fs::create_dir(dir.path().join("docs")).unwrap();
        fs::write(dir.path().join("docs").join("a"), "a").unwrap();
        assert_eq!(guest.link("docs/a", "docs/b"), Ok(()));
        assert_eq!(guest.rename("docs/a", "docs/A"), Ok(()));
        assert_eq!(guest.rename("docs", "Docs"), Ok(()));
        if is_wine("the new case of a name") {
            return;
        }
        assert_eq!(names(dir.path()), ["Docs"]);
        assert_eq!(names(&dir.path().join("Docs")), ["A", "b"]);
    }

    #[test]
    fn a_pipe_always_waits() {
        let (stdin, _to_stdin) = io::pipe().unwrap();
        let mut guest = Guest::new(with_wasi(|wasi| wasi.stdin = file(stdin)));
        let nonblock = 4;
        assert_eq!(
            guest.call("fd_fdstat_set_flags", &[0, nonblock]),
            Err(ENOTSUP)
        );
        assert_eq!(guest.call("fd_fdstat_set_flags", &[0, 0]), Ok(()));
    }

    #[test]
    fn a_poll_does_not_wait_for_a_pipe() {
        let (stdin, _to_stdin) = io::pipe().unwrap();
        let null = File::options().write(true).open("NUL").unwrap();
        let mut guest = Guest::new(with_wasi(|wasi| {
            (wasi.stdin, wasi.stdout) = (file(stdin), null);
        }));
        let hour = Wait::Time(3_600_000_000_000);
        let events = guest.poll(&[Wait::Read(0), hour]);
        assert_eq!(events, Ok(vec![(0, ENOTSUP)]));
        assert_eq!(guest.poll(&[Wait::Write(1)]), Ok(vec![(0, Errno(0))]));
        assert_eq!(guest.descriptor(1).unwrap().0, Kind::Device);
    }
}
