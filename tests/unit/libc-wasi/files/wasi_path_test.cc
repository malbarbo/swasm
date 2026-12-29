/*
 * Copyright (C) 2026 Intel Corporation.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The functions of WASI that take a path, and how a path is resolved: no
   path leaves the directory of the module */

#include <dirent.h>

#include "wasi_test_fixture.h"

static const uint32_t FOLLOW = __WASI_LOOKUP_SYMLINK_FOLLOW;

class WasiPathTest : public WasiTest
{
  protected:
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(WasiTest::SetUp());
        ASSERT_NO_FATAL_FAILURE(start_in_box());
    }

    /* How many descriptors the process has open, the one that reads them
       among them */
    static int open_descriptors()
    {
        DIR *dir = opendir("/proc/self/fd");
        int count = 0;

        EXPECT_NE(nullptr, dir);
        if (!dir)
            return -1;
        while (readdir(dir))
            count++;
        closedir(dir);
        return count;
    }

    /* The error of opening a path to read it */
    uint32_t open_error(const std::string &path, uint32_t lookup = FOLLOW)
    {
        uint32_t fd = 0;
        uint32_t err = path_open(BOX, lookup, path, 0, READ_RIGHTS, 0, 0, &fd);
        if (err == __WASI_ESUCCESS)
            EXPECT_EQ(__WASI_ESUCCESS, fd_close(fd));
        return err;
    }

    /* The contents of a file through its path, or the error of opening it */
    std::string contents(const std::string &path, uint32_t lookup = FOLLOW)
    {
        uint32_t fd = 0;
        std::string bytes;
        uint32_t err = path_open(BOX, lookup, path, 0, READ_RIGHTS, 0, 0, &fd);
        if (err != __WASI_ESUCCESS)
            return "error " + std::to_string(err);
        EXPECT_EQ(__WASI_ESUCCESS, fd_read(fd, { 256 }, &bytes));
        EXPECT_EQ(__WASI_ESUCCESS, fd_close(fd));
        return bytes;
    }
};

TEST_F(WasiPathTest, OpenCreatesTruncatesAndExcludes)
{
    uint32_t fd = 0;

    EXPECT_EQ(__WASI_ENOENT,
              path_open(BOX, 0, "file", 0, READ_WRITE, 0, 0, &fd));
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "file", __WASI_O_CREAT, READ_WRITE, 0, 0, &fd));
    EXPECT_EQ("", host_read("box/file"));

    host_write("box/file", "data");
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "file", __WASI_O_CREAT, READ_WRITE, 0, 0, &fd));
    EXPECT_EQ("data", host_read("box/file"));
    EXPECT_EQ(__WASI_EEXIST,
              path_open(BOX, 0, "file", __WASI_O_CREAT | __WASI_O_EXCL,
                        READ_WRITE, 0, 0, &fd));
    EXPECT_EQ("data", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "file", __WASI_O_TRUNC, READ_WRITE, 0, 0, &fd));
    EXPECT_EQ("", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "new", __WASI_O_CREAT | __WASI_O_EXCL,
                        READ_WRITE, 0, 0, &fd));
    EXPECT_TRUE(host_exists("box/new"));
}

TEST_F(WasiPathTest, OpenGivesTheAccessOfTheRights)
{
    uint32_t written = 0;
    std::string bytes;
    host_write("box/file", "data");

    uint32_t reader = open_file("file", READ_RIGHTS);
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_write(reader, { "x" }, &written));
    EXPECT_EQ(__WASI_ESUCCESS, fd_read(reader, { 4 }, &bytes));
    EXPECT_EQ("data", bytes);

    uint32_t writer = open_file("file", WRITE_RIGHTS);
    EXPECT_EQ(__WASI_ENOTCAPABLE, fd_read(writer, { 4 }, &bytes));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(writer, { "D" }, &written));
    EXPECT_EQ("Data", host_read("box/file"));
}

TEST_F(WasiPathTest, OpenTakesTheFlagsOfTheDescriptor)
{
    uint32_t written = 0, fd = 0;
    __wasi_fdstat_t stat;
    host_write("box/file", "0123");

    fd = open_file("file", WRITE_RIGHTS, 0, __WASI_FDFLAG_APPEND);
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, { "ab" }, &written));
    EXPECT_EQ("0123ab", host_read("box/file"));

    fd = open_file("file", WRITE_RIGHTS, 0, __WASI_FDFLAG_SYNC);
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FDFLAG_SYNC | __WASI_FDFLAG_DSYNC, stat.fs_flags);
    fd = open_file("file", WRITE_RIGHTS, 0, __WASI_FDFLAG_DSYNC);
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FDFLAG_DSYNC, stat.fs_flags);
}

#if defined(__linux__)
/* Linux takes them only when it opens the file */
TEST_F(WasiPathTest, ASyncFlagThatTheFileDoesNotHaveIsRefused)
{
    const struct {
        uint32_t opened, asked, err, flags;
    } cases[] = {
        { 0, __WASI_FDFLAG_DSYNC, __WASI_EINVAL, 0 },
        { 0, __WASI_FDFLAG_SYNC, __WASI_EINVAL, 0 },
        { 0, __WASI_FDFLAG_APPEND | __WASI_FDFLAG_SYNC, __WASI_EINVAL, 0 },
        { __WASI_FDFLAG_DSYNC, __WASI_FDFLAG_SYNC, __WASI_EINVAL,
          __WASI_FDFLAG_DSYNC },
        /* what the file has may be asked again or left out, and stays */
        { __WASI_FDFLAG_DSYNC, __WASI_FDFLAG_DSYNC | __WASI_FDFLAG_APPEND,
          __WASI_ESUCCESS, __WASI_FDFLAG_DSYNC | __WASI_FDFLAG_APPEND },
        { __WASI_FDFLAG_SYNC, __WASI_FDFLAG_SYNC, __WASI_ESUCCESS,
          __WASI_FDFLAG_SYNC | __WASI_FDFLAG_DSYNC },
        { __WASI_FDFLAG_DSYNC, 0, __WASI_ESUCCESS, __WASI_FDFLAG_DSYNC },
    };
    host_write("box/file", "data");

    for (const auto &c : cases) {
        __wasi_fdstat_t stat;
        uint32_t fd = open_file("file", WRITE_RIGHTS, 0, c.opened);
        EXPECT_EQ(c.err, fd_fdstat_set_flags(fd, c.asked))
            << c.opened << " " << c.asked;
        EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
        EXPECT_EQ(c.flags, stat.fs_flags) << c.opened << " " << c.asked;
    }
}
#endif

TEST_F(WasiPathTest, OpenNeedsTheRightsOfTheDirectory)
{
    uint32_t fd = 0;
    host_mkdir("box/dir");
    host_write("box/dir/file", "data");

    /* its files can only be read */
    uint32_t dir = 0;
    ASSERT_EQ(__WASI_ESUCCESS, path_open(BOX, 0, "dir", __WASI_O_DIRECTORY,
                                         DIR_RIGHTS, READ_RIGHTS, 0, &dir));
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(dir, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_ENOTCAPABLE,
              path_open(dir, 0, "file", 0, READ_WRITE, 0, 0, &fd));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_open(dir, 0, "file", 0, READ_RIGHTS, 0,
                                            __WASI_FDFLAG_SYNC, &fd));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_open(dir, 0, "file", 0, READ_RIGHTS, 0,
                                            __WASI_FDFLAG_DSYNC, &fd));
    /* DIR_RIGHTS has the right to create, not the one to truncate */
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(dir, 0, "new", __WASI_O_CREAT, READ_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_open(dir, 0, "file", __WASI_O_TRUNC,
                                            READ_RIGHTS, 0, 0, &fd));
    ASSERT_EQ(__WASI_ESUCCESS,
              fd_fdstat_set_rights(dir, __WASI_RIGHT_PATH_OPEN, READ_RIGHTS));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_open(dir, 0, "other", __WASI_O_CREAT,
                                            READ_RIGHTS, 0, 0, &fd));
    EXPECT_FALSE(host_exists("box/dir/other"));
    EXPECT_EQ("data", host_read("box/dir/file"));
}

/* Linux has no O_RSYNC, and the module has to know that it got none */
TEST_F(WasiPathTest, AFlagThatTheHostDoesNotHaveIsRefused)
{
    uint32_t fd = 0;
    host_write("box/file", "data");
    host_mkdir("box/dir");
    host_write("box/dir/file", "data");
    uint32_t dir = 0;
    ASSERT_EQ(__WASI_ESUCCESS, path_open(BOX, 0, "dir", __WASI_O_DIRECTORY,
                                         DIR_RIGHTS, READ_RIGHTS, 0, &dir));

    EXPECT_EQ(__WASI_ENOTCAPABLE, path_open(dir, 0, "file", 0, READ_RIGHTS, 0,
                                            __WASI_FDFLAG_RSYNC, &fd));
#if defined(__linux__)
    EXPECT_EQ(__WASI_ENOTSUP, path_open(BOX, 0, "file", 0, READ_RIGHTS, 0,
                                        __WASI_FDFLAG_RSYNC, &fd));
    fd = open_file("file");
    EXPECT_EQ(__WASI_ENOTSUP, fd_fdstat_set_flags(fd, __WASI_FDFLAG_RSYNC));
#endif
}

TEST_F(WasiPathTest, OpenAFifoToWriteNeedsAReader)
{
    uint32_t fd = 0, written = 0;
    ASSERT_EQ(0, mkfifo(host("box/fifo").c_str(), 0666));

    EXPECT_EQ(__WASI_ENXIO, path_open(BOX, 0, "fifo", 0, __WASI_RIGHT_FD_WRITE,
                                      0, __WASI_FDFLAG_NONBLOCK, &fd));
    int reader = open(host("box/fifo").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(reader, 0);
    EXPECT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "fifo", 0, __WASI_RIGHT_FD_WRITE, 0,
                        __WASI_FDFLAG_NONBLOCK, &fd));
    EXPECT_EQ(__WASI_ESUCCESS, fd_write(fd, { "data" }, &written));
    char buf[8];
    EXPECT_EQ(4, read(reader, buf, sizeof(buf)));
    EXPECT_EQ(0, close(reader));
}

TEST_F(WasiPathTest, EachFunctionNeedsItsRightOfTheDirectory)
{
    __wasi_filestat_t stat;
    std::string target;
    uint32_t fd = 0;
    host_mkdir("box/dir");
    host_mkdir("box/dir/sub");
    host_write("box/dir/file", "data");
    uint32_t dir = open_dir("dir", __WASI_RIGHT_FD_READDIR);

    EXPECT_EQ(__WASI_ENOTCAPABLE,
              path_open(dir, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_create_directory(dir, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_filestat_get(dir, 0, "file", &stat));
    EXPECT_EQ(__WASI_ENOTCAPABLE,
              path_filestat_set_times(dir, 0, "file", 1, 1,
                                      __WASI_FILESTAT_SET_MTIM));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_link(dir, 0, "file", BOX, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_link(BOX, 0, "dir/file", dir, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_readlink(dir, "file", 8, &target));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_remove_directory(dir, "sub"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_rename(dir, "file", BOX, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_rename(BOX, "dir/file", dir, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_symlink("file", dir, "new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_unlink_file(dir, "file"));
    EXPECT_TRUE(host_exists("box/dir/file"));
    EXPECT_TRUE(host_exists("box/dir/sub"));
    EXPECT_FALSE(host_exists("box/dir/new"));
    EXPECT_FALSE(host_exists("box/new"));
}

TEST_F(WasiPathTest, OpenADirectoryOnlyAsADirectory)
{
    uint32_t fd = 0;
    __wasi_fdstat_t stat;
    host_mkdir("box/dir");
    host_write("box/file", "data");

    EXPECT_EQ(__WASI_ENOTDIR, path_open(BOX, 0, "file", __WASI_O_DIRECTORY,
                                        DIR_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_ENOENT, path_open(BOX, 0, "none", __WASI_O_DIRECTORY,
                                       DIR_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_EISDIR,
              path_open(BOX, 0, "dir", 0, WRITE_RIGHTS, 0, 0, &fd));

    /* a directory has none of the rights of a file */
    ASSERT_EQ(__WASI_ESUCCESS,
              path_open(BOX, 0, "dir", __WASI_O_DIRECTORY,
                        DIR_RIGHTS | __WASI_RIGHT_FD_READ, 0, 0, &fd));
    EXPECT_EQ(__WASI_ESUCCESS, fd_fdstat_get(fd, &stat));
    EXPECT_EQ(__WASI_FILETYPE_DIRECTORY, stat.fs_filetype);
    EXPECT_EQ(DIR_RIGHTS, stat.fs_rights_base);
}

TEST_F(WasiPathTest, CreateAndRemoveDirectories)
{
    EXPECT_EQ(__WASI_ESUCCESS, path_create_directory(BOX, "dir"));
    EXPECT_EQ(__WASI_ESUCCESS, path_create_directory(BOX, "dir/sub/"));
    EXPECT_TRUE(S_ISDIR(host_stat("box/dir/sub").st_mode));
    EXPECT_EQ(__WASI_EEXIST, path_create_directory(BOX, "dir"));
    EXPECT_EQ(__WASI_ENOENT, path_create_directory(BOX, "none/sub"));

    host_write("box/file", "");
    EXPECT_EQ(__WASI_ENOTEMPTY, path_remove_directory(BOX, "dir"));
    EXPECT_EQ(__WASI_ENOTDIR, path_remove_directory(BOX, "file"));
    EXPECT_EQ(__WASI_ENOENT, path_remove_directory(BOX, "none"));
    EXPECT_EQ(__WASI_ESUCCESS, path_remove_directory(BOX, "dir/sub"));
    EXPECT_EQ(__WASI_ESUCCESS, path_remove_directory(BOX, "dir"));
    EXPECT_FALSE(host_exists("box/dir"));
}

TEST_F(WasiPathTest, UnlinkRemovesAFileOrALinkAndNotItsTarget)
{
    host_mkdir("box/dir");
    host_write("box/file", "data");
    host_symlink("file", "box/link");

    EXPECT_EQ(__WASI_ESUCCESS, path_unlink_file(BOX, "link"));
    EXPECT_FALSE(host_exists("box/link"));
    EXPECT_EQ("data", host_read("box/file"));
    EXPECT_EQ(__WASI_ESUCCESS, path_unlink_file(BOX, "file"));
    EXPECT_FALSE(host_exists("box/file"));
    EXPECT_EQ(__WASI_ENOENT, path_unlink_file(BOX, "file"));
    EXPECT_EQ(__WASI_EISDIR, path_unlink_file(BOX, "dir"));
    EXPECT_TRUE(host_exists("box/dir"));
}

TEST_F(WasiPathTest, RenameMovesAndReplaces)
{
    host_mkdir("box/dir");
    host_mkdir("box/full");
    host_write("box/full/file", "");
    host_write("box/a", "a");
    host_write("box/b", "b");
    uint32_t dir = open_dir("dir", __WASI_RIGHT_PATH_RENAME_SOURCE
                                       | __WASI_RIGHT_PATH_RENAME_TARGET);

    EXPECT_EQ(__WASI_ESUCCESS, path_rename(BOX, "a", BOX, "b"));
    EXPECT_FALSE(host_exists("box/a"));
    EXPECT_EQ("a", host_read("box/b"));
    EXPECT_EQ(__WASI_ESUCCESS, path_rename(BOX, "b", dir, "c"));
    EXPECT_FALSE(host_exists("box/b"));
    EXPECT_EQ("a", host_read("box/dir/c"));
    EXPECT_EQ(__WASI_ESUCCESS, path_rename(BOX, "dir", BOX, "moved"));
    EXPECT_EQ("a", host_read("box/moved/c"));

    EXPECT_EQ(__WASI_ENOENT, path_rename(BOX, "none", BOX, "b"));
    EXPECT_EQ(__WASI_ENOENT, path_rename(BOX, "moved/c", BOX, "none/c"));
    EXPECT_EQ(__WASI_ENOTEMPTY, path_rename(BOX, "moved", BOX, "full"));
    EXPECT_EQ("a", host_read("box/moved/c"));
}

TEST_F(WasiPathTest, LinkGivesAFileASecondName)
{
    host_mkdir("box/dir");
    host_write("box/file", "data");
    host_symlink("file", "box/link");

    EXPECT_EQ(__WASI_ESUCCESS, path_link(BOX, 0, "file", BOX, "dir/second"));
    EXPECT_EQ(host_stat("box/file").st_ino, host_stat("box/dir/second").st_ino);
    EXPECT_EQ(2u, host_stat("box/file").st_nlink);

    /* of a symbolic link, the link itself or its target */
    EXPECT_EQ(__WASI_ESUCCESS, path_link(BOX, 0, "link", BOX, "same_link"));
    EXPECT_EQ(host_stat("box/link").st_ino, host_stat("box/same_link").st_ino);
    EXPECT_EQ(__WASI_ESUCCESS, path_link(BOX, FOLLOW, "link", BOX, "third"));
    EXPECT_EQ(host_stat("box/file").st_ino, host_stat("box/third").st_ino);

    EXPECT_EQ(__WASI_EEXIST, path_link(BOX, 0, "file", BOX, "third"));
    EXPECT_EQ(__WASI_ENOENT, path_link(BOX, 0, "none", BOX, "fourth"));
    EXPECT_EQ(__WASI_ENOENT, path_link(BOX, 0, "file", BOX, "none/fourth"));
    EXPECT_EQ(3u, host_stat("box/file").st_nlink);
}

TEST_F(WasiPathTest, SymlinkKeepsItsTargetAsItWasGiven)
{
    std::string target;
    char buf[64] = { 0 };

    EXPECT_EQ(__WASI_ESUCCESS, path_symlink("some/../target", BOX, "link"));
    ASSERT_EQ(14, readlink(host("box/link").c_str(), buf, sizeof(buf)));
    EXPECT_STREQ("some/../target", buf);
    EXPECT_EQ(__WASI_EEXIST, path_symlink("target", BOX, "link"));
    EXPECT_EQ(__WASI_ENOENT, path_symlink("target", BOX, "none/link"));

    EXPECT_EQ(__WASI_ESUCCESS, path_readlink(BOX, "link", 64, &target));
    EXPECT_EQ("some/../target", target);
    /* a buffer that is too small gets the start */
    put_bytes(DATA, "________");
    EXPECT_EQ(__WASI_ESUCCESS, path_readlink(BOX, "link", 4, &target));
    EXPECT_EQ("some", target);
    EXPECT_EQ("____", get_bytes(DATA + 4, 4));
    EXPECT_EQ(__WASI_ESUCCESS, path_readlink(BOX, "link", 0, &target));
    EXPECT_EQ("", target);

    host_write("box/file", "");
    EXPECT_EQ(__WASI_EINVAL, path_readlink(BOX, "file", 64, &target));
    EXPECT_EQ(__WASI_ENOENT, path_readlink(BOX, "none", 64, &target));
}

TEST_F(WasiPathTest, NoLinkIsMadeToAnAbsolutePath)
{
    host_write("secret", "secret");
    host_write("box/file", "data");

    for (const std::string &target :
         { host("secret"), host("none"), host("box/file"), std::string("/") }) {
        EXPECT_EQ(__WASI_EPERM, path_symlink(target, BOX, "link")) << target;
        EXPECT_FALSE(host_exists("box/link")) << target;
    }
}

/* The names of a link are of the directory of the guest, whatever the one of
   the host process has */
TEST_F(WasiPathTest, ALinkDoesNotSeeTheDirectoryOfTheHostProcess)
{
    int directory = open(".", O_RDONLY | O_DIRECTORY);
    ASSERT_GE(directory, 0);
    host_write("file", "outside");
    host_write("new", "outside");
    host_write("box/file", "data");
    ASSERT_EQ(0, chdir(root.c_str()));

    EXPECT_EQ(__WASI_ESUCCESS, path_link(BOX, 0, "file", BOX, "second"));
    EXPECT_EQ(__WASI_ESUCCESS, path_link(BOX, 0, "file", BOX, "new"));
    EXPECT_EQ(__WASI_ESUCCESS, path_symlink("file", BOX, "link"));

    EXPECT_EQ(0, fchdir(directory));
    close(directory);
    EXPECT_EQ("data", host_read("box/second"));
    EXPECT_EQ("data", host_read("box/new"));
    EXPECT_EQ("data", host_read("box/link"));
    EXPECT_EQ("outside", host_read("new"));
}

TEST_F(WasiPathTest, FilestatIsOfALinkOrOfItsTarget)
{
    __wasi_filestat_t stat;
    host_mkdir("box/dir");
    host_write("box/dir/file", "data");
    host_symlink("dir/file", "box/link");

    EXPECT_EQ(__WASI_ESUCCESS, path_filestat_get(BOX, 0, "dir/file", &stat));
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, stat.st_filetype);
    expect_same_stat(host_stat("box/dir/file"), stat);
    EXPECT_EQ(__WASI_ESUCCESS, path_filestat_get(BOX, 0, "link", &stat));
    EXPECT_EQ(__WASI_FILETYPE_SYMBOLIC_LINK, stat.st_filetype);
    EXPECT_EQ(host_stat("box/link").st_ino, stat.st_ino);
    EXPECT_EQ(__WASI_ESUCCESS, path_filestat_get(BOX, FOLLOW, "link", &stat));
    EXPECT_EQ(__WASI_FILETYPE_REGULAR_FILE, stat.st_filetype);
    EXPECT_EQ(host_stat("box/dir/file").st_ino, stat.st_ino);
    EXPECT_EQ(__WASI_ENOENT, path_filestat_get(BOX, 0, "none", &stat));
}

TEST_F(WasiPathTest, SetTimesIsOfALinkOrOfItsTarget)
{
    const uint32_t both = __WASI_FILESTAT_SET_ATIM | __WASI_FILESTAT_SET_MTIM;
    host_write("box/file", "data");
    host_symlink("file", "box/link");
    uint64_t link_mtim = nanoseconds(host_stat("box/link").st_mtim);

    EXPECT_EQ(__WASI_ESUCCESS,
              path_filestat_set_times(BOX, FOLLOW, "link", UINT64_C(5000000007),
                                      UINT64_C(6000000008), both));
    EXPECT_EQ(UINT64_C(5000000007), nanoseconds(host_stat("box/file").st_atim));
    EXPECT_EQ(UINT64_C(6000000008), nanoseconds(host_stat("box/file").st_mtim));
    EXPECT_EQ(link_mtim, nanoseconds(host_stat("box/link").st_mtim));

    EXPECT_EQ(__WASI_ESUCCESS,
              path_filestat_set_times(BOX, 0, "link", 1, 2, both));
    EXPECT_EQ(2u, nanoseconds(host_stat("box/link").st_mtim));
    EXPECT_EQ(UINT64_C(6000000008), nanoseconds(host_stat("box/file").st_mtim));
    EXPECT_EQ(__WASI_ENOENT,
              path_filestat_set_times(BOX, 0, "none", 1, 2, both));
}

TEST_F(WasiPathTest, DotsAndRepeatedSlashesAreResolved)
{
    host_mkdir("box/a");
    host_mkdir("box/a/b");
    host_write("box/file", "top");
    host_write("box/a/b/file", "deep");

    for (const char *path : { "file", "./file", "a/../file", "a//..///file",
                              "a/b/../../file", "a/b/../.././a/../file" })
        EXPECT_EQ("top", contents(path)) << path;
    for (const char *path : { "a/b/file", "a/./b//file", "a/b/../b/file" })
        EXPECT_EQ("deep", contents(path)) << path;

    __wasi_filestat_t stat;
    for (const char *path : { ".", "./", "a/..", "a/b/../.." }) {
        EXPECT_EQ(__WASI_ESUCCESS, path_filestat_get(BOX, 0, path, &stat))
            << path;
        EXPECT_EQ(host_stat("box").st_ino, stat.st_ino) << path;
    }
    for (const char *path : { "a", "a/", "a//", "a/.", "a/b/.." }) {
        EXPECT_EQ(__WASI_ESUCCESS, path_filestat_get(BOX, 0, path, &stat))
            << path;
        EXPECT_EQ(host_stat("box/a").st_ino, stat.st_ino) << path;
    }
}

TEST_F(WasiPathTest, APathGoesOnlyThroughDirectories)
{
    const std::string long_name(300, 'n');
    host_write("box/file", "data");

    EXPECT_EQ(__WASI_ENOTDIR, open_error("file/"));
    EXPECT_EQ(__WASI_ENOTDIR, open_error("file/x"));
    EXPECT_EQ(__WASI_ENOTDIR, open_error("file/../file"));
    EXPECT_EQ(__WASI_ENOENT, open_error("none/../file"));
    EXPECT_EQ(__WASI_ENOENT, open_error(""));
    EXPECT_EQ(__WASI_ENAMETOOLONG, open_error(long_name));
    EXPECT_EQ(__WASI_ENAMETOOLONG, open_error(long_name + "/file"));
    /* a path of the host ends at its first zero */
    EXPECT_NE(__WASI_ESUCCESS, open_error(std::string("file\0x", 6)));
    EXPECT_NE(__WASI_ESUCCESS,
              path_symlink(std::string("file\0x", 6), BOX, "link"));
    EXPECT_FALSE(host_exists("box/link"));

    /* only a directory has paths */
    uint32_t file = open_file("file"), fd = 0;
    EXPECT_NE(__WASI_ESUCCESS,
              path_open(file, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));
    EXPECT_EQ(__WASI_EBADF,
              path_open(1000, 0, "file", 0, READ_RIGHTS, 0, 0, &fd));
}

TEST_F(WasiPathTest, NoPathLeavesTheDirectory)
{
    __wasi_filestat_t stat;
    std::string target;
    host_mkdir("box/dir");
    host_write("secret", "secret");
    host_write("box/file", "data");

    for (const std::string &path :
         { std::string(".."), std::string("../secret"),
           std::string("dir/../../secret"), std::string("./../box/file"),
           host("secret"), host("box/file"), std::string("/") }) {
        EXPECT_EQ(__WASI_ENOTCAPABLE, open_error(path)) << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_filestat_get(BOX, 0, path, &stat))
            << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_unlink_file(BOX, path)) << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_rename(BOX, path, BOX, "new"))
            << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_rename(BOX, "file", BOX, path))
            << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_link(BOX, 0, path, BOX, "new"))
            << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_link(BOX, 0, "file", BOX, path))
            << path;
        EXPECT_EQ(__WASI_ENOTCAPABLE, path_symlink("file", BOX, path)) << path;
    }
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_create_directory(BOX, "../new"));
    EXPECT_EQ(__WASI_ENOTCAPABLE, path_remove_directory(BOX, "../box"));

    EXPECT_EQ("secret", host_read("secret"));
    EXPECT_EQ("data", host_read("box/file"));
    EXPECT_FALSE(host_exists("new"));
    EXPECT_FALSE(host_exists("box/new"));
}

TEST_F(WasiPathTest, ALinkIsFollowedInsideTheDirectory)
{
    host_mkdir("box/a");
    host_mkdir("box/a/b");
    host_write("box/file", "top");
    host_write("box/a/b/file", "deep");
    host_symlink("a/b/file", "box/down");
    host_symlink("../../file", "box/a/b/up");
    host_symlink("a/b/up", "box/chain");
    host_symlink("./a/../chain", "box/longer");

    EXPECT_EQ("deep", contents("down"));
    EXPECT_EQ("top", contents("a/b/up"));
    EXPECT_EQ("top", contents("chain"));
    EXPECT_EQ("top", contents("longer"));

    /* the last name is not followed without the flag */
    EXPECT_EQ(__WASI_ELOOP, open_error("chain", 0));
}

TEST_F(WasiPathTest, NoLinkLeavesTheDirectory)
{
    host_mkdir("outside");
    host_write("outside/secret", "secret");
    host_mkdir("box/dir");
    host_symlink("../outside/secret", "box/up");
    host_symlink(host("outside/secret"), "box/absolute");
    host_symlink("/", "box/slash");
    host_symlink("../../outside/secret", "box/dir/secret");
    host_symlink("dir/secret", "box/chain");

    for (const char *path :
         { "up", "absolute", "slash", "dir/secret", "chain" }) {
        uint32_t fd = 0;
        EXPECT_EQ(__WASI_ENOTCAPABLE, open_error(path)) << path;
        EXPECT_EQ(
            __WASI_ENOTCAPABLE,
            path_open(BOX, FOLLOW, path, __WASI_O_TRUNC, READ_WRITE, 0, 0, &fd))
            << path;
        EXPECT_EQ(__WASI_ELOOP, path_open(BOX, 0, path, __WASI_O_TRUNC,
                                          READ_WRITE, 0, 0, &fd))
            << path;
    }
    EXPECT_EQ("secret", host_read("outside/secret"));
}

TEST_F(WasiPathTest, ALoopOfLinksEnds)
{
    host_symlink("b", "box/a");
    host_symlink("a", "box/b");

    EXPECT_EQ(__WASI_ELOOP, open_error("a"));
    EXPECT_EQ(__WASI_ELOOP, open_error("b"));
}

/* The module leaves no descriptor of the host open */
TEST_F(WasiPathTest, APathClosesTheDirectoriesItWentThrough)
{
    __wasi_filestat_t stat;
    host_mkdir("box/a");
    host_mkdir("box/a/b");
    host_write("box/a/b/file", "data");
    host_symlink("a/b/file", "box/link");

    int before = open_descriptors();
    for (const char *path : { "a/b/file", "a/../a/b/file", "link", "a/b/",
                              "a/b/none", "a/b/../../..", "a/b/file/x" })
        (void)path_filestat_get(BOX, 0, path, &stat);
    EXPECT_EQ(before, open_descriptors());
}
