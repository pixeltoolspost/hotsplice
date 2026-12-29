// SPDX-License-Identifier: GPL-3.0-only
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(void) {
    char executable[PATH_MAX];
    uint32_t size = sizeof executable;
    if (_NSGetExecutablePath(executable, &size) != 0) {
        fputs("Hot/Splice could not locate its Terminal command. Move the app to Applications and try again.\n", stderr);
        return EXIT_FAILURE;
    }
    char script[PATH_MAX];
    int length = snprintf(script, sizeof script, "%s/../Resources/%s.sh",
                          dirname(executable), HOT_SPLICE_TERMINAL_COMMAND);
    if (length < 0 || (size_t)length >= sizeof script) {
        fputs("The Hot/Splice application path is too long. Move the app to Applications and try again.\n", stderr);
        return EXIT_FAILURE;
    }
    execl("/bin/sh", "sh", script, (char *)NULL);
    perror("Hot/Splice could not start the Terminal command");
    return EXIT_FAILURE;
}
