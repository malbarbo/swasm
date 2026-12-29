/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The functions of WASI that take an open descriptor */

#include <dirent.h>
#include <sys/socket.h>

#include <map>

#include "wasi_test_fixture.h"

class WasiFdTest : public WasiTest
{
  protected:
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(WasiTest::SetUp());
        ASSERT_NO_FATAL_FAILURE(start_in_box());
    }

    /* What each function that takes a descriptor answers for `fd` */
    std::map<std::string, uint32_t> errors_of(uint32_t fd)
    {
        std::map<std::string, uint32_t> errors;
        std::string bytes;
        uint32_t count;
        uint64_t offset;
        __wasi_fdstat_t fdstat;
        __wasi_filestat_t filestat;

        errors["advise"] = fd_advise(fd, 0, 1, __WASI_ADVICE_NORMAL);
        errors["allocate"] = fd_allocate(fd, 0, 1);
        errors["datasync"] = call("fd_datasync", fd);
        errors["fdstat_get"] = fd_fdstat_get(fd, &fdstat);
        errors["fdstat_set_flags"] = fd_fdstat_set_flags(fd, 0);
        errors["fdstat_set_rights"] = fd_fdstat_set_rights(fd, 0, 0);
        errors["filestat_get"] = fd_filestat_get(fd, &filestat);
        errors["filestat_set_size"] = fd_filestat_set_size(fd, 0);
        errors["filestat_set_times"] =
            fd_filestat_set_times(fd, 0, 0, __WASI_FILESTAT_SET_ATIM_NOW);
        errors["pread"] = fd_pread(fd, { 1 }, 0, &bytes);
        errors["pwrite"] = fd_pwrite(fd, { "x" }, 0, &count);
        errors["read"] = fd_read(fd, { 1 }, &bytes);
        errors["readdir"] = fd_readdir(fd, 64, 0, &bytes);
        errors["seek"] = fd_seek(fd, 1, __WASI_WHENCE_SET, &offset);
        errors["sync"] = call("fd_sync", fd);
        errors["tell"] = fd_tell(fd, &offset);
        errors["write"] = fd_write(fd, { "x" }, &count);
        errors["renumber"] = fd_renumber(fd, fd);
        errors["renumber to"] = fd_renumber(BOX, fd);
        errors["close"] = fd_close(fd);
        return errors;
    }
};

TEST_F(WasiFdTest, WriteGathersAndReadScattersInOrder)
{
    uint32_t written = 0;
    uint64_t offset = 0;
    std::string bytes;
    uint32_t fd = open_file("file", READ_WRITE, __WASI_O_CREAT);

    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, { "one ", "", "two" }, &written));
    EXPECT_EQ(7u, written);
    EXPECT_EQ("one two", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS, fd_tell(fd, &offset));
    EXPECT_EQ(7u, offset);

    /* at the end of the file there is nothing to read */
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 4 }, &bytes));
    EXPECT_EQ("", bytes);

    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, 1, __WASI_WHENCE_SET, &offset));
    put_bytes(DATA, "________");
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 2, 1, 5 }, &bytes));
    EXPECT_EQ("ne two", bytes);
    EXPECT_EQ("__", get_bytes(DATA + 6, 2));
}

TEST_F(WasiFdTest, PositionedReadAndWriteKeepTheOffset)
{
    uint32_t written = 0;
    uint64_t offset = 0;
    std::string bytes;
    host_write("box/file", "0123456789");
    uint32_t fd = open_file("file");
    ASSERT_EQ(__WASI_ESUCCESS, fd_seek(fd, 3, __WASI_WHENCE_SET, &offset));

    EXPECT_EQ(__WASI_ESUCCESS, fd_pread(fd, { 1, 3 }, 5, &bytes));
    EXPECT_EQ("5678", bytes);
    EXPECT_EQ(__WASI_ESUCCESS, fd_pread(fd, { 4 }, 8, &bytes));
    EXPECT_EQ("89", bytes);
    EXPECT_EQ(__WASI_ESUCCESS, fd_pwrite(fd, { "ab", "c" }, 1, &written));
    EXPECT_EQ(3u, written);
    EXPECT_EQ("0abc456789", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS, fd_tell(fd, &offset));
    EXPECT_EQ(3u, offset);

    /* POSIX has no offset below zero */
    EXPECT_EQ(__WASI_EINVAL, fd_pread(fd, { 1 }, (uint64_t)-1, &bytes));
    EXPECT_EQ(__WASI_EINVAL, fd_pwrite(fd, { "x" }, (uint64_t)-1, &written));
    EXPECT_EQ("0abc456789", host_read("box/file"));
}

TEST_F(WasiFdTest, SeekMovesFromTheStartTheOffsetAndTheEnd)
{
    uint64_t offset = 0;
    std::string bytes;
    host_write("box/file", "0123456789");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, 4, __WASI_WHENCE_SET, &offset));
    EXPECT_EQ(4u, offset);
    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, -1, __WASI_WHENCE_CUR, &offset));
    EXPECT_EQ(3u, offset);
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 1 }, &bytes));
    EXPECT_EQ("3", bytes);
    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, -2, __WASI_WHENCE_END, &offset));
    EXPECT_EQ(8u, offset);
    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, 5, __WASI_WHENCE_END, &offset));
    EXPECT_EQ(15u, offset);

    EXPECT_EQ(__WASI_EINVAL, fd_seek(fd, -16, __WASI_WHENCE_CUR, &offset));
    EXPECT_EQ(__WASI_EINVAL, fd_seek(fd, 0, 3, &offset));
    EXPECT_EQ(__WASI_ESUCCESS, fd_tell(fd, &offset));
    EXPECT_EQ(15u, offset);
}

TEST_F(WasiFdTest, SeekByZeroNeedsOnlyTheRightToTell)
{
    uint64_t offset = 0;
    host_write("box/file", "0123456789");
    uint32_t fd =
        open_file("file", __WASI_RIGHT_FD_READ | __WASI_RIGHT_FD_TELL);

    EXPECT_EQ(__WASI_ESUCCESS, fd_seek(fd, 0, __WASI_WHENCE_CUR, &offset));
    EXPECT_EQ(0u, offset);
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_seek(fd, 1, __WASI_WHENCE_CUR, &offset));
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_seek(fd, 0, __WASI_WHENCE_SET, &offset));
}

TEST_F(WasiFdTest, SyncKeepsWhatWasWritten)
{
    uint32_t written = 0;
    uint32_t fd = open_file("file", READ_WRITE, __WASI_O_CREAT);

    ASSERT_EQ(__WASI_ESUCCESS, fd_write(fd, { "data" }, &written));
    EXPECT_EQ(__WASI_ESUCCESS, call("fd_datasync", fd));
    EXPECT_EQ(__WASI_ESUCCESS, call("fd_sync", fd));
    EXPECT_EQ("data", host_read("box/file"));
}

TEST_F(WasiFdTest, AdviseTakesTheSixAdvices)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    for (uint32_t advice : { __WASI_ADVICE_NORMAL, __WASI_ADVICE_SEQUENTIAL,
                             __WASI_ADVICE_RANDOM, __WASI_ADVICE_WILLNEED,
                             __WASI_ADVICE_DONTNEED, __WASI_ADVICE_NOREUSE })
        EXPECT_EQ(__WASI_ESUCCESS, fd_advise(fd, 0, 4, advice)) << advice;
    EXPECT_EQ(__WASI_EINVAL, fd_advise(fd, 0, 4, 6));
    EXPECT_EQ("data", host_read("box/file"));

    EXPECT_NE(__WASI_ESUCCESS, fd_advise(BOX, 0, 4, __WASI_ADVICE_WILLNEED));
}

TEST_F(WasiFdTest, AllocateGrowsAFileAndNeverShrinksIt)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_allocate(fd, 2, 8));
    EXPECT_EQ(std::string("data\0\0\0\0\0\0", 10), host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS, fd_allocate(fd, 0, 1));
    EXPECT_EQ(10, host_stat("box/file").st_size);
    /* as posix_fallocate does */
    EXPECT_EQ(__WASI_EINVAL, fd_allocate(fd, 0, 0));
}

TEST_F(WasiFdTest, SetSizeCutsAndExtendsWithZeros)
{
    host_write("box/file", "0123456789");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_set_size(fd, 3));
    EXPECT_EQ("012", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_set_size(fd, 5));
    EXPECT_EQ(std::string("012\0\0", 5), host_read("box/file"));
    EXPECT_EQ(__WASI_EINVAL, fd_filestat_set_size(fd, (uint64_t)-1));
    EXPECT_EQ(5, host_stat("box/file").st_size);
}

TEST_F(WasiFdTest, FilestatIsTheOneOfTheHost)
{
    __wasi_filestat_t stat;
    host_write("box/file", "data");
    ASSERT_EQ(0, link(host("box/file").c_str(), host("box/other").c_str()));
    /* times that differ, so that none can take the place of another */
    struct timespec times[2] = { { 1000, 11 }, { 2000, 22 } };
    ASSERT_EQ(0, utimensat(AT_FDCWD, host("box/file").c_str(), times, 0));
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_get(fd, &stat));
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, stat.st_filetype);
    EXPECT_EQ(4u, stat.st_size);
    EXPECT_EQ(2u, stat.st_nlink);
    EXPECT_EQ(UINT64_C(1000000000011), stat.st_atim);
    EXPECT_EQ(UINT64_C(2000000000022), stat.st_mtim);
    expect_same_stat(host_stat("box/file"), stat);

    EXPECT_EQ(__WASI_ESUCCESS, fd_filestat_get(BOX, &stat));
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, stat.st_filetype);
    expect_same_stat(host_stat("box"), stat);
}

TEST_F(WasiFdTest, SetTimesChangesOnlyTheTimesOfItsFlags)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(
                  fd, UINT64_C(5000000007), UINT64_C(6000000008),
                  __WASI_FILESTAT_SET_ATIM | __WASI_FILESTAT_SET_MTIM));
    EXPECT_EQ(UINT64_C(5000000007), nanoseconds(host_stat("box/file").st_atim));
    EXPECT_EQ(UINT64_C(6000000008), nanoseconds(host_stat("box/file").st_mtim));

    EXPECT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(fd, 1, 2, __WASI_FILESTAT_SET_ATIM));
    EXPECT_EQ(1u, nanoseconds(host_stat("box/file").st_atim));
    EXPECT_EQ(UINT64_C(6000000008), nanoseconds(host_stat("box/file").st_mtim));

    EXPECT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(fd, 3, 4, __WASI_FILESTAT_SET_MTIM));
    EXPECT_EQ(1u, nanoseconds(host_stat("box/file").st_atim));
    EXPECT_EQ(4u, nanoseconds(host_stat("box/file").st_mtim));
}

TEST_F(WasiFdTest, SetTimesToNowTakesTheClockOfTheHost)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");
    ASSERT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(fd, 1, 2,
                                    __WASI_FILESTAT_SET_ATIM
                                        | __WASI_FILESTAT_SET_MTIM));

    /* a time stamp of the kernel may be one tick behind the clock */
    uint64_t before = host_clock(CLOCK_REALTIME) - 100000000;
    EXPECT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(fd, 9, 9, __WASI_FILESTAT_SET_MTIM_NOW));
    uint64_t mtim = nanoseconds(host_stat("box/file").st_mtim);
    EXPECT_LE(before, mtim);
    EXPECT_GE(host_clock(CLOCK_REALTIME), mtim);
    EXPECT_EQ(1u, nanoseconds(host_stat("box/file").st_atim));

    EXPECT_EQ(__WASI_ESUCCESS,
              fd_filestat_set_times(fd, 9, 9, __WASI_FILESTAT_SET_ATIM_NOW));
    EXPECT_LE(before, nanoseconds(host_stat("box/file").st_atim));
    EXPECT_EQ(mtim, nanoseconds(host_stat("box/file").st_mtim));
}

TEST_F(WasiFdTest, SetTimesRefusesATimeThatIsGivenAndNow)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");
    uint64_t mtim = nanoseconds(host_stat("box/file").st_mtim);

    for (uint32_t flags :
         { __WASI_FILESTAT_SET_ATIM | __WASI_FILESTAT_SET_ATIM_NOW,
           __WASI_FILESTAT_SET_MTIM | __WASI_FILESTAT_SET_MTIM_NOW, 0x10 }) {
        EXPECT_EQ(__WASI_EINVAL, fd_filestat_set_times(fd, 1, 2, flags))
            << flags;
        EXPECT_EQ(__WASI_EINVAL,
                  path_filestat_set_times(BOX, 0, "file", 1, 2, flags))
            << flags;
    }
    EXPECT_EQ(mtim, nanoseconds(host_stat("box/file").st_mtim));
}

TEST_F(WasiFdTest, FdstatHasTheTypeTheFlagsAndTheRights)
{
    __wasi_fdstat_t stat;
    host_write("box/file", "data");
    uint32_t fd = open_file("file", READ_RIGHTS, 0,
                            __WASI_FDFLAG_APPEND | __WASI_FDFLAG_NONBLOCK);

    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, stat.fs_filetype);
    EXPECT_EQ(__WASI_FDFLAG_APPEND | __WASI_FDFLAG_NONBLOCK, stat.fs_flags);
    EXPECT_EQ(READ_RIGHTS, stat.fs_rights_base);
    EXPECT_EQ(0u, stat.fs_rights_inheriting);

    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(BOX, &stat));
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, stat.fs_filetype);
    EXPECT_EQ(0, stat.fs_flags);
    EXPECT_EQ(DIR_RIGHTS, stat.fs_rights_base & DIR_RIGHTS);
    EXPECT_EQ(READ_WRITE, stat.fs_rights_inheriting & READ_WRITE);
}

TEST_F(WasiFdTest, SetFlagsMakesTheNextWriteAppend)
{
    uint32_t written = 0;
    uint64_t offset = 0;
    __wasi_fdstat_t stat;
    host_write("box/file", "0123");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_set_flags(fd, __WASI_FDFLAG_APPEND));
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FDFLAG_APPEND, stat.fs_flags);
    ASSERT_EQ(__WASI_ESUCCESS, fd_seek(fd, 0, __WASI_WHENCE_SET, &offset));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, { "ab" }, &written));
    EXPECT_EQ("0123ab", host_read("box/file"));

    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_set_flags(fd, __WASI_FDFLAG_NONBLOCK));
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FDFLAG_NONBLOCK, stat.fs_flags);
    ASSERT_EQ(__WASI_ESUCCESS, fd_seek(fd, 0, __WASI_WHENCE_SET, &offset));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, { "cd" }, &written));
    EXPECT_EQ("cd23ab", host_read("box/file"));
}

TEST_F(WasiFdTest, RightsCanOnlyBeDropped)
{
    uint32_t written = 0;
    std::string bytes;
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS,
              fd_fdstat_set_rights(
                  fd, __WASI_RIGHT_FD_READ | __WASI_RIGHT_FD_SEEK, 0));
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_write(fd, { "x" }, &written));
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 4 }, &bytes));
    EXPECT_EQ("data", bytes);
    EXPECT_EQ(__WASI_ENOTCAPABLE,
              fd_fdstat_set_rights(
                  fd, __WASI_RIGHT_FD_READ | __WASI_RIGHT_FD_WRITE, 0));
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_fdstat_set_rights(fd, __WASI_RIGHT_FD_READ,
                                                       __WASI_RIGHT_FD_READ));
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_write(fd, { "x" }, &written));
    EXPECT_EQ("data", host_read("box/file"));
}

TEST_F(WasiFdTest, EachFunctionNeedsItsRight)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");
    ASSERT_EQ(__WASI_ESUCCESS, fd_fdstat_set_rights(fd, 0, 0));

    std::map<std::string, uint32_t> expected;
    for (const char *name :
         { "advise", "allocate", "datasync", "fdstat_set_flags", "filestat_get",
           "filestat_set_size", "filestat_set_times", "pread", "pwrite", "read",
           "readdir", "seek", "sync", "tell", "write" })
        expected[name] = __WASI_ENOTCAPABLE;
    for (const char *name : { "fdstat_get", "fdstat_set_rights", "renumber",
                              "renumber to", "close" })
        expected[name] = __WASI_ESUCCESS;
    EXPECT_EQ(expected, errors_of(fd));
    EXPECT_EQ("data", host_read("box/file"));
}

TEST_F(WasiFdTest, EachFunctionRefusesADescriptorThatIsNotOpen)
{
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_close(fd));
    for (uint32_t bad : { fd, UINT32_C(1000), UINT32_MAX })
        for (const auto &error : errors_of(bad))
            EXPECT_EQ(__WASI_EBADF, error.second)
                << error.first << " of " << bad;
}

TEST_F(WasiFdTest, RenumberMovesAFileOverAnother)
{
    uint32_t written = 0;
    std::string bytes;
    host_write("box/from", "from");
    host_write("box/to", "to");
    uint32_t from = open_file("from"), to = open_file("to");

    EXPECT_EQ(__WASI_ESUCCESS, fd_renumber(from, to));
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(to, { 8 }, &bytes));
    EXPECT_EQ("from", bytes);
    EXPECT_EQ(__WASI_EBADF, fd_read(from, { 8 }, &bytes));

    EXPECT_EQ(__WASI_ESUCCESS, fd_renumber(to, to));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(to, { "!" }, &written));
    EXPECT_EQ("from!", host_read("box/from"));
    EXPECT_EQ("to", host_read("box/to"));
}

TEST_F(WasiFdTest, RenumberAndCloseMoveThePreopen)
{
    std::string name;
    host_mkdir("box/dir");
    uint32_t dir = open_dir("dir");

    EXPECT_EQ(__WASI_EBADF, preopen_name(dir, &name));
    EXPECT_EQ(__WASI_ESUCCESS, fd_renumber(BOX, dir));
    EXPECT_EQ(__WASI_EBADF, preopen_name(BOX, &name));
    EXPECT_EQ(__WASI_ESUCCESS, preopen_name(dir, &name));
    EXPECT_EQ(box, name);

    EXPECT_EQ(__WASI_ESUCCESS, fd_close(dir));
    EXPECT_EQ(__WASI_EBADF, preopen_name(dir, &name));
}

TEST_F(WasiFdTest, ReaddirGivesEveryEntryOfTheDirectory)
{
    std::map<std::string, __wasi_dirent_t> entries;
    std::string bytes;
    host_mkdir("box/dir");
    host_mkdir("box/dir/sub");
    host_write("box/dir/file", "data");
    host_symlink("file", "box/dir/link");
    uint32_t dir = open_dir("dir");

    ASSERT_EQ(__WASI_ESUCCESS, fd_readdir(dir, 4096, 0, &bytes));
    ASSERT_GT(4096u, bytes.size());
    for (size_t offset = 0; offset < bytes.size();) {
        __wasi_dirent_t entry;
        ASSERT_LE(offset + sizeof(entry), bytes.size());
        memcpy(&entry, bytes.data() + offset, sizeof(entry));
        offset += sizeof(entry);
        ASSERT_LE(offset + entry.d_namlen, bytes.size());
        entries[bytes.substr(offset, entry.d_namlen)] = entry;
        offset += entry.d_namlen;
    }

    ASSERT_EQ(5u, entries.size());
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, entries["."].d_type);
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, entries[".."].d_type);
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, entries["sub"].d_type);
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, entries["file"].d_type);
    EXPECT_EQ(__WASI_FILETYPE_SYMBOLIC_LINK, entries["link"].d_type);
    for (const char *name : { "sub", "file", "link" })
        EXPECT_EQ(host_stat(std::string("box/dir/") + name).st_ino,
                  entries[name].d_ino)
            << name;
}

TEST_F(WasiFdTest, ReaddirGoesOnFromACookie)
{
    std::map<std::string, int> names;
    std::string bytes;
    host_mkdir("box/dir");
    for (char name = 'a'; name <= 'j'; name++)
        host_write(std::string("box/dir/") + name, "");
    uint32_t dir = open_dir("dir");

    /* a buffer with room for one entry and a part of the next: what is cut
       comes again from the cookie of the last whole entry */
    uint64_t cookie = 0, second = 0;
    for (int i = 0; i < 12; i++) {
        __wasi_dirent_t entry;
        ASSERT_EQ(__WASI_ESUCCESS, fd_readdir(dir, 30, cookie, &bytes));
        ASSERT_LE(sizeof(entry), bytes.size());
        memcpy(&entry, bytes.data(), sizeof(entry));
        ASSERT_LE(sizeof(entry) + entry.d_namlen, bytes.size());
        names[bytes.substr(sizeof(entry), entry.d_namlen)]++;
        cookie = entry.d_next;
        if (i == 0)
            second = cookie;
    }
    EXPECT_EQ(12u, names.size());
    EXPECT_EQ(__WASI_ESUCCESS, fd_readdir(dir, 30, cookie, &bytes));
    EXPECT_EQ("", bytes);

    /* back to the start, then to the middle */
    std::string all, rest;
    ASSERT_EQ(__WASI_ESUCCESS, fd_readdir(dir, 4096, 0, &all));
    ASSERT_EQ(__WASI_ESUCCESS, fd_readdir(dir, 4096, second, &rest));
    ASSERT_GT(all.size(), rest.size());
    EXPECT_EQ(all.substr(all.size() - rest.size()), rest);
    EXPECT_EQ(sizeof(__wasi_dirent_t)
                  + ((const __wasi_dirent_t *)all.data())->d_namlen,
              all.size() - rest.size());
}

TEST_F(WasiFdTest, ReadAndWriteOfNoBufferDoNothing)
{
    uint32_t written = 1;
    std::string bytes = "x";
    host_write("box/file", "data");
    uint32_t fd = open_file("file");

    EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, {}, &bytes));
    EXPECT_EQ("", bytes);
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, {}, &written));
    EXPECT_EQ(0u, written);
    EXPECT_EQ("data", host_read("box/file"));
}

/* Where a structure of the arguments starts in the memory but ends past it,
   no function reads or writes it */
TEST_F(WasiFdTest, AStructureThatCrossesTheEndOfTheMemoryTraps)
{
    const uint32_t end = MEMORY_SIZE - 3;
    uint64_t offset = 0;
    host_write("box/file", "data");
    uint32_t fd = open_file("file");
    put<uint32_t>(IOVS, MEMORY_SIZE - 1);
    put<uint32_t>(IOVS + 8, DATA);
    put<uint32_t>(IOVS + 12, 1);
    const uint32_t good = IOVS + 8, bad = IOVS;
    const uint64_t zero = 0;

    /* the length of a buffer */
    put<uint32_t>(IOVS + 4, 2);

    expect_out_of_bounds("read count", call("fd_read", fd, good, 1u, end));
    expect_out_of_bounds("read iovs", call("fd_read", fd, end, 1u, OUT));
    expect_out_of_bounds("read buffer", call("fd_read", fd, bad, 1u, OUT));
    expect_out_of_bounds("pread count",
                         call("fd_pread", fd, good, 1u, zero, end));
    expect_out_of_bounds("pread iovs",
                         call("fd_pread", fd, end, 1u, zero, OUT));
    expect_out_of_bounds("pread buffer",
                         call("fd_pread", fd, bad, 1u, zero, OUT));
    expect_out_of_bounds("write count", call("fd_write", fd, good, 1u, end));
    expect_out_of_bounds("write iovs", call("fd_write", fd, end, 1u, OUT));
    expect_out_of_bounds("write buffer", call("fd_write", fd, bad, 1u, OUT));
    expect_out_of_bounds("pwrite count",
                         call("fd_pwrite", fd, good, 1u, zero, end));
    expect_out_of_bounds("pwrite iovs",
                         call("fd_pwrite", fd, end, 1u, zero, OUT));
    expect_out_of_bounds("pwrite buffer",
                         call("fd_pwrite", fd, bad, 1u, zero, OUT));
    expect_out_of_bounds("seek", call("fd_seek", fd, zero, 0u, end));
    expect_out_of_bounds("tell", call("fd_tell", fd, end));
    expect_out_of_bounds("fdstat", call("fd_fdstat_get", fd, end));
    expect_out_of_bounds("filestat", call("fd_filestat_get", fd, end));
    expect_out_of_bounds("prestat", call("fd_prestat_get", BOX, end));
    expect_out_of_bounds("readdir",
                         call("fd_readdir", BOX, DATA, 64u, zero, end));
    put_bytes(PATH, "file");
    expect_out_of_bounds("path_open", call("path_open", BOX, 0u, PATH, 4u, 0u,
                                           READ_RIGHTS, zero, 0u, end));
    expect_out_of_bounds("path_filestat",
                         call("path_filestat_get", BOX, 0u, PATH, 4u, end));
    expect_out_of_bounds("readlink",
                         call("path_readlink", BOX, PATH, 4u, DATA, 64u, end));

    /* and nothing was read or written before */
    EXPECT_EQ(__WASI_ESUCCESS, fd_tell(fd, &offset));
    EXPECT_EQ(0u, offset);
    EXPECT_EQ("data", host_read("box/file"));
}
