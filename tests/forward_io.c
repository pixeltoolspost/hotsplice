// SPDX-License-Identifier: GPL-3.0-only
// macOS interposer for measuring writes to the verified movie's staging inode.
#include <copyfile.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int stage(int fd) {
    char path[PATH_MAX];
    if (fcntl(fd, F_GETPATH, path) < 0) return 0;
    const char* leaf = strrchr(path, '/');
    return leaf && strncmp(leaf + 1, ".media-patch-", 13) == 0 &&
        strncmp(leaf + 1, ".media-patch-probe-", 19) != 0;
}

static void fail(void) {
    static const char message[] = "forward I/O trace rejected a non-append operation\n";
    write(STDERR_FILENO, message, sizeof(message)-1);
    _exit(91);
}

static int input_file(int fd) {
    static const char* names[] = {"PATCH_TEST_MASTER", "PATCH_TEST_DONOR1",
                                  "PATCH_TEST_DONOR2", "PATCH_TEST_DONOR3"};
    struct stat actual, input;
    if (fstat(fd, &actual) || !S_ISREG(actual.st_mode)) return 0;
    for (size_t i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
        const char* filename = getenv(names[i]);
        if (filename && !stat(filename, &input) && actual.st_dev == input.st_dev &&
            actual.st_ino == input.st_ino) return 1;
    }
    return 0;
}

static int checked_open(int fd, int flags) {
    if (fd >= 0 && ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) && input_file(fd))
        fail();
    return fd;
}

static int traced_open(const char* path, int flags, ...) {
    if (!(flags & O_CREAT)) return checked_open(open(path, flags), flags);
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);
    return checked_open(open(path, flags, mode), flags);
}

static int traced_openat(int dirfd, const char* path, int flags, ...) {
    if (!(flags & O_CREAT)) return checked_open(openat(dirfd, path, flags), flags);
    va_list args;
    va_start(args, flags);
    int mode = va_arg(args, int);
    va_end(args);
    return checked_open(openat(dirfd, path, flags, mode), flags);
}

static ssize_t traced_pwrite(int fd, const void* data, size_t count, off_t offset) {
    if (stage(fd) || input_file(fd)) fail();
    return pwrite(fd, data, count, offset);
}

static ssize_t traced_write(int fd, const void* data, size_t count) {
    if (input_file(fd)) fail();
    if (!stage(fd)) return write(fd, data, count);
    static struct stat identity;
    static off_t expected;
    struct stat before, after;
    if (fstat(fd, &before) || lseek(fd, 0, SEEK_CUR) != expected || before.st_size != expected)
        fail();
    if (expected && (before.st_dev != identity.st_dev || before.st_ino != identity.st_ino))
        fail();
    if (!expected) {
        identity = before;
        static const char opened[] = "forward I/O trace opened one empty stage\n";
        write(STDERR_FILENO, opened, sizeof(opened)-1);
    }
    ssize_t written = write(fd, data, count);
    if (written > 0) {
        expected += written;
        if (fstat(fd, &after) || after.st_size != expected) fail();
        // Negative control: writing the same already-delivered byte would leave
        // the final movie identical, but still violates the append-only contract.
        if (getenv("PATCH_TEST_REWRITE")) traced_pwrite(fd, data, 1, before.st_size);
    }
    return written;
}

static off_t traced_seek(int fd, off_t offset, int whence) {
    if (stage(fd) && (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY &&
        (offset != 0 || whence != SEEK_CUR)) fail();
    return lseek(fd, offset, whence);
}

static int traced_truncate(int fd, off_t size) {
    if (stage(fd) || input_file(fd)) fail();
    return ftruncate(fd, size);
}

static void* traced_mmap(void* address, size_t length, int protection, int flags, int fd, off_t offset) {
    if (fd >= 0 && (protection & PROT_WRITE) && (stage(fd) || input_file(fd))) fail();
    return mmap(address, length, protection, flags, fd, offset);
}

static int traced_clone(const char* from, const char* to, int flags) {
    fail();
    return clonefile(from, to, flags);
}

static int traced_cloneat(int fromdir, const char* from, int todir, const char* to, uint32_t flags) {
    fail();
    return clonefileat(fromdir, from, todir, to, flags);
}

static int traced_fcloneat(int from, int todir, const char* to, uint32_t flags) {
    fail();
    return fclonefileat(from, todir, to, flags);
}

static const copyfile_flags_t data_copy = COPYFILE_DATA | COPYFILE_DATA_SPARSE |
                                          COPYFILE_CLONE | COPYFILE_CLONE_FORCE;

static int traced_copy(const char* from, const char* to, copyfile_state_t state, copyfile_flags_t flags) {
    if (flags & data_copy) fail();
    return copyfile(from, to, state, flags);
}

static int traced_fcopy(int from, int to, copyfile_state_t state, copyfile_flags_t flags) {
    if (stage(to) && (flags & data_copy)) fail();
    return fcopyfile(from, to, state, flags);
}

#define INTERPOSE(replacement, original) \
    __attribute__((used)) static const struct { const void *new, *old; } \
    pair_##original __attribute__((section("__DATA,__interpose"))) = { \
        (const void*)(uintptr_t)&replacement, (const void*)(uintptr_t)&original }
INTERPOSE(traced_open, open);
INTERPOSE(traced_openat, openat);
INTERPOSE(traced_write, write);
INTERPOSE(traced_pwrite, pwrite);
INTERPOSE(traced_seek, lseek);
INTERPOSE(traced_truncate, ftruncate);
INTERPOSE(traced_mmap, mmap);
INTERPOSE(traced_clone, clonefile);
INTERPOSE(traced_cloneat, clonefileat);
INTERPOSE(traced_fcloneat, fclonefileat);
INTERPOSE(traced_copy, copyfile);
INTERPOSE(traced_fcopy, fcopyfile);
