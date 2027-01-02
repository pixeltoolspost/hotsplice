// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "hotsplice.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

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
    std::string levels_warning; // shown in the preview
    std::string accepted_levels; // the same text after a person accepted it
    bool pse_reset_available=false;
    bool picture_check_required=false; // the guided preview must be repeated with FFmpeg
    bool pictures_unchecked=false; // the preview found pictures that Hot/Splice can't decode, with no picture check
};

struct EditorRange {
    std::string_view in,out,duration,source_in;
};

struct EditorOptions {
    EditorRange range;
    std::string_view codec,rate,raster;
    bool expects_picture() const { return !codec.empty() || !rate.empty() || !raster.empty(); }
    bool alias=false,picture_track=false;
    // The exact levels warning a person accepted in the terminal. A different warning stops again.
    std::string accepted_levels;
    std::function<void(const std::string&)> echo;
    std::function<void(const std::string&)> advisory;
    std::function<void(std::string)> plan_findings;
};

int execute_cli(const hotsplice_request_v1* request,hotsplice_result_v1* result,
                PreviewBinding* binding,const EditorOptions& editor);

struct Callbacks {
    const hotsplice_request_v1& request;
    uint64_t job_index=0,job_count=1;
    mutable uint32_t last_update=0;
    PreviewBinding* binding=nullptr;
    const EditorOptions* editor=nullptr;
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
    std::string_view editor;
};

Position parse_position(std::string_view text,bool editor);

Report inspect(const std::string& input,bool include_identity,const Callbacks& callbacks);
Report export_command(const std::string& input,const Callbacks& callbacks);
Report check_donor(const std::string& master,const std::string& donor,const Callbacks& callbacks);
Report resolve_timecode(const std::string& input,Position position,int64_t slate_offset,
                        const Callbacks& callbacks);
Report plan(const std::string& master,const std::string& donor,
                 uint64_t first,uint64_t end,uint64_t donor_first,const Callbacks& callbacks);
Report plan_many(const std::string& master,const std::string& fixes,bool fixes_are_text,
                 const char* output,Verification verification,const Callbacks& callbacks);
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
