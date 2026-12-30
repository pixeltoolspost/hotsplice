// SPDX-License-Identifier: GPL-3.0-only
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

static int candidate(int fd) {
    char path[PATH_MAX];
    if (fcntl(fd, F_GETPATH, path) < 0) return 0;
    char* leaf = strrchr(path, '/');
    return leaf && strncmp(leaf + 1, ".media-patch-", 13) == 0;
}

static ssize_t fault_write(int fd, const void* source, size_t count) {
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (!fault || !candidate(fd)) return write(fd, source, count);
    off_t pos = lseek(fd, 0, SEEK_CUR);
    if (pos == 0 && (strcmp(fault, "rename-unsupported") == 0 || strcmp(fault, "no-space") == 0))
        write(STDERR_FILENO, "test: candidate write\n", sizeof("test: candidate write\n")-1);
    if (strcmp(fault, "short") == 0 && count > 65536)
        return write(fd, source, 65536);
    if (strcmp(fault, "enospc") == 0 && pos >= 65536) {
        errno = ENOSPC;
        return -1;
    }
    if (strcmp(fault, "zero") == 0 && pos >= 65536) return 0;
    if (strcmp(fault, "stop") == 0 && pos >= 65536) raise(SIGSTOP);
    if (strcmp(fault, "corrupt") == 0) {
        const char* offset = getenv("PATCH_TEST_CORRUPT_OFFSET");
        off_t at = offset ? (off_t)strtoll(offset, NULL, 10) : -1;
        if (at >= pos && (uint64_t)(at - pos) < count) {
            unsigned char* bytes = malloc(count);
            if (!bytes) { errno = ENOMEM; return -1; }
            memcpy(bytes, source, count);
            bytes[at - pos] ^= 1;
            ssize_t result = write(fd, bytes, count);
            free(bytes);
            return result;
        }
    }
    return write(fd, source, count);
}

static int fault_fsync(int fd) {
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (fault && strcmp(fault, "race") == 0 && candidate(fd)) raise(SIGSTOP);
    if (fault && strncmp(fault, "fullsync-", 9) == 0 && candidate(fd))
        write(STDERR_FILENO, "test: fsync candidate\n", sizeof("test: fsync candidate\n")-1);
    return fsync(fd);
}

// Give the master and every other file a chosen "name=value" attribute in place
// of com.apple.provenance, which macOS adds itself and no test can set or remove.
static const char* test_attribute(int fd) {
    const char* master = getenv("PATCH_TEST_ATTRIBUTE_MASTER");
    struct stat expected, actual;
    if (!master) return NULL;
    if (stat(master, &expected) < 0 || fstat(fd, &actual) < 0) abort();
    const char* attribute = getenv(expected.st_dev == actual.st_dev && expected.st_ino == actual.st_ino
                                   ? "PATCH_TEST_MASTER_ATTRIBUTE" : "PATCH_TEST_OUTPUT_ATTRIBUTE");
    return attribute ? attribute : "";
}

static ssize_t fault_flistxattr(int fd, char* names, size_t size, int options) {
    const char* attribute = test_attribute(fd);
    if (!attribute) return flistxattr(fd, names, size, options);
    char original[65536], result[65536 + 256];
    ssize_t count = flistxattr(fd, original, sizeof original, options);
    if (count < 0) return count;
    size_t used = 0, name = strcspn(attribute, "=");
    if (name >= 256) abort();
    for (const char* item = original; item < original + count; item += strlen(item) + 1) {
        if (strcmp(item, "com.apple.provenance") == 0) continue;
        memcpy(result + used, item, strlen(item) + 1);
        used += strlen(item) + 1;
    }
    if (name) {
        memcpy(result + used, attribute, name);
        result[used + name] = 0;
        used += name + 1;
    }
    if (!names) return (ssize_t)used;
    if (size < used) { errno = ERANGE; return -1; }
    memcpy(names, result, used);
    return (ssize_t)used;
}

static ssize_t fault_fgetxattr(int fd, const char* name, void* value, size_t size, uint32_t position, int options) {
    const char* attribute = test_attribute(fd);
    size_t length = strlen(name);
    if (!attribute || strncmp(attribute, name, length) != 0 || attribute[length] != '=')
        return fgetxattr(fd, name, value, size, position, options);
    const char* chosen = attribute + length + 1;
    if (!value) return (ssize_t)strlen(chosen);
    if (size < strlen(chosen)) { errno = ERANGE; return -1; }
    memcpy(value, chosen, strlen(chosen));
    return (ssize_t)strlen(chosen);
}

#define INTERPOSE(replacement, original) \
    __attribute__((used)) static const struct { const void *new, *old; } \
    pair_##original __attribute__((section("__DATA,__interpose"))) = { \
        (const void*)(uintptr_t)&replacement, (const void*)(uintptr_t)&original }
INTERPOSE(fault_write, write);
INTERPOSE(fault_fsync, fsync);
INTERPOSE(fault_flistxattr, flistxattr);
INTERPOSE(fault_fgetxattr, fgetxattr);

#include <libavcodec/avcodec.h>
#include <dirent.h>
#include <stdio.h>

// The levels check decodes both inputs before a new file exists. Verification must wait for a finished copy.
static int finished_copy(void) {
    const char* root = getenv("PATCH_TEST_WORK");
    const char* length = getenv("PATCH_TEST_OUTPUT_BYTES");
    if (!root || !length) abort();
    DIR* dir = opendir(root);
    if (!dir) abort();
    int complete = 0, candidates = 0;
    struct dirent* item;
    while ((item = readdir(dir))) {
        if (strncmp(item->d_name, ".media-patch-", 13) != 0) continue;
        struct stat info;
        if (fstatat(dirfd(dir), item->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(info.st_mode)) {
            ++candidates;
            complete += info.st_size == (off_t)strtoll(length, NULL, 10);
        }
        if (strncmp(item->d_name, ".media-patch-stage-", 19) != 0) continue;
        int fd = openat(dirfd(dir), item->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) abort();
        DIR* staging = fdopendir(fd);
        if (!staging) abort();
        struct dirent* candidate_entry;
        while ((candidate_entry = readdir(staging))) {
            if (strncmp(candidate_entry->d_name, ".media-patch-", 13) == 0 &&
                fstatat(fd, candidate_entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISREG(info.st_mode)) {
                ++candidates;
                complete += info.st_size == (off_t)strtoll(length, NULL, 10);
            }
        }
        closedir(staging);
    }
    closedir(dir);
    if (candidates && complete != 1) abort();
    return complete;
}

static volatile int verifying;

static int fault_open_codec(AVCodecContext* ctx, const AVCodec* codec, AVDictionary** options) {
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (fault && strcmp(fault, "native-plane") == 0) {
        verifying = finished_copy();
        if (!av_codec_is_decoder(codec)) abort();
    }
    return avcodec_open2(ctx, codec, options);
}

static int fault_send_frame(AVCodecContext* ctx, const AVFrame* frame) {
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (fault && strcmp(fault, "native-plane") == 0) abort();
    return avcodec_send_frame(ctx, frame);
}

static int fault_receive_frame(AVCodecContext* ctx, AVFrame* frame) {
    int result = avcodec_receive_frame(ctx, frame);
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (result >= 0 && verifying && fault && strcmp(fault, "native-plane") == 0) {
        const char* pts = getenv("PATCH_TEST_NATIVE_PTS");
        if (!pts) abort();
        // Within a worker, each comparison decodes the reference first and
        // the candidate second. A donor reference can have a different PTS.
        static _Thread_local unsigned decoded_frames;
        if (++decoded_frames % 2 == 0 && frame->pts == strtoll(pts, NULL, 10))
            frame->data[0][0] ^= 1;
    }
    return result;
}
INTERPOSE(fault_open_codec, avcodec_open2);
INTERPOSE(fault_send_frame, avcodec_send_frame);
INTERPOSE(fault_receive_frame, avcodec_receive_frame);

#include <sys/mount.h>

static int fault_fcntl(int fd, int command, ...) {
    if (command != F_FULLFSYNC) {
        switch (command) {
        case F_GETFD:
        case F_GETFL:
        case F_GETOWN:
            return fcntl(fd, command);
        default:
            break;
        }
        va_list args;
        va_start(args, command);
        int result;
        switch (command) {
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
        case F_SETFD:
        case F_SETFL:
        case F_SETOWN:
        case F_NOCACHE:
            result = fcntl(fd, command, va_arg(args, int));
            break;
        case F_GETPATH:
            result = fcntl(fd, command, va_arg(args, char*));
            break;
        default:
            fprintf(stderr, "unhandled test fcntl command %d\n", command);
            abort();
        }
        va_end(args);
        return result;
    }
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (fault && strcmp(fault, "race") == 0 && candidate(fd)) {
        errno = ENOTSUP; // The existing fsync interposer stops just before publication.
        return -1;
    }
    if (fault && strncmp(fault, "fullsync-", 9) == 0 && candidate(fd)) {
        fputs("test: fullsync candidate\n", stderr);
        if (strcmp(fault, "fullsync-unsupported") == 0) errno = ENOTSUP;
        else if (strcmp(fault, "fullsync-eopnotsupp") == 0) errno = EOPNOTSUPP;
        else errno = EIO;
        return -1;
    }
    return fcntl(fd, command);
}

static int fault_rename(int from_fd, const char *from, int to_fd, const char *to, unsigned flags) {
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (fault && strcmp(fault, "rename-unsupported") == 0) {
        errno = ENOTSUP;
        return -1;
    }
    return renameatx_np(from_fd, from, to_fd, to, flags);
}

static int fault_statfs(int fd, struct statfs* info) {
    int result = fstatfs(fd, info);
    const char* fault = getenv("PATCH_TEST_FAULT");
    if (result == 0 && fault && strcmp(fault, "no-space") == 0)
        info->f_bavail = 0;
    if (result == 0 && fault && strcmp(fault, "space-overestimate") == 0)
        info->f_bavail = 1024 * 1024;
    return result;
}

INTERPOSE(fault_fcntl, fcntl);
INTERPOSE(fault_rename, renameatx_np);
INTERPOSE(fault_statfs, fstatfs);
