// SPDX-License-Identifier: GPL-3.0-only
// Forbidden method, used only to prove that the trace check rejects it. Copies or clones MASTER, then
// writes a DONOR picture over the finished copy: MASTER DONOR OUTPUT copy|clone TO FROM SIZE
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <unistd.h>
int main(int argc, char** argv) {
    if (argc != 8) return 2;
    int donor = open(argv[2], O_RDONLY), out;
    size_t size = strtoull(argv[7], NULL, 10);
    char* block = malloc(size);
    if (!strcmp(argv[4], "clone")) {
        if (clonefile(argv[1], argv[3], 0)) return 1;
        out = open(argv[3], O_RDWR);
    } else {
        int master = open(argv[1], O_RDONLY);
        ssize_t count;
        out = open(argv[3], O_RDWR | O_CREAT | O_EXCL, 0600);
        while ((count = read(master, block, size)) > 0) if (write(out, block, (size_t)count) != count) return 1;
    }
    if (pread(donor, block, size, strtoll(argv[6], NULL, 10)) != (ssize_t)size) return 1;
    return pwrite(out, block, size, strtoll(argv[5], NULL, 10)) != (ssize_t)size;
}
