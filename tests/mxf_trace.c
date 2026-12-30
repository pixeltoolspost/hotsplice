// SPDX-License-Identifier: GPL-3.0-only
// macOS test interposer. Logs file operations by inode to MXF_TRACE and can inject write faults with
// MXF_FAULT=corrupt:OFFSET | enospc:OFFSET | zero:OFFSET | short
#include <copyfile.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

static int trace_fd = -1;
__attribute__((constructor)) static void start(void) {
    const char* path = getenv("MXF_TRACE");
    if (path) trace_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}
static void record(const char* op, int fd, long long offset, long long count, long long extra) {
    if (trace_fd < 0) return;
    int saved = errno;
    struct stat info = {0};
    if (fd >= 0) fstat(fd, &info);
    dprintf(trace_fd, "%s %llu %lld %lld %lld %lld\n", op, (unsigned long long)info.st_ino, offset, count,
            (long long)info.st_size, extra);
    errno = saved;
}
static int staged(int fd) {
    char path[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, path) < 0) return 0;
    const char* leaf = strrchr(path, '/');
    return leaf && !strncmp(leaf + 1, ".media-patch-", 13) && strncmp(leaf + 1, ".media-patch-probe-", 19);
}
static long long position(int fd) {
    if (fcntl(fd, F_GETFL) & O_APPEND) {
        struct stat info;
        return fstat(fd, &info) ? -1 : (long long)info.st_size;
    }
    return lseek(fd, 0, SEEK_CUR);
}
static ssize_t t_write(int fd, const void* data, size_t count) {
    if (fd == trace_fd || fd < 3) return write(fd, data, count);
    const char* fault = getenv("MXF_FAULT");
    const long long at = position(fd);
    const char* colon = fault ? strchr(fault, ':') : NULL;
    const long long where = colon ? strtoll(colon + 1, NULL, 10) : -1;
    if (fault && staged(fd)) {
        if (!strcmp(fault, "short") && count > 65536) count = 65536;
        if (!strncmp(fault, "enospc", 6) && at + (long long)count > where) { errno = ENOSPC; return -1; }
        if (!strncmp(fault, "zero", 4) && at + (long long)count > where) return 0;
        if (!strncmp(fault, "corrupt", 7) && at <= where && where < at + (long long)count) {
            unsigned char* copy = malloc(count);
            if (!copy) { errno = ENOMEM; return -1; }
            memcpy(copy, data, count);
            copy[where - at] ^= 1;
            record("write", fd, at, (long long)count, 0);
            ssize_t result = write(fd, copy, count);
            free(copy);
            return result;
        }
    }
    record("write", fd, at, (long long)count, 0);
    return write(fd, data, count);
}
static ssize_t t_pwrite(int fd, const void* data, size_t count, off_t at) {
    record("pwrite", fd, at, (long long)count, 0);
    return pwrite(fd, data, count, at);
}
static ssize_t t_writev(int fd, const struct iovec* parts, int count) {
    if (fd > 2 && fd != trace_fd) record("writev", fd, position(fd), count, 0);
    return writev(fd, parts, count);
}
static ssize_t t_pwritev(int fd, const struct iovec* parts, int count, off_t at) {
    record("pwritev", fd, at, count, 0);
    return pwritev(fd, parts, count, at);
}
static int t_ftruncate(int fd, off_t size) { record("ftruncate", fd, 0, size, 0); return ftruncate(fd, size); }
static int t_truncate(const char* path, off_t size) { record("truncate", -1, 0, size, 0); return truncate(path, size); }
static off_t t_lseek(int fd, off_t offset, int whence) {
    off_t result = lseek(fd, offset, whence);
    record("lseek", fd, result, 0, whence);
    return result;
}
static void* t_mmap(void* address, size_t size, int protection, int flags, int fd, off_t offset) {
    if (fd >= 0 && (protection & PROT_WRITE) && (flags & MAP_SHARED)) record("mmap", fd, offset, (long long)size, 0);
    return mmap(address, size, protection, flags, fd, offset);
}
static int opened(int fd, int flags) {
    if (fd >= 0) record("open", fd, 0, 0, flags);
    return fd;
}
static int t_open(const char* path, int flags, ...) {
    va_list args;
    va_start(args, flags);
    int mode = flags & O_CREAT ? va_arg(args, int) : 0;
    va_end(args);
    return opened(open(path, flags, mode), flags);
}
static int t_openat(int dir, const char* path, int flags, ...) {
    va_list args;
    va_start(args, flags);
    int mode = flags & O_CREAT ? va_arg(args, int) : 0;
    va_end(args);
    return opened(openat(dir, path, flags, mode), flags);
}
static int t_fcntl(int fd, int command, ...) {
    va_list args;
    va_start(args, command);
    void* argument = va_arg(args, void*);
    va_end(args);
    if (command == F_PREALLOCATE || command == F_PUNCHHOLE || command == F_SETSIZE) record("fcntl", fd, 0, 0, command);
    return fcntl(fd, command, argument);
}
static int t_clonefile(const char* from, const char* to, uint32_t flags) {
    record("clone", -1, 0, 0, 0); return clonefile(from, to, flags); }
static int t_clonefileat(int a, const char* from, int b, const char* to, uint32_t flags) {
    record("clone", -1, 0, 0, 0); return clonefileat(a, from, b, to, flags); }
static int t_fclonefileat(int a, int b, const char* to, uint32_t flags) {
    record("clone", a, 0, 0, 0); return fclonefileat(a, b, to, flags); }
static int t_copyfile(const char* from, const char* to, copyfile_state_t state, copyfile_flags_t flags) {
    record("copyfile", -1, 0, 0, flags); return copyfile(from, to, state, flags); }
static int t_fcopyfile(int from, int to, copyfile_state_t state, copyfile_flags_t flags) {
    record("copyfile", to, 0, 0, flags); return fcopyfile(from, to, state, flags); }
static int t_rename(int a, const char* from, int b, const char* to, unsigned flags) {
    record("rename", -1, 0, 0, flags); return renameatx_np(a, from, b, to, flags); }

#define INTERPOSE(replacement, original) \
    __attribute__((used)) static const struct { const void *new, *old; } pair_##original \
    __attribute__((section("__DATA,__interpose"))) = { (const void*)(uintptr_t)&replacement, (const void*)(uintptr_t)&original }
INTERPOSE(t_write, write);
INTERPOSE(t_pwrite, pwrite);
INTERPOSE(t_writev, writev);
INTERPOSE(t_pwritev, pwritev);
INTERPOSE(t_ftruncate, ftruncate);
INTERPOSE(t_truncate, truncate);
INTERPOSE(t_lseek, lseek);
INTERPOSE(t_mmap, mmap);
INTERPOSE(t_open, open);
INTERPOSE(t_openat, openat);
INTERPOSE(t_fcntl, fcntl);
INTERPOSE(t_clonefile, clonefile);
INTERPOSE(t_clonefileat, clonefileat);
INTERPOSE(t_fclonefileat, fclonefileat);
INTERPOSE(t_copyfile, copyfile);
INTERPOSE(t_fcopyfile, fcopyfile);
INTERPOSE(t_rename, renameatx_np);
