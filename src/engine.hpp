// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "hotsplice.h"
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace patch {
enum class Verification { SeamDecode, FullDecode };
void quiet_cli_diagnostics();

struct Failure : std::runtime_error {
    int status;
    Failure(int status,const char* message) : std::runtime_error(message),status(status) {}
};

// Internal terminal workflow. The public request ABI does not carry approval state.
struct PreviewBinding {
    std::string snapshot;
    bool matched=false;
};

int execute_guided(const hotsplice_request_v1* request,hotsplice_result_v1* result,PreviewBinding& binding);

struct Callbacks {
    const hotsplice_request_v1& request;
    uint64_t job_index=0,job_count=1;
    mutable uint32_t last_update=0;
    PreviewBinding* binding=nullptr;
    void check() const;
    void phase(hotsplice_phase phase) const;
    bool has_details() const;
    void update(hotsplice_phase phase,uint64_t done,uint64_t total) const;
};

struct Report {
    std::string json, summary;
    int status=HOTSPLICE_OK;
    std::string message{};
};

struct TimecodePosition {
    unsigned hours, minutes, seconds, frames;
    bool drop_frame;
};

struct Position {
    uint64_t frame{};
    std::optional<TimecodePosition> timecode;
};

Report inspect(const std::string& input,bool include_identity,const Callbacks& callbacks);
Report check_donor(const std::string& master,const std::string& donor,const Callbacks& callbacks);
Report resolve_timecode(const std::string& input,TimecodePosition position,int64_t slate_offset,
                        const Callbacks& callbacks);
std::string plan(const std::string& master,const std::string& donor,
                 uint64_t first,uint64_t end,uint64_t donor_first,const Callbacks& callbacks);
Report apply(const std::string& plan,const std::string& output,Verification verification,
             const Callbacks& callbacks,bool plan_is_text=false);
Report splice(const std::string& master,const std::string& donor,std::optional<Position> position,
              const std::string& output,Verification verification,
              const Callbacks& callbacks);
Report splice_audio(const hotsplice_request_v1& request,std::optional<Position> position,
                    Verification verification,const Callbacks& callbacks);
Report verify(const std::string& plan_file,const std::string& output,Verification verification,
              const Callbacks& callbacks);
}
