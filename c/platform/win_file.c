/*
 * Copyright (C) 2026 The authors of swasm.  All rights reserved.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

/* The files on Windows. A name is opened from the handle of its directory, as
   openat does, so no path is ever made of the names of a module. path_get, in
   posix.c, gives one component at a time, which os_check_name accepted. */

#include "platform/platform_api_extension.h"
#include "platform/platform_api_vmcore.h"
#include "platform/dir_list.h"
#include "platform/win_console.h"
#include "platform/win_time.h"

#include <winioctl.h>
#include <winternl.h>

/* What <winternl.h> of the SDK does not have */
#define FileRenameInformation_ 10
#define FileAccessInformation_ 8
#define FileLinkInformation_ 11
#define FileDispositionInformation_ 13
#define FileDispositionInformationEx_ 64
#define FileRenameInformationEx_ 65
NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG,
                                      FILE_INFORMATION_CLASS);
NTSTATUS NTAPI NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG,
                                    FILE_INFORMATION_CLASS);
#define NT_FAILED(status) ((status) < 0)
#define NT_FILE_IS_A_DIRECTORY ((NTSTATUS)0xC00000BA)
#define NT_NOT_A_DIRECTORY ((NTSTATUS)0xC0000103)

/* The flags of a deletion and of a rename */
#define DISPOSITION_DELETE 0x1
#define DISPOSITION_POSIX 0x2
#define DISPOSITION_IGNORE_READONLY 0x10
#define RENAME_REPLACE 0x1
#define RENAME_POSIX 0x2
#define RENAME_IGNORE_READONLY 0x40

/* The most that one call reads or writes: the count has 32 bits */
#define IO_SIZE_MAX ((size_t)1 << 30)

struct os_file {
    HANDLE handle;
    /* FILE_TYPE_DISK, FILE_TYPE_PIPE or FILE_TYPE_CHAR */
    DWORD type;
    __wasi_fdflags_t flags;
    wasi_libc_file_access_mode access;
    /* a read or a write at a place moves the file, and has to put it back */
    SRWLOCK lock;
    /* not NULL for a console */
    struct console *console;
};

struct os_listed_dir {
    os_file_handle file;
    struct dir_list list;
};

static __wasi_errno_t
convert_error(DWORD error)
{
    switch (error) {
        case ERROR_SUCCESS:
            return __WASI_ESUCCESS;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_DRIVE:
        case ERROR_BAD_NETPATH:
        case ERROR_BAD_NET_NAME:
            return __WASI_ENOENT;
        case ERROR_ACCESS_DENIED:
        case ERROR_CANNOT_MAKE:
            return __WASI_EACCES;
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS:
            return __WASI_EEXIST;
        case ERROR_DIRECTORY:
            return __WASI_ENOTDIR;
        case ERROR_DIR_NOT_EMPTY:
            return __WASI_ENOTEMPTY;
        case ERROR_SHARING_VIOLATION:
        case ERROR_BUSY:
        case ERROR_PIPE_BUSY:
        case ERROR_DELETE_PENDING:
            return __WASI_EBUSY;
        case ERROR_LOCK_VIOLATION:
            return __WASI_EAGAIN;
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return __WASI_ENOSPC;
        case ERROR_DISK_QUOTA_EXCEEDED:
            return __WASI_EDQUOT;
        case ERROR_FILE_TOO_LARGE:
            return __WASI_EFBIG;
        case ERROR_BROKEN_PIPE:
        case ERROR_NO_DATA:
        case ERROR_PIPE_NOT_CONNECTED:
            return __WASI_EPIPE;
        case ERROR_NOT_SAME_DEVICE:
            return __WASI_EXDEV;
        case ERROR_TOO_MANY_LINKS:
            return __WASI_EMLINK;
        case ERROR_CANT_RESOLVE_FILENAME:
            return __WASI_ELOOP;
        case ERROR_FILENAME_EXCED_RANGE:
        case ERROR_BUFFER_OVERFLOW:
            return __WASI_ENAMETOOLONG;
        case ERROR_TOO_MANY_OPEN_FILES:
            return __WASI_EMFILE;
        case ERROR_NOT_ENOUGH_MEMORY:
        case ERROR_OUTOFMEMORY:
        case ERROR_NO_SYSTEM_RESOURCES:
            return __WASI_ENOMEM;
        case ERROR_WRITE_PROTECT:
            return __WASI_EROFS;
        case ERROR_PRIVILEGE_NOT_HELD:
            return __WASI_EPERM;
        case ERROR_NO_UNICODE_TRANSLATION:
            return __WASI_EILSEQ;
        case ERROR_NOT_SUPPORTED:
        case ERROR_INVALID_FUNCTION:
        case ERROR_CALL_NOT_IMPLEMENTED:
            return __WASI_ENOTSUP;
        case ERROR_NEGATIVE_SEEK:
        case ERROR_INVALID_PARAMETER:
        case ERROR_INVALID_NAME:
        case ERROR_BAD_PATHNAME:
            return __WASI_EINVAL;
        default:
            return __WASI_EIO;
    }
}

static __wasi_errno_t
last_error(void)
{
    return convert_error(GetLastError());
}

static __wasi_errno_t
convert_status(NTSTATUS status)
{
    /* both are an access denied or an invalid name for the other function */
    if (status == NT_FILE_IS_A_DIRECTORY)
        return __WASI_EISDIR;
    if (status == NT_NOT_A_DIRECTORY)
        return __WASI_ENOTDIR;
    return convert_error(RtlNtStatusToDosError(status));
}

/* The UTF-16 of the first `size` bytes of `text`, with a zero at the end. Its
   count of units does not have the zero. */
static __wasi_errno_t
to_wide(const char *text, size_t size, WCHAR **out, size_t *count)
{
    int units = 0;

    if (size > INT_MAX / 4)
        return __WASI_ENAMETOOLONG;
    /* no more units than bytes */
    if ((*out = BH_MALLOC((uint32)((size + 1) * sizeof(WCHAR)))) == NULL)
        return __WASI_ENOMEM;
    if (size > 0
        && (units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
                                        (int)size, *out, (int)size))
               == 0) {
        __wasi_errno_t error = last_error();
        BH_FREE(*out);
        return error;
    }
    (*out)[units] = 0;
    *count = (size_t)units;
    return __WASI_ESUCCESS;
}

/* Whether `name`, up to its first dot, is the one of a device in any directory
 */
static bool
is_device(const char *name)
{
    static const char *const devices[] = { "CON", "PRN",    "AUX",
                                           "NUL", "CONIN$", "CONOUT$" };
    size_t size = strcspn(name, ".");

    while (size > 0 && name[size - 1] == ' ')
        size--;
    for (size_t i = 0; i < sizeof(devices) / sizeof(*devices); i++) {
        if (size == strlen(devices[i])
            && _strnicmp(name, devices[i], size) == 0)
            return true;
    }
    if (_strnicmp(name, "COM", 3) != 0 && _strnicmp(name, "LPT", 3) != 0)
        return false;
    if (size == 4)
        return name[3] >= '0' && name[3] <= '9';
    /* the digits 1, 2 and 3 that are above the line */
    return size == 5
           && (memcmp(name + 3, "\xC2\xB9", 2) == 0
               || memcmp(name + 3, "\xC2\xB2", 2) == 0
               || memcmp(name + 3, "\xC2\xB3", 2) == 0);
}

__wasi_errno_t
os_check_name(const char *name)
{
    size_t size = strlen(name);

    /* a drive, or a stream of a file */
    if (strchr(name, ':') != NULL || is_device(name))
        return __WASI_ENOTCAPABLE;
    for (size_t i = 0; i < size; i++) {
        if ((uint8)name[i] < 0x20 || strchr("<>\"|?*/\\", name[i]) != NULL)
            return __WASI_EINVAL;
    }
    /* another program would open the name without it */
    if (size > 0 && (name[size - 1] == '.' || name[size - 1] == ' '))
        return __WASI_EINVAL;
    return __WASI_ESUCCESS;
}

/* path_get leaves one slash at the end, which asks for a directory */
static bool
has_slash(const char *path)
{
    size_t size = strlen(path);

    return size > 0 && path[size - 1] == '/';
}

/* A name of path_get, for the system: "." is the directory itself, and has no
   units */
struct name {
    /* what a file system takes in a component */
    WCHAR units[255];
    USHORT size;
    bool is_dir;
};

static __wasi_errno_t
get_name(const char *path, struct name *name)
{
    const int most = sizeof(name->units) / sizeof(*name->units);
    size_t size = strlen(path);
    int count = 0;

    name->is_dir = has_slash(path);
    if (name->is_dir)
        size--;
    if (size == 1 && path[0] == '.')
        size = 0;
    /* a unit has at most 3 bytes */
    if (size > (size_t)most * 3)
        return __WASI_ENAMETOOLONG;
    if (size > 0
        && (count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
                                        (int)size, name->units, most))
               == 0)
        return GetLastError() == ERROR_INSUFFICIENT_BUFFER ? __WASI_ENAMETOOLONG
                                                           : last_error();
    name->size = (USHORT)(count * sizeof(WCHAR));
    return __WASI_ESUCCESS;
}

/* Open `name` from the directory `dir` */
static NTSTATUS
open_name(HANDLE dir, const struct name *name, ACCESS_MASK access,
          ULONG disposition, ULONG options, HANDLE *out)
{
    UNICODE_STRING text = { .Length = name->size,
                            .MaximumLength = name->size,
                            .Buffer = (WCHAR *)name->units };
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;

    InitializeObjectAttributes(&attributes, &text, OBJ_CASE_INSENSITIVE, dir,
                               NULL);
    return NtCreateFile(out, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        &attributes, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        disposition,
                        options | FILE_SYNCHRONOUS_IO_NONALERT
                            | (name->is_dir ? FILE_DIRECTORY_FILE : 0),
                        NULL, 0);
}

/* Open what `path` names in `dir`, and the link itself if it is one */
static __wasi_errno_t
open_there(os_file_handle dir, const char *path, ACCESS_MASK access,
           HANDLE *out)
{
    struct name name;
    __wasi_errno_t error = get_name(path, &name);

    if (error != __WASI_ESUCCESS)
        return error;
    NTSTATUS status = open_name(dir->handle, &name, access, FILE_OPEN,
                                FILE_OPEN_REPARSE_POINT, out);
    return NT_FAILED(status) ? convert_status(status) : __WASI_ESUCCESS;
}

static bool
is_link_tag(DWORD tag)
{
    /* the others, as the one of a file of OneDrive, are not for a path */
    return tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT;
}

static __wasi_filetype_t
file_kind(DWORD attributes, DWORD tag)
{
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && is_link_tag(tag))
        return __WASI_FILETYPE_SYMBOLIC_LINK;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return __WASI_FILETYPE_DIRECTORY;
    return __WASI_FILETYPE_REGULAR_FILE;
}

/* The kind of the file of `handle`, which has `attributes` */
static __wasi_errno_t
get_kind_of(HANDLE handle, DWORD attributes, __wasi_filetype_t *kind)
{
    FILE_ATTRIBUTE_TAG_INFO info = { 0 };

    /* FAT has no tags, and refuses the question */
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
        && !GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info,
                                         sizeof(info)))
        return last_error();
    *kind = file_kind(attributes, info.ReparseTag);
    return __WASI_ESUCCESS;
}

/* `is_reparse`, if not NULL, says if the system has to look at more than the
   file */
static __wasi_errno_t
get_kind(HANDLE handle, __wasi_filetype_t *kind, bool *is_reparse)
{
    FILE_BASIC_INFO info;

    if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &info,
                                      sizeof(info)))
        return last_error();
    if (is_reparse != NULL)
        *is_reparse = (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return get_kind_of(handle, info.FileAttributes, kind);
}

/* Whether the two are the same file, by one name or by two */
static bool
is_same_file(HANDLE handle1, HANDLE handle2)
{
    BY_HANDLE_FILE_INFORMATION a, b;

    return GetFileInformationByHandle(handle1, &a)
           && GetFileInformationByHandle(handle2, &b)
           && a.dwVolumeSerialNumber == b.dwVolumeSerialNumber
           && a.nFileIndexHigh == b.nFileIndexHigh
           && a.nFileIndexLow == b.nFileIndexLow
           /* a file system with no numbers for its files */
           && (a.nFileIndexHigh != 0 || a.nFileIndexLow != 0);
}

static os_file_handle
new_file(HANDLE handle, DWORD type, __wasi_fdflags_t flags,
         wasi_libc_file_access_mode access)
{
    os_file_handle file = BH_MALLOC(sizeof(*file));
    DWORD mode;

    if (file == NULL)
        return NULL;
    memset(file, 0, sizeof(*file));
    file->handle = handle;
    file->type = type;
    file->flags = flags;
    file->access = access;
    InitializeSRWLock(&file->lock);
    if (type == FILE_TYPE_CHAR && GetConsoleMode(handle, &mode)) {
        if ((file->console = BH_MALLOC(sizeof(*file->console))) == NULL) {
            BH_FREE(file);
            return NULL;
        }
        memset(file->console, 0, sizeof(*file->console));
    }
    return file;
}

static __wasi_errno_t
stat_handle(HANDLE handle, DWORD type, struct __wasi_filestat_t *buf)
{
    BY_HANDLE_FILE_INFORMATION info;
    FILE_BASIC_INFO times;

    memset(buf, 0, sizeof(*buf));
    switch (type) {
        case FILE_TYPE_DISK:
            break;
        case FILE_TYPE_PIPE:
            /* as a pipe of the other systems */
            buf->st_filetype = __WASI_FILETYPE_SOCKET_STREAM;
            return __WASI_ESUCCESS;
        case FILE_TYPE_CHAR:
            buf->st_filetype = __WASI_FILETYPE_CHARACTER_DEVICE;
            return __WASI_ESUCCESS;
        default:
            buf->st_filetype = __WASI_FILETYPE_UNKNOWN;
            return __WASI_ESUCCESS;
    }
    if (!GetFileInformationByHandle(handle, &info)
        || !GetFileInformationByHandleEx(handle, FileBasicInfo, &times,
                                         sizeof(times)))
        return last_error();
    buf->st_dev = info.dwVolumeSerialNumber;
    buf->st_ino = (uint64)info.nFileIndexHigh << 32 | info.nFileIndexLow;
    buf->st_nlink = info.nNumberOfLinks;
    buf->st_size = (uint64)info.nFileSizeHigh << 32 | info.nFileSizeLow;
    buf->st_atim = timestamp_of_ticks((uint64)times.LastAccessTime.QuadPart);
    buf->st_mtim = timestamp_of_ticks((uint64)times.LastWriteTime.QuadPart);
    buf->st_ctim = timestamp_of_ticks((uint64)times.ChangeTime.QuadPart);
    return get_kind_of(handle, times.FileAttributes, &buf->st_filetype);
}

__wasi_errno_t
os_fstat(os_file_handle handle, struct __wasi_filestat_t *buf)
{
    return stat_handle(handle->handle, handle->type, buf);
}

/* In this file `lookup_flags` never ask to follow a link: path_get did it */

__wasi_errno_t
os_fstatat(os_file_handle handle, const char *path,
           struct __wasi_filestat_t *buf, __wasi_lookupflags_t lookup_flags)
{
    HANDLE opened;
    __wasi_errno_t error = open_there(handle, path, 0, &opened);

    (void)lookup_flags;
    if (error != __WASI_ESUCCESS)
        return error;
    error = stat_handle(opened, FILE_TYPE_DISK, buf);
    CloseHandle(opened);
    return error;
}

__wasi_errno_t
os_file_get_fdflags(os_file_handle handle, __wasi_fdflags_t *flags)
{
    *flags = handle->flags;
    return __WASI_ESUCCESS;
}

#define SYNC_FLAGS (__WASI_FDFLAG_SYNC | __WASI_FDFLAG_DSYNC)

__wasi_errno_t
os_file_set_fdflags(os_file_handle handle, __wasi_fdflags_t flags)
{
    if ((flags & __WASI_FDFLAG_RSYNC) != 0)
        return __WASI_ENOTSUP;
    /* a read of them waits */
    if ((flags & __WASI_FDFLAG_NONBLOCK) != 0
        && (handle->type == FILE_TYPE_PIPE || handle->console != NULL))
        return __WASI_ENOTSUP;
    /* only an open can ask for them, as on Linux */
    if ((flags & ~handle->flags & SYNC_FLAGS) != 0)
        return __WASI_EINVAL;
    handle->flags = (__wasi_fdflags_t)(flags | (handle->flags & SYNC_FLAGS));
    return __WASI_ESUCCESS;
}

__wasi_errno_t
os_file_get_access_mode(os_file_handle handle,
                        wasi_libc_file_access_mode *access_mode)
{
    *access_mode = handle->access;
    return __WASI_ESUCCESS;
}

__wasi_errno_t
os_fsync(os_file_handle handle)
{
    if (handle->type != FILE_TYPE_DISK)
        return __WASI_EINVAL;
    /* the system refuses it, and there is nothing to write */
    if (handle->access == WASI_LIBC_ACCESS_MODE_READ_ONLY)
        return __WASI_ESUCCESS;
    return FlushFileBuffers(handle->handle) ? __WASI_ESUCCESS : last_error();
}

__wasi_errno_t
os_fdatasync(os_file_handle handle)
{
    return os_fsync(handle);
}

/* The path as the system keeps it, with no limit of 260 characters */
static __wasi_errno_t
whole_path(const char *path, WCHAR **out)
{
    static const WCHAR VERBATIM[] = L"\\\\?\\", SHARE[] = L"\\\\?\\UNC\\";
    /* room for the longest prefix */
    const size_t PREFIX = 8;
    WCHAR *wide, *whole = NULL;
    const WCHAR *prefix = VERBATIM;
    size_t count;
    __wasi_errno_t error = to_wide(path, strlen(path), &wide, &count);

    if (error != __WASI_ESUCCESS)
        return error;
    if (wcsncmp(wide, VERBATIM, 4) == 0) {
        *out = wide;
        return __WASI_ESUCCESS;
    }

    DWORD got = 0, size = GetFullPathNameW(wide, 0, NULL, NULL);
    if (size == 0) {
        error = last_error();
        goto done;
    }
    if (!(whole = BH_MALLOC((uint32)((size + PREFIX) * sizeof(WCHAR))))) {
        error = __WASI_ENOMEM;
        goto done;
    }
    WCHAR *start = whole + PREFIX;
    got = GetFullPathNameW(wide, size, start, NULL);
    if (got == 0 || got >= size) {
        /* another thread changed the current directory */
        error = got == 0 ? last_error() : __WASI_EAGAIN;
        BH_FREE(whole);
        goto done;
    }
    if (wcsncmp(start, L"\\\\.", 3) == 0) {
        /* a device stays as it is */
        prefix = L"";
    }
    else if (wcsncmp(start, L"\\\\", 2) == 0) {
        prefix = SHARE;
        start += 2;
    }
    count = wcslen(prefix);
    memmove(whole + count, start, (wcslen(start) + 1) * sizeof(WCHAR));
    memcpy(whole, prefix, count * sizeof(WCHAR));
    *out = whole;
done:
    BH_FREE(wide);
    return error;
}

__wasi_errno_t
os_open_preopendir(const char *path, os_file_handle *out)
{
    WCHAR *whole = NULL;
    __wasi_filetype_t kind;
    __wasi_errno_t error = whole_path(path, &whole);

    if (error != __WASI_ESUCCESS)
        return error;
    HANDLE handle =
        CreateFileW(whole, FILE_GENERIC_READ | FILE_TRAVERSE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    error = handle == INVALID_HANDLE_VALUE ? last_error() : __WASI_ESUCCESS;
    BH_FREE(whole);
    if (error != __WASI_ESUCCESS)
        return error;
    error = get_kind(handle, &kind, NULL);
    if (error == __WASI_ESUCCESS && kind != __WASI_FILETYPE_DIRECTORY)
        error = __WASI_ENOTDIR;
    if (error == __WASI_ESUCCESS
        && !(*out = new_file(handle, FILE_TYPE_DISK, 0,
                             WASI_LIBC_ACCESS_MODE_READ_ONLY)))
        error = __WASI_ENOMEM;
    if (error != __WASI_ESUCCESS)
        CloseHandle(handle);
    return error;
}

static __wasi_errno_t
set_size(HANDLE handle, uint64 size)
{
    FILE_END_OF_FILE_INFO info = { .EndOfFile.QuadPart = (LONGLONG)size };

    if (size > INT64_MAX)
        return __WASI_EINVAL;
    return SetFileInformationByHandle(handle, FileEndOfFileInfo, &info,
                                      sizeof(info))
               ? __WASI_ESUCCESS
               : last_error();
}

__wasi_errno_t
os_openat(os_file_handle dir, const char *path, __wasi_oflags_t oflags,
          __wasi_fdflags_t flags, __wasi_lookupflags_t lookup_flags,
          wasi_libc_file_access_mode access_mode, os_file_handle *out)
{
    bool reads = access_mode != WASI_LIBC_ACCESS_MODE_WRITE_ONLY;
    bool writes = access_mode != WASI_LIBC_ACCESS_MODE_READ_ONLY;
    bool creates = (oflags & __WASI_O_CREAT) != 0;
    bool truncates = (oflags & __WASI_O_TRUNC) != 0;
    bool is_reparse = false;
    ACCESS_MASK access = (reads ? FILE_GENERIC_READ : 0)
                         | (writes ? FILE_GENERIC_WRITE : 0)
                         | (truncates ? FILE_WRITE_DATA : 0);
    ULONG options = 0, disposition = FILE_OPEN;
    __wasi_filetype_t kind;
    struct name name;
    HANDLE handle;
    NTSTATUS status;
    __wasi_errno_t error;

    (void)lookup_flags;
    if ((flags & __WASI_FDFLAG_RSYNC) != 0)
        return __WASI_ENOTSUP;
    if ((error = get_name(path, &name)) != __WASI_ESUCCESS)
        return error;
    if (creates) {
        if (name.is_dir)
            return __WASI_EISDIR;
        if ((oflags & __WASI_O_DIRECTORY) != 0)
            return __WASI_EINVAL;
        disposition =
            (oflags & __WASI_O_EXCL) != 0 ? FILE_CREATE : FILE_OPEN_IF;
        options |= FILE_NON_DIRECTORY_FILE;
    }
    if ((oflags & __WASI_O_DIRECTORY) != 0)
        name.is_dir = true;
    if ((flags & SYNC_FLAGS) != 0) {
        options |= FILE_WRITE_THROUGH;
        /* what Linux says of a file with either */
        if ((flags & __WASI_FDFLAG_SYNC) != 0)
            flags |= __WASI_FDFLAG_DSYNC;
    }

    /* A link is opened itself, so nothing is done to what it names */
    status = open_name(dir->handle, &name, access, disposition,
                       options | FILE_OPEN_REPARSE_POINT, &handle);
    if (NT_FAILED(status))
        return convert_status(status);
    error = get_kind(handle, &kind, &is_reparse);
    if (error == __WASI_ESUCCESS) {
        if (kind == __WASI_FILETYPE_SYMBOLIC_LINK)
            error = __WASI_ELOOP;
        else if (kind == __WASI_FILETYPE_DIRECTORY && (writes || truncates))
            error = __WASI_EISDIR;
    }
    if (error == __WASI_ESUCCESS && is_reparse) {
        /* A file whose data another part of the system keeps, as OneDrive. It
           is opened from its own handle, as its name can now be a link. */
        const struct name itself = { .size = 0 };
        HANDLE again;

        status = open_name(handle, &itself, access, FILE_OPEN, options, &again);
        CloseHandle(handle);
        if (NT_FAILED(status))
            return convert_status(status);
        handle = again;
    }
    if (error == __WASI_ESUCCESS && truncates)
        error = set_size(handle, 0);
    if (error == __WASI_ESUCCESS
        && (*out = new_file(handle, FILE_TYPE_DISK, flags, access_mode))
               == NULL)
        error = __WASI_ENOMEM;
    if (error != __WASI_ESUCCESS)
        CloseHandle(handle);
    return error;
}

__wasi_errno_t
os_close(os_file_handle handle, bool is_stdio)
{
    __wasi_errno_t error = __WASI_ESUCCESS;

    /* the stdio is of who gave it */
    if (!is_stdio && !CloseHandle(handle->handle))
        error = last_error();
    if (handle->console != NULL)
        BH_FREE(handle->console);
    BH_FREE(handle);
    return error;
}

/* Read or write one buffer. With `at` it is at that place of the file. */
static DWORD
transfer(os_file_handle file, bool writes, void *bytes, size_t size,
         const uint64 *at, size_t *done)
{
    OVERLAPPED place;
    DWORD count = 0;
    BOOL ok;

    if (file->handle == NULL) {
        /* The stdio of a program with no console */
        *done = writes ? size : 0;
        return ERROR_SUCCESS;
    }
    if (file->console != NULL) {
        if (!writes)
            return console_read(file->handle, file->console, bytes, size, done);
        DWORD error = console_write(file->handle, file->console, bytes, size);
        *done = error == ERROR_SUCCESS ? size : 0;
        return error;
    }
    if (at != NULL) {
        memset(&place, 0, sizeof(place));
        place.Offset = (DWORD)*at;
        place.OffsetHigh = (DWORD)(*at >> 32);
    }
    ok = writes ? WriteFile(file->handle, bytes, (DWORD)size, &count,
                            at != NULL ? &place : NULL)
                : ReadFile(file->handle, bytes, (DWORD)size, &count,
                           at != NULL ? &place : NULL);
    *done = count;
    if (ok)
        return ERROR_SUCCESS;
    DWORD error = GetLastError();
    /* the end of a file, and of a pipe that nobody writes to */
    if (!writes
        && (error == ERROR_HANDLE_EOF || error == ERROR_BROKEN_PIPE
            || error == ERROR_PIPE_NOT_CONNECTED))
        return ERROR_SUCCESS;
    return error;
}

/* The four functions that read and write. The two lists of buffers of WASI have
   the same fields. */
static __wasi_errno_t
transfer_all(os_file_handle file, bool writes,
             const struct __wasi_ciovec_t *iov, int iovcnt,
             const __wasi_filesize_t *offset, size_t *total)
{
    /* the place that Windows takes for the end of the file */
    const uint64 END = UINT64_MAX;
    const bool is_disk = file->type == FILE_TYPE_DISK;
    const bool appends =
        is_disk && writes && (file->flags & __WASI_FDFLAG_APPEND) != 0;
    const bool has_place = appends || offset != NULL;
    uint8 joined[4096];
    struct __wasi_ciovec_t one = { .buf = joined };
    LARGE_INTEGER saved = { 0 };
    DWORD error = ERROR_SUCCESS;

    *total = 0;
    if (offset != NULL && !is_disk)
        return __WASI_ESPIPE;
    if (offset != NULL && *offset > INT64_MAX)
        return __WASI_EINVAL;
    /* A text and its end of line are two buffers, and a call each is slow */
    if (writes && iovcnt > 1) {
        int i = 0;
        for (; i < iovcnt && iov[i].buf_len <= sizeof(joined) - one.buf_len;
             i++) {
            if (iov[i].buf_len > 0)
                memcpy(joined + one.buf_len, iov[i].buf, iov[i].buf_len);
            one.buf_len += iov[i].buf_len;
        }
        if (i == iovcnt) {
            iov = &one;
            iovcnt = 1;
        }
    }
    /* A read of a pipe can wait for a long time, and a pipe has no place */
    if (is_disk)
        AcquireSRWLockExclusive(&file->lock);
    if (offset != NULL
        && !SetFilePointerEx(file->handle, saved, &saved, FILE_CURRENT)) {
        error = GetLastError();
        goto done;
    }

    for (int i = 0; i < iovcnt; i++) {
        uint8 *bytes = (uint8 *)iov[i].buf;
        size_t left = iov[i].buf_len, count = 0;

        while (left > 0) {
            size_t part = left < IO_SIZE_MAX ? left : IO_SIZE_MAX;
            uint64 at = appends ? END : has_place ? *offset + *total : 0;
            error = transfer(file, writes, bytes, part, has_place ? &at : NULL,
                             &count);
            *total += count;
            /* The rest of a pipe or a console may take long to come */
            if (error != ERROR_SUCCESS || count < part || (!writes && !is_disk))
                goto end;
            bytes += count;
            left -= count;
        }
    }
end:
    if (offset != NULL
        && !SetFilePointerEx(file->handle, saved, NULL, FILE_BEGIN)
        && error == ERROR_SUCCESS)
        error = GetLastError();
done:
    if (is_disk)
        ReleaseSRWLockExclusive(&file->lock);
    /* An error after some bytes comes again in the next call */
    return *total > 0 ? __WASI_ESUCCESS : convert_error(error);
}

__wasi_errno_t
os_preadv(os_file_handle handle, const struct __wasi_iovec_t *iov, int iovcnt,
          __wasi_filesize_t offset, size_t *nread)
{
    return transfer_all(handle, false, (const struct __wasi_ciovec_t *)iov,
                        iovcnt, &offset, nread);
}

__wasi_errno_t
os_pwritev(os_file_handle handle, const struct __wasi_ciovec_t *iov, int iovcnt,
           __wasi_filesize_t offset, size_t *nwritten)
{
    if (iovcnt == 0)
        return __WASI_EINVAL;
    return transfer_all(handle, true, iov, iovcnt, &offset, nwritten);
}

__wasi_errno_t
os_readv(os_file_handle handle, const struct __wasi_iovec_t *iov, int iovcnt,
         size_t *nread)
{
    return transfer_all(handle, false, (const struct __wasi_ciovec_t *)iov,
                        iovcnt, NULL, nread);
}

__wasi_errno_t
os_writev(os_file_handle handle, const struct __wasi_ciovec_t *iov, int iovcnt,
          size_t *nwritten)
{
    return transfer_all(handle, true, iov, iovcnt, NULL, nwritten);
}

__wasi_errno_t
os_fallocate(os_file_handle handle, __wasi_filesize_t offset,
             __wasi_filesize_t length)
{
    LARGE_INTEGER size;

    if (length == 0 || offset > INT64_MAX || length > INT64_MAX)
        return __WASI_EINVAL;
    if (length > INT64_MAX - offset)
        return __WASI_EFBIG;
    if (!GetFileSizeEx(handle->handle, &size))
        return last_error();
    /* Only grows the file */
    if ((uint64)size.QuadPart >= offset + length)
        return __WASI_ESUCCESS;
    return set_size(handle->handle, offset + length);
}

__wasi_errno_t
os_ftruncate(os_file_handle handle, __wasi_filesize_t size)
{
    return set_size(handle->handle, size);
}

static __wasi_errno_t
set_times(HANDLE handle, __wasi_timestamp_t access_time,
          __wasi_timestamp_t modification_time, __wasi_fstflags_t flags)
{
    /* a zero leaves what is there */
    FILE_BASIC_INFO info = { 0 };
    FILETIME system_time;
    LONGLONG now;

    GetSystemTimePreciseAsFileTime(&system_time);
    now = (LONGLONG)filetime_ticks(system_time);
    if ((flags & __WASI_FILESTAT_SET_ATIM_NOW) != 0)
        info.LastAccessTime.QuadPart = now;
    else if ((flags & __WASI_FILESTAT_SET_ATIM) != 0)
        info.LastAccessTime.QuadPart =
            (LONGLONG)ticks_of_timestamp(access_time);
    if ((flags & __WASI_FILESTAT_SET_MTIM_NOW) != 0)
        info.LastWriteTime.QuadPart = now;
    else if ((flags & __WASI_FILESTAT_SET_MTIM) != 0)
        info.LastWriteTime.QuadPart =
            (LONGLONG)ticks_of_timestamp(modification_time);
    return SetFileInformationByHandle(handle, FileBasicInfo, &info,
                                      sizeof(info))
               ? __WASI_ESUCCESS
               : last_error();
}

__wasi_errno_t
os_futimens(os_file_handle handle, __wasi_timestamp_t access_time,
            __wasi_timestamp_t modification_time, __wasi_fstflags_t fstflags)
{
    if (handle->type != FILE_TYPE_DISK)
        return __WASI_EINVAL;
    /* One opened to be read has no right to change its times: open it again, by
       a name with nothing from its own handle */
    return os_utimensat(handle, ".", access_time, modification_time, fstflags,
                        0);
}

__wasi_errno_t
os_utimensat(os_file_handle handle, const char *path,
             __wasi_timestamp_t access_time,
             __wasi_timestamp_t modification_time, __wasi_fstflags_t fstflags,
             __wasi_lookupflags_t lookup_flags)
{
    HANDLE opened;
    __wasi_errno_t error =
        open_there(handle, path, FILE_WRITE_ATTRIBUTES, &opened);

    (void)lookup_flags;
    if (error != __WASI_ESUCCESS)
        return error;
    error = set_times(opened, access_time, modification_time, fstflags);
    CloseHandle(opened);
    return error;
}

/* REPARSE_DATA_BUFFER, which only the headers for drivers have */
struct link_data {
    ULONG tag;
    USHORT data_size;
    USHORT reserved;
    USHORT target_offset, target_size;
    USHORT shown_offset, shown_size;
    /* a symbolic link has 4 bytes of flags before its names, and a junction
       does not */
    WCHAR names[1];
};

static __wasi_errno_t
read_link(HANDLE handle, char *buf, size_t bufsize, size_t *nread)
{
    const DWORD size = MAXIMUM_REPARSE_DATA_BUFFER_SIZE;
    struct link_data *data;
    __wasi_filetype_t kind;
    __wasi_errno_t error = get_kind(handle, &kind, NULL);
    DWORD got;

    if (error != __WASI_ESUCCESS)
        return error;
    if (kind != __WASI_FILETYPE_SYMBOLIC_LINK)
        return __WASI_EINVAL;
    if ((data = BH_MALLOC(size)) == NULL)
        return __WASI_ENOMEM;
    if (!DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, NULL, 0, data, size,
                         &got, NULL)) {
        error = last_error();
        goto done;
    }
    if (!is_link_tag(data->tag)) {
        error = __WASI_EINVAL;
        goto done;
    }

    size_t start = offsetof(struct link_data, names) + data->target_offset
                   + (data->tag == IO_REPARSE_TAG_SYMLINK ? sizeof(ULONG) : 0);
    if (start + data->target_size > got) {
        error = __WASI_EIO;
        goto done;
    }
    const WCHAR *target = (const WCHAR *)((uint8 *)data + start);
    int units = data->target_size / (int)sizeof(WCHAR);

    /* \??\C:\x is C:\x. Any other whole path keeps its slash at the start, not
       to look like a name of this directory. */
    if (units > 6 && wcsncmp(target, L"\\??\\", 4) == 0 && target[5] == ':') {
        target += 4;
        units -= 4;
    }
    int needed =
        WideCharToMultiByte(CP_UTF8, 0, target, units, NULL, 0, NULL, NULL);
    char *text;
    if (needed == 0) {
        error = units == 0 ? __WASI_EINVAL : last_error();
        goto done;
    }
    if ((text = BH_MALLOC((uint32)needed)) == NULL) {
        error = __WASI_ENOMEM;
        goto done;
    }
    WideCharToMultiByte(CP_UTF8, 0, target, units, text, needed, NULL, NULL);
    *nread = (size_t)needed < bufsize ? (size_t)needed : bufsize;
    for (size_t i = 0; i < *nread; i++)
        buf[i] = text[i] == '\\' ? '/' : text[i];
    BH_FREE(text);
    error = __WASI_ESUCCESS;
done:
    BH_FREE(data);
    return error;
}

__wasi_errno_t
os_readlinkat(os_file_handle handle, const char *path, char *buf,
              size_t bufsize, size_t *nread)
{
    HANDLE opened;
    __wasi_errno_t error = open_there(handle, path, 0, &opened);

    if (error != __WASI_ESUCCESS)
        return error;
    error = read_link(opened, buf, bufsize, nread);
    CloseHandle(opened);
    return error;
}

/* FILE_RENAME_INFORMATION and FILE_LINK_INFORMATION. The first field of the
   older forms is a byte that says whether to replace, as the bit 0 of the
   flags. */
struct new_name {
    ULONG flags;
    HANDLE dir;
    ULONG size;
    WCHAR name[1];
};

/* Give the name `path` in `dir` to the file of `handle`, with a function of
   NtSetInformationFile. `status` can be NULL. */
static __wasi_errno_t
set_name(HANDLE handle, int function, ULONG flags, os_file_handle dir,
         const char *path, NTSTATUS *status)
{
    struct name name;
    IO_STATUS_BLOCK io;
    __wasi_errno_t error = get_name(path, &name);

    if (error != __WASI_ESUCCESS)
        return error;
    uint32 size = (uint32)(sizeof(struct new_name) + name.size);
    struct new_name *info = BH_MALLOC(size);
    if (info == NULL)
        return __WASI_ENOMEM;
    memset(info, 0, size);
    info->flags = flags;
    info->dir = dir->handle;
    info->size = name.size;
    memcpy(info->name, name.units, name.size);
    NTSTATUS got = NtSetInformationFile(handle, &io, info, size,
                                        (FILE_INFORMATION_CLASS)function);
    BH_FREE(info);
    if (status != NULL)
        *status = got;
    return NT_FAILED(got) ? convert_status(got) : __WASI_ESUCCESS;
}

/* Whether the system or the file system does not have the newer form of a
   function */
static bool
is_missing(NTSTATUS status)
{
    switch (RtlNtStatusToDosError(status)) {
        case ERROR_INVALID_PARAMETER:
        case ERROR_INVALID_FUNCTION:
        case ERROR_NOT_SUPPORTED:
        case ERROR_CALL_NOT_IMPLEMENTED:
            return true;
        default:
            return false;
    }
}

__wasi_errno_t
os_linkat(os_file_handle from_handle, const char *from_path,
          os_file_handle to_handle, const char *to_path,
          __wasi_lookupflags_t lookup_flags)
{
    HANDLE opened;
    __wasi_filetype_t kind;
    __wasi_errno_t error =
        open_there(from_handle, from_path, FILE_WRITE_ATTRIBUTES, &opened);

    (void)lookup_flags;
    if (error != __WASI_ESUCCESS)
        return error;
    if (has_slash(to_path)) {
        /* as Linux says it: a link is never a directory */
        HANDLE there;

        error = open_there(to_handle, to_path, 0, &there);
        if (error == __WASI_ESUCCESS)
            CloseHandle(there);
        if (error == __WASI_ESUCCESS || error == __WASI_ENOTDIR)
            error = __WASI_EEXIST;
    }
    if (error == __WASI_ESUCCESS)
        error = get_kind(opened, &kind, NULL);
    if (error == __WASI_ESUCCESS && kind == __WASI_FILETYPE_DIRECTORY)
        error = __WASI_EPERM;
    if (error == __WASI_ESUCCESS)
        error =
            set_name(opened, FileLinkInformation_, 0, to_handle, to_path, NULL);
    CloseHandle(opened);
    return error;
}

__wasi_errno_t
os_symlinkat(const char *old_path, os_file_handle handle, const char *new_path)
{
    (void)old_path;
    (void)handle;
    (void)new_path;
    /* It needs a privilege on Windows */
    return __WASI_ENOTSUP;
}

__wasi_errno_t
os_mkdirat(os_file_handle handle, const char *path)
{
    struct name name;
    HANDLE opened;
    __wasi_errno_t error = get_name(path, &name);

    if (error != __WASI_ESUCCESS)
        return error;
    if (name.size == 0)
        return __WASI_EEXIST;
    name.is_dir = true;
    NTSTATUS status =
        open_name(handle->handle, &name, 0, FILE_CREATE, 0, &opened);
    if (NT_FAILED(status))
        return convert_status(status);
    CloseHandle(opened);
    return __WASI_ESUCCESS;
}

/* Remove the file of `handle`. Its name is free at once, also when it is open.
 */
static __wasi_errno_t
delete_handle(HANDLE handle)
{
    ULONG flags =
        DISPOSITION_DELETE | DISPOSITION_POSIX | DISPOSITION_IGNORE_READONLY;
    BOOLEAN deletes = TRUE;
    IO_STATUS_BLOCK io;
    NTSTATUS status = NtSetInformationFile(
        handle, &io, &flags, sizeof(flags),
        (FILE_INFORMATION_CLASS)FileDispositionInformationEx_);

    /* a file system that is not NTFS: the name goes when the file is closed */
    if (NT_FAILED(status) && is_missing(status))
        status = NtSetInformationFile(
            handle, &io, &deletes, sizeof(deletes),
            (FILE_INFORMATION_CLASS)FileDispositionInformation_);
    return NT_FAILED(status) ? convert_status(status) : __WASI_ESUCCESS;
}

__wasi_errno_t
os_unlinkat(os_file_handle handle, const char *path, bool is_dir)
{
    HANDLE opened;
    __wasi_filetype_t kind;
    __wasi_errno_t error;

    /* as rmdir says of it */
    if (strcmp(path, ".") == 0)
        return is_dir ? __WASI_EINVAL : __WASI_EISDIR;
    if ((error = open_there(handle, path, DELETE, &opened)) != __WASI_ESUCCESS)
        return error;
    error = get_kind(opened, &kind, NULL);
    if (error == __WASI_ESUCCESS
        && is_dir != (kind == __WASI_FILETYPE_DIRECTORY))
        error = is_dir ? __WASI_ENOTDIR : __WASI_EISDIR;
    if (error == __WASI_ESUCCESS)
        error = delete_handle(opened);
    CloseHandle(opened);
    return error;
}

static __wasi_errno_t
add_entry(struct dir_list *list, const FILE_ID_BOTH_DIR_INFO *info)
{
    /* a name has at most 255 units, of at most 3 bytes */
    char name[255 * 3 + 1];
    int size = WideCharToMultiByte(CP_UTF8, 0, info->FileName,
                                   (int)(info->FileNameLength / sizeof(WCHAR)),
                                   name, sizeof(name) - 1, NULL, NULL);

    if (size == 0)
        return last_error();
    name[size] = '\0';
    /* the field of the extended attributes has the tag of a reparse point */
    return dir_list_add(list, (uint64)info->FileId.QuadPart,
                        file_kind(info->FileAttributes, info->EaSize), name)
               ? __WASI_ESUCCESS
               : __WASI_ENOMEM;
}

static __wasi_errno_t
read_entries(void *handle, struct dir_list *list)
{
    const DWORD size = 64 * BH_KB;
    __wasi_errno_t error = __WASI_ESUCCESS;
    uint8 *buf = BH_MALLOC(size);
    FILE_INFO_BY_HANDLE_CLASS how = FileIdBothDirectoryRestartInfo;

    if (buf == NULL)
        return __WASI_ENOMEM;
    while (error == __WASI_ESUCCESS
           && GetFileInformationByHandleEx(handle, how, buf, size)) {
        const uint8 *at = buf;

        how = FileIdBothDirectoryInfo;
        for (;;) {
            const FILE_ID_BOTH_DIR_INFO *info = (const void *)at;
            if ((error = add_entry(list, info)) != __WASI_ESUCCESS
                || info->NextEntryOffset == 0)
                break;
            at += info->NextEntryOffset;
        }
    }
    if (error == __WASI_ESUCCESS) {
        DWORD end = GetLastError();
        /* the empty root of a drive, which has no "." */
        if (end != ERROR_NO_MORE_FILES
            && (end != ERROR_FILE_NOT_FOUND
                || how != FileIdBothDirectoryRestartInfo))
            error = convert_error(end);
    }
    BH_FREE(buf);
    return error;
}

/* The system has no error of its own for it in a rename */
static __wasi_errno_t
check_empty(HANDLE dir)
{
    /* for the two names that each directory has, and one that is long */
    union {
        FILE_ID_BOTH_DIR_INFO info;
        uint8 bytes[1024];
    } buf;

    while (GetFileInformationByHandleEx(dir, FileIdBothDirectoryInfo, &buf,
                                        sizeof(buf))) {
        const uint8 *at = buf.bytes;
        for (;;) {
            const FILE_ID_BOTH_DIR_INFO *info = (const void *)at;
            size_t count = info->FileNameLength / sizeof(WCHAR);
            if (count > 2 || wcsncmp(info->FileName, L"..", count) != 0)
                return __WASI_ENOTEMPTY;
            if (info->NextEntryOffset == 0)
                break;
            at += info->NextEntryOffset;
        }
    }
    return GetLastError() == ERROR_NO_MORE_FILES ? __WASI_ESUCCESS
                                                 : last_error();
}

/* Whether the names, of path_get, are the same for the system, which does not
   look at the case */
static bool
is_same_name(os_file_handle dir1, const char *path1, os_file_handle dir2,
             const char *path2)
{
    struct name a, b;

    if (!is_same_file(dir1->handle, dir2->handle)
        || get_name(path1, &a) != __WASI_ESUCCESS
        || get_name(path2, &b) != __WASI_ESUCCESS)
        return false;
    return CompareStringOrdinal(a.units, a.size / (int)sizeof(WCHAR), b.units,
                                b.size / (int)sizeof(WCHAR), TRUE)
           == CSTR_EQUAL;
}

/* The whole name of the file of `handle`, or NULL. BH_FREE frees it. */
static WCHAR *
get_whole_name(HANDLE handle, DWORD *count)
{
    const DWORD how = FILE_NAME_NORMALIZED | VOLUME_NAME_NT;
    DWORD size = GetFinalPathNameByHandleW(handle, NULL, 0, how);
    WCHAR *name = size == 0 ? NULL : BH_MALLOC(size * sizeof(WCHAR));

    if (name == NULL)
        return NULL;
    *count = GetFinalPathNameByHandleW(handle, name, size, how);
    /* it is longer now if a directory above it has a new name */
    if (*count == 0 || *count >= size) {
        BH_FREE(name);
        return NULL;
    }
    return name;
}

/* Whether the directory `inner` is `outer` or is inside it */
static bool
is_inside(HANDLE inner, HANDLE outer)
{
    DWORD inner_count = 0, outer_count = 0;
    WCHAR *inner_name = get_whole_name(inner, &inner_count);
    WCHAR *outer_name = get_whole_name(outer, &outer_count);
    bool is =
        inner_name != NULL && outer_name != NULL && inner_count >= outer_count
        && wcsncmp(inner_name, outer_name, outer_count) == 0
        && (inner_count == outer_count || inner_name[outer_count] == L'\\');

    if (inner_name != NULL)
        BH_FREE(inner_name);
    if (outer_name != NULL)
        BH_FREE(outer_name);
    return is;
}

/* Whether the file of `handle`, of kind `kind`, can take the place of what
   `path` names, as the rename of Linux says. `*replaced` is open if it is an
   empty directory, and `*is_same` says if it is the file itself. */
static __wasi_errno_t
check_replaced(HANDLE handle, __wasi_filetype_t kind, os_file_handle dir,
               const char *path, HANDLE *replaced, bool *is_same)
{
    __wasi_filetype_t other;
    HANDLE opened;
    __wasi_errno_t error = open_there(dir, path, 0, &opened);

    *replaced = NULL;
    *is_same = false;
    if (error != __WASI_ESUCCESS)
        return error == __WASI_ENOENT ? __WASI_ESUCCESS : error;
    error = get_kind(opened, &other, NULL);
    *is_same = is_same_file(handle, opened);
    CloseHandle(opened);
    if (error != __WASI_ESUCCESS || *is_same)
        return error;
    if (kind != __WASI_FILETYPE_DIRECTORY)
        return other == __WASI_FILETYPE_DIRECTORY ? __WASI_EISDIR
                                                  : __WASI_ESUCCESS;
    if (other != __WASI_FILETYPE_DIRECTORY)
        return __WASI_ENOTDIR;
    error = open_there(dir, path, FILE_LIST_DIRECTORY | DELETE, replaced);
    return error != __WASI_ESUCCESS ? error : check_empty(*replaced);
}

/* The older form of a rename, which does not replace the empty directory
   `replaced`. It goes to another name, and comes back if the rename fails. */
static __wasi_errno_t
rename_older(HANDLE handle, os_file_handle dir, const char *path,
             HANDLE replaced)
{
    char aside[32];
    __wasi_errno_t error;

    if (replaced != NULL) {
        snprintf(aside, sizeof(aside), ".swasm-%lx-%lx",
                 (unsigned long)GetCurrentProcessId(),
                 (unsigned long)GetCurrentThreadId());
        error = set_name(replaced, FileRenameInformation_, 0, dir, aside, NULL);
        if (error != __WASI_ESUCCESS)
            return error;
    }
    error = set_name(handle, FileRenameInformation_, RENAME_REPLACE, dir, path,
                     NULL);
    if (replaced == NULL)
        return error;
    if (error == __WASI_ESUCCESS)
        return delete_handle(replaced);
    set_name(replaced, FileRenameInformation_, 0, dir, path, NULL);
    return error;
}

__wasi_errno_t
os_renameat(os_file_handle old_handle, const char *old_path,
            os_file_handle new_handle, const char *new_path)
{
    HANDLE opened, replaced = NULL;
    NTSTATUS status = 0;
    __wasi_filetype_t kind = __WASI_FILETYPE_UNKNOWN;
    bool is_same;
    __wasi_errno_t error;

    if (strcmp(old_path, ".") == 0 || strcmp(new_path, ".") == 0)
        return __WASI_EBUSY;
    if ((error = open_there(old_handle, old_path, DELETE, &opened))
        != __WASI_ESUCCESS)
        return error;
    error = get_kind(opened, &kind, NULL);
    if (error == __WASI_ESUCCESS && kind != __WASI_FILETYPE_DIRECTORY
        && has_slash(new_path))
        error = __WASI_ENOTDIR;
    if (error == __WASI_ESUCCESS)
        error = check_replaced(opened, kind, new_handle, new_path, &replaced,
                               &is_same);
    if (error != __WASI_ESUCCESS)
        goto done;
    /* Two links to one file both stay, as on Linux */
    if (is_same && !is_same_name(old_handle, old_path, new_handle, new_path))
        goto done;

    error = set_name(opened, FileRenameInformationEx_,
                     RENAME_REPLACE | RENAME_POSIX | RENAME_IGNORE_READONLY,
                     new_handle, new_path, &status);
    if (NT_FAILED(status) && is_missing(status))
        error = rename_older(opened, new_handle, new_path, replaced);
done:
    /* A directory that goes into itself has this error on Linux whatever is
       there. The system says that it is in use or that it denies access. */
    if (error != __WASI_ESUCCESS && kind == __WASI_FILETYPE_DIRECTORY
        && is_inside(new_handle->handle, opened))
        error = __WASI_EINVAL;
    if (replaced != NULL)
        CloseHandle(replaced);
    CloseHandle(opened);
    return error;
}

__wasi_errno_t
os_lseek(os_file_handle handle, __wasi_filedelta_t offset,
         __wasi_whence_t whence, __wasi_filesize_t *new_offset)
{
    LARGE_INTEGER by = { .QuadPart = offset }, place;
    DWORD from;

    switch (whence) {
        case __WASI_WHENCE_CUR:
            from = FILE_CURRENT;
            break;
        case __WASI_WHENCE_END:
            from = FILE_END;
            break;
        case __WASI_WHENCE_SET:
            from = FILE_BEGIN;
            break;
        default:
            return __WASI_EINVAL;
    }
    if (handle->type != FILE_TYPE_DISK)
        return __WASI_ESPIPE;
    AcquireSRWLockExclusive(&handle->lock);
    BOOL ok = SetFilePointerEx(handle->handle, by, &place, from);
    __wasi_errno_t error = ok ? __WASI_ESUCCESS : last_error();
    ReleaseSRWLockExclusive(&handle->lock);
    if (ok)
        *new_offset = (__wasi_filesize_t)place.QuadPart;
    return error;
}

__wasi_errno_t
os_fadvise(os_file_handle handle, __wasi_filesize_t offset,
           __wasi_filesize_t length, __wasi_advice_t advice)
{
    (void)handle;
    (void)offset;
    (void)length;
    /* the system has nothing to tell */
    return advice <= __WASI_ADVICE_NOREUSE ? __WASI_ESUCCESS : __WASI_EINVAL;
}

__wasi_errno_t
os_isatty(os_file_handle handle)
{
    return handle->console != NULL ? __WASI_ESUCCESS : __WASI_ENOTTY;
}

/* The kind and the rights of the stdio come from the handle, as those of any
   file */

bool
os_is_stdin_handle(os_file_handle fd)
{
    (void)fd;
    return false;
}

bool
os_is_stdout_handle(os_file_handle fd)
{
    (void)fd;
    return false;
}

bool
os_is_stderr_handle(os_file_handle fd)
{
    (void)fd;
    return false;
}

static os_file_handle
convert_stdio(HANDLE raw, DWORD of_process)
{
    ACCESS_MASK rights;
    IO_STATUS_BLOCK io;
    wasi_libc_file_access_mode access = WASI_LIBC_ACCESS_MODE_READ_WRITE;

    if (raw == INVALID_HANDLE_VALUE)
        raw = GetStdHandle(of_process);
    if (raw == NULL || raw == INVALID_HANDLE_VALUE) {
        /* A program with no console: `transfer` answers as NUL does */
        return new_file(NULL, FILE_TYPE_CHAR, 0, access);
    }
    if (!NT_FAILED(NtQueryInformationFile(
            raw, &io, &rights, sizeof(rights),
            (FILE_INFORMATION_CLASS)FileAccessInformation_))) {
        bool reads = (rights & FILE_READ_DATA) != 0;
        bool writes = (rights & (FILE_WRITE_DATA | FILE_APPEND_DATA)) != 0;
        if (reads && !writes)
            access = WASI_LIBC_ACCESS_MODE_READ_ONLY;
        else if (writes && !reads)
            access = WASI_LIBC_ACCESS_MODE_WRITE_ONLY;
    }
    return new_file(raw, GetFileType(raw), 0, access);
}

os_file_handle
os_convert_stdin_handle(os_raw_file_handle raw_stdin)
{
    return convert_stdio(raw_stdin, STD_INPUT_HANDLE);
}

os_file_handle
os_convert_stdout_handle(os_raw_file_handle raw_stdout)
{
    return convert_stdio(raw_stdout, STD_OUTPUT_HANDLE);
}

os_file_handle
os_convert_stderr_handle(os_raw_file_handle raw_stderr)
{
    return convert_stdio(raw_stderr, STD_ERROR_HANDLE);
}

__wasi_errno_t
os_fdopendir(os_file_handle handle, os_dir_stream *dir_stream)
{
    os_dir_stream listed = BH_MALLOC(sizeof(*listed));

    if (listed == NULL)
        return __WASI_ENOMEM;
    memset(listed, 0, sizeof(*listed));
    listed->file = handle;
    *dir_stream = listed;
    return __WASI_ESUCCESS;
}

__wasi_errno_t
os_rewinddir(os_dir_stream dir_stream)
{
    dir_list_rewind(&dir_stream->list);
    return __WASI_ESUCCESS;
}

__wasi_errno_t
os_seekdir(os_dir_stream dir_stream, __wasi_dircookie_t position)
{
    dir_stream->list.place = position;
    return __WASI_ESUCCESS;
}

__wasi_errno_t
os_readdir(os_dir_stream dir_stream, __wasi_dirent_t *entry,
           const char **d_name)
{
    return dir_list_read(&dir_stream->list, read_entries,
                         dir_stream->file->handle, entry, d_name);
}

__wasi_errno_t
os_closedir(os_dir_stream dir_stream)
{
    __wasi_errno_t error = os_close(dir_stream->file, false);

    dir_list_free(&dir_stream->list);
    BH_FREE(dir_stream);
    return error;
}

os_dir_stream
os_get_invalid_dir_stream(void)
{
    return NULL;
}

bool
os_is_dir_stream_valid(os_dir_stream *dir_stream)
{
    return *dir_stream != NULL;
}

bool
os_is_handle_valid(os_file_handle *handle)
{
    return *handle != NULL;
}

char *
os_realpath(const char *path, char *resolved_path)
{
    /* os_open_preopendir makes it whole, with no limit on its size */
    (void)resolved_path;
    return (char *)path;
}

os_raw_file_handle
os_invalid_raw_handle(void)
{
    return INVALID_HANDLE_VALUE;
}

__wasi_errno_t
os_readable_bytes(os_file_handle handle, __wasi_filesize_t *size)
{
    LARGE_INTEGER end, place = { 0 };

    if (handle->type != FILE_TYPE_DISK)
        return __WASI_ENOTSUP;
    if (!GetFileSizeEx(handle->handle, &end)
        || !SetFilePointerEx(handle->handle, place, &place, FILE_CURRENT))
        return last_error();
    *size = place.QuadPart < end.QuadPart
                ? (__wasi_filesize_t)(end.QuadPart - place.QuadPart)
                : 0;
    return __WASI_ESUCCESS;
}

int
os_poll(os_poll_file_handle *fds, os_nfds_t nfs, int timeout)
{
    int ready = 0;

    for (os_nfds_t i = 0; i < nfs; i++) {
        fds[i].revents = 0;
        if (fds[i].fd == NULL)
            continue;
        /* A pipe and a console are not waited for. The others never wait. */
        fds[i].revents =
            fds[i].fd->type == FILE_TYPE_PIPE || fds[i].fd->console != NULL
                ? POLLNVAL
                : fds[i].events;
        ready++;
    }
    if (ready == 0 && timeout > 0)
        Sleep((DWORD)timeout);
    return ready;
}

bool
os_compare_file_handle(os_file_handle handle1, os_file_handle handle2)
{
    return handle1 == handle2;
}
