// SPDX-License-Identifier: GPL-3.0-only
#include <hotsplice.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct progress_state {
    int cancel_before_verify;
    int cancel_requested;
};

static void on_progress(void *user, const hotsplice_progress_v1 *event) {
    struct progress_state *state = user;
    fprintf(stderr, "phase=%u\n", (unsigned)event->phase);
    if (state->cancel_before_verify && event->phase == HOTSPLICE_VERIFYING)
        state->cancel_requested = 1;
}

static int should_cancel(void *user) {
    return ((struct progress_state *)user)->cancel_requested;
}

static int run(int argc, char **argv) {
    if ((argc != 5 && argc != 6) || (argc == 6 && strcmp(argv[5], "--cancel"))) {
        fputs("Usage: splice_c MASTER PATCH POSITION OUTPUT [--cancel]\n", stderr);
        return HOTSPLICE_INVALID_ARGUMENT;
    }
    struct progress_state state = {argc == 6, 0};
    hotsplice_request_v1 request = {0};
    request.struct_size = sizeof(request);
    request.abi_version = hotsplice_abi_version();
    request.operation = HOTSPLICE_SPLICE;
    request.master = argv[1];
    request.patch = argv[2];
    request.position = argv[3];
    request.output = argv[4];
    request.progress = on_progress;
    request.should_cancel = should_cancel;
    request.user = &state;

    hotsplice_result_v1 result = {0};
    result.struct_size = sizeof(result);
    result.abi_version = HOTSPLICE_ABI_VERSION;
    int status = hotsplice_execute(&request, &result);
    if (result.json) puts(result.json);
    if (status != HOTSPLICE_OK)
        fprintf(stderr, "%s\n", result.message ? result.message : "Hot/Splice failed");
    hotsplice_result_dispose(&result);
    return status;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide) {
    char **argv = calloc((size_t)argc, sizeof(*argv));
    if (!argv) return HOTSPLICE_INTERNAL_ERROR;
    int status = HOTSPLICE_INVALID_ARGUMENT;
    int count = 0;
    for (; count < argc; ++count) {
        int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[count], -1, NULL, 0, NULL, NULL);
        if (!size) break;
        argv[count] = malloc((size_t)size);
        if (!argv[count]) {
            status = HOTSPLICE_INTERNAL_ERROR;
            break;
        }
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide[count], -1,
                                 argv[count], size, NULL, NULL))
            break;
    }
    if (count == argc) status = run(argc, argv);
    else fputs("Could not encode the command line as UTF-8\n", stderr);
    for (int i = 0; i < argc; ++i) free(argv[i]);
    free(argv);
    return status;
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
