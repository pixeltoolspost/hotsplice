// SPDX-License-Identifier: GPL-3.0-only
#ifndef HOTSPLICE_H
#define HOTSPLICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOTSPLICE_ABI_VERSION 1u

enum hotsplice_status {
    HOTSPLICE_OK = 0,
    HOTSPLICE_INVALID_ARGUMENT = 2,
    HOTSPLICE_INPUT_REJECTED = 3,
    HOTSPLICE_DESTINATION_EXISTS = 4,
    HOTSPLICE_VERIFICATION_FAILED = 5,
    HOTSPLICE_CANCELLED = 6,
    HOTSPLICE_IO_ERROR = 7,
    HOTSPLICE_INTERNAL_ERROR = 8
};

enum hotsplice_operation {
    HOTSPLICE_INSPECT = 1,
    HOTSPLICE_PLAN = 2,
    HOTSPLICE_APPLY = 3,
    HOTSPLICE_SPLICE = 4,
    HOTSPLICE_VERIFY = 5,
    HOTSPLICE_BATCH = 6,
    HOTSPLICE_RESOLVE_TIMECODE = 7,
    HOTSPLICE_DESCRIBE = 8,
    HOTSPLICE_CHECK_DONOR = 9,
    HOTSPLICE_SPLICE_AUDIO = 10,
    HOTSPLICE_PLAN_MANY = 11,
    HOTSPLICE_SPLICE_MANY = 12
};

enum hotsplice_flag {
    HOTSPLICE_FULL_DECODE = 1,
    HOTSPLICE_NEGATIVE_SLATE_OFFSET = 2,
    HOTSPLICE_DETAILED_PROGRESS = 4,
    HOTSPLICE_AUDIO_SAMPLE_START = 8,
    HOTSPLICE_DRY_RUN = 16,
    HOTSPLICE_AUDIO_FADE = 32,
    HOTSPLICE_ACCEPT_LEVELS = 128, /* A person saw the levels_warning and wants this fix written as it is. */
    HOTSPLICE_PICTURE_CHECK = 256, /* Compare coded pictures with the decoder in picture_check. */
    HOTSPLICE_ALL_LEVELS = 512, /* Check levels on every inserted picture where a decoder is available. */
    HOTSPLICE_ARCHIVE_VERIFY = 1024, /* Verify only. master: saved plan SHA-256, patch: saved output SHA-256,
                                      * position: optional path to a JSON object mapping old source paths to copies. */
    HOTSPLICE_PSE_NOT_TESTED = 2048, /* Opt in to resetting the existing UK DPP PSE result on a picture repair. */
    HOTSPLICE_PLAN_TEXT = 1u << 20 /* Apply or plan-many from input JSON bytes instead of a path. */
};

enum hotsplice_phase {
    HOTSPLICE_PREPARING = 1,
    HOTSPLICE_WRITING = 2,
    HOTSPLICE_VERIFYING = 3,
    HOTSPLICE_PUBLISHING = 4,
    HOTSPLICE_COMPLETE = 5
};

typedef struct hotsplice_progress_v1 {
    uint32_t struct_size, abi_version, phase, reserved; /* Detail opt-in: percent times 100, or zero at phase changes. */
    uint64_t job_index, job_count;
} hotsplice_progress_v1;

typedef void (*hotsplice_progress_fn)(void *user, const hotsplice_progress_v1 *event);
typedef int (*hotsplice_cancel_fn)(void *user);

typedef struct hotsplice_request_v1 {
    uint32_t struct_size, abi_version, operation, flags;
    const char *input;   /* Inspect/describe/timecode input, plan or batch path, or comma-separated audio routes. */
    const char *master, *patch, *position, *output;
    /* For timecode, first is the slate offset magnitude. For audio, first is
     * the explicit sample start when flagged, end is the sample count or zero
     * for the default, and patch_first is the donor sample start. */
    uint64_t first, end, patch_first;
    hotsplice_progress_fn progress;
    hotsplice_cancel_fn should_cancel;
    void *user;
    uint64_t audio_fade_samples; /* Set HOTSPLICE_AUDIO_FADE to enable an explicit PCM fade. */
    /* With HOTSPLICE_PICTURE_CHECK: "apple" on a Mac, "ffmpeg" to search PATH, or the path to an FFmpeg program.
     * Hot/Splice runs that program. A request without the flag must leave this null. */
    const char *picture_check;
} hotsplice_request_v1;

typedef struct hotsplice_result_v1 {
    uint32_t struct_size, abi_version, status, reserved;
    const char *json;
    const char *message;
    const char *summary;
} hotsplice_result_v1;

/* Initialize both structs to zero and set their size and version. Request strings
 * are NUL-terminated UTF-8 and borrowed until return. Dispose the result before
 * reusing it. Callbacks run synchronously on the invoking thread and must return
 * normally. Progress events are borrowed until their callback returns. Calls are
 * independent across threads when requests, result storage and callback state
 * are independent. Use distinct destination paths and keep the process working
 * directory stable or pass absolute paths. Cancellation is cooperative and
 * cannot retract an already-published output. */
uint32_t hotsplice_abi_version(void);
int hotsplice_execute(const hotsplice_request_v1 *request, hotsplice_result_v1 *result);
void hotsplice_result_dispose(hotsplice_result_v1 *result);

#ifdef __cplusplus
}
#endif
#endif
