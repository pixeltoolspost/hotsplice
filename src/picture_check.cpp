// SPDX-License-Identifier: GPL-3.0-only
#include "picture_check.hpp"
#include "codecs/h26x.hpp"
#include "engine.hpp"
#include "mxf.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>

namespace patch {
namespace {
struct DecoderError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void unavailable(const std::string& reason) {
    throw Failure(HOTSPLICE_INVALID_ARGUMENT,("The picture check can't run, so nothing was started. "+reason).c_str());
}

// Only full folder paths count, so a program in the folder that holds the media is never picked up.
std::filesystem::path find_ffmpeg() {
#ifdef _WIN32
    constexpr char separator=';';
    constexpr auto program="ffmpeg.exe";
#else
    constexpr char separator=':';
    constexpr auto program="ffmpeg";
#endif
    const char* variable=std::getenv("PATH");
    const std::string folders=variable ? variable : "";
    for (size_t at=0;at<=folders.size();) {
        const auto end=std::min(folders.find(separator,at),folders.size());
        const std::filesystem::path folder(folders.substr(at,end-at));
        std::error_code error;
        if (folder.is_absolute() && std::filesystem::is_regular_file(folder/program,error)) return folder/program;
        at=end+1;
    }
    unavailable("FFmpeg isn't on this computer's PATH. Install it, or give the full path to the program.");
}

// Calls line for each line that the program prints. It returns whether the line moved the work on.
// Errors and results share one stream.
template<class Line>
int run_program(const std::string& path,const std::vector<std::string>& arguments,platform::Handle input,
                const Callbacks& callbacks,Line line) {
    platform::Program program(platform::from_utf8(path),arguments,input);
    std::string pending;
    std::array<char,16384> buffer;
    using Clock=std::chrono::steady_clock;
    constexpr int one_wait=200,closing_waits=10*1000/one_wait;
    constexpr Clock::duration longest_turn=std::chrono::milliseconds(one_wait),longest_idle=std::chrono::minutes(10);
    Clock::duration idle{};
    for (auto last=Clock::now();;) {
        callbacks.check();
        if (idle>=longest_idle) throw DecoderError("It made no progress for 10 minutes.");
        const auto count=program.read(buffer.data(),buffer.size(),one_wait);
        // No turn counts for more than one wait, so a computer that sleeps doesn't fail the check.
        const auto now=Clock::now();
        idle+=std::min(now-last,longest_turn);
        last=now;
        if (!count) continue;
        if (!*count) break;
        pending.append(buffer.data(),*count);
        size_t start=0;
        for (size_t end;(end=pending.find('\n',start))!=pending.npos;start=end+1) {
            auto text=pending.substr(start,end-start);
            if (text.ends_with('\r')) text.pop_back();
            if (line(text)) idle={};
        }
        pending.erase(0,start);
        if (pending.size()>65536) throw DecoderError("It printed a line that is too long to read.");
    }
    if (!pending.empty()) line(pending);
    std::optional<int> status;
    for (int closing=0;!status;++closing) {
        callbacks.check();
        if (closing>=closing_waits) throw DecoderError("It closed its output but kept running.");
        status=program.wait(one_wait);
    }
    // Ctrl+C reaches both programs. If this one stopped first, the job was still cancelled.
    callbacks.check();
    return *status;
}

std::string ffmpeg_version(const std::string& path,const Callbacks& callbacks) {
    constexpr std::string_view label="ffmpeg version ";
    std::string first;
    int status=0;
    try {
        status=run_program(path,{"-version"},platform::invalid_handle,callbacks,[&](const std::string& line) {
            if (first.empty()) first=line;
            return false;
        });
    } catch (const std::system_error& error) {
        unavailable("FFmpeg didn't start: "+std::string(error.what())+".");
    } catch (const DecoderError& error) {
        unavailable("This program doesn't answer like FFmpeg: "+terminal_text(path)+" "+error.what());
    }
    if (status || !first.starts_with(label)) unavailable("This program doesn't answer like FFmpeg: "+terminal_text(path));
    const auto version=first.substr(label.size());
    return terminal_text(version.substr(0,std::min<size_t>(version.find(' '),64)));
}
}

PictureCheck::PictureCheck(const Movie& master,std::span<const PictureEdit> edits,const Callbacks& callbacks)
    : applies_(master.tracks[Video].coded!=nullptr),requested_(callbacks.request.flags&HOTSPLICE_PICTURE_CHECK) {
    const auto& video=master.tracks[Video];
    if (!requested_ && !edits.empty() && master.mxf) {
        const auto format=master.mxf->d10 ? "D-10/IMX" :
            video.picture.codec==PictureCodec::AvcIntra && video.height==2160 ? "UHD AVC" : nullptr;
        if (format) {
            if (callbacks.binding) callbacks.binding->picture_check_required=true;
            unavailable(std::string(format)+" picture repairs require --picture-check ffmpeg.");
        }
    }
    if (!requested_) return;
    if (!applies_)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Hot/Splice decodes this master's pictures itself. Use --full-decode to compare every picture, "
                                                 "and leave out --picture-check.");
    const std::string_view choice=callbacks.request.picture_check;
    if (choice=="apple") {
        if (master.mxf) unavailable("Apple's decoder check reads MOV and MP4 files. Use --picture-check ffmpeg for an MXF.");
#ifdef __APPLE__
        name_="Apple's decoder";
        version_=apple_decoder_version();
#else
        unavailable("Apple's decoder is only on a Mac. Use --picture-check ffmpeg here.");
#endif
    } else {
        name_="FFmpeg";
        if (choice=="ffmpeg") path_=platform::to_utf8(find_ffmpeg());
        else if (choice.find_first_of("/\\")!=choice.npos) {
            const auto given=std::filesystem::absolute(platform::from_utf8(choice));
            std::error_code error;
            if (!std::filesystem::is_regular_file(given,error)) unavailable("There is no program at "+terminal_text(std::string(choice))+".");
            path_=platform::to_utf8(given);
        } else unavailable("Choose apple, ffmpeg, or the full path to an FFmpeg program.");
        version_=ffmpeg_version(path_,callbacks);
    }
    // One real picture shows that this decoder is here and reads this format, before anything is written.
    const auto& sample=edits.empty() ? master : *edits.front().donor;
    try {
        if (decode(sample,edits.empty() ? "master" : "fix",true,callbacks).size()!=1)
            unavailable(name_+" didn't return a picture.");
    } catch (const DecoderError& error) {
        unavailable(error.what());
    }
}

std::vector<PictureCheck::Shown> PictureCheck::run_ffmpeg(const Movie& movie,bool first_only,uint64_t expected,const Callbacks& callbacks,
                                                          uint64_t done,uint64_t total) const {
    // FFmpeg reads the file that is already open, so another file can't take its place under the same name.
    const std::string format=movie.mxf ? "mxf" : "mov";
    std::vector<std::string> arguments{"-nostdin","-hide_banner","-v","error","-xerror","-err_detect","explode","-noautorotate",
        "-f",format,"-i","fd:","-map","0:v:0","-fps_mode","passthrough"};
    if (first_only) arguments.insert(arguments.end(),{"-frames:v","1"});
    arguments.insert(arguments.end(),{"-f","framehash","-hash","sha256","pipe:1"});
    std::vector<Shown> shown;
    std::string problem;
    const auto status=run_program(path_,arguments,movie.file.fd,callbacks,[&](const std::string& line) {
        if (line.starts_with('#') || line.empty()) return false;
        // stream, decode time, display time, duration, bytes, hash
        std::array<size_t,5> commas{};
        size_t found=0;
        for (size_t at=0;found<commas.size() && (at=line.find(',',at))!=line.npos;++at) commas[found++]=at;
        const auto row=line.starts_with("0,") && found==commas.size() && line.size()>=commas[4]+65 &&
            line.find_first_not_of("0123456789abcdefABCDEFx-, ")==line.npos;
        if (!row) {
            if (problem.empty()) problem=terminal_text(line.substr(0,300));
            return false;
        }
        if (shown.size()==expected) throw DecoderError("It showed more pictures than the file holds.");
        shown.push_back({line.substr(commas[1]+1,commas[2]-commas[1]-1),line.substr(commas[3]+1)});
        if (total) callbacks.update(HOTSPLICE_VERIFYING,std::min<uint64_t>(done+shown.size(),total),total);
        return true;
    });
    if (!problem.empty()) throw DecoderError("It said: "+problem);
    if (status) throw DecoderError("It stopped with status "+std::to_string(status)+".");
    return shown;
}

std::vector<PictureCheck::Shown> PictureCheck::decode(const Movie& movie,const char* role,bool first_only,const Callbacks& callbacks,
                                                      uint64_t done,uint64_t total) const {
    const uint64_t expected=first_only ? 1 : movie.tracks[Video].visible_samples();
    std::vector<Shown> shown;
    try {
#ifdef __APPLE__
        if (path_.empty()) {
            for (auto& hash:apple_picture_hashes(movie,first_only,callbacks,done,total)) shown.push_back({{},std::move(hash)});
        } else
#endif
            shown=run_ffmpeg(movie,first_only,expected,callbacks,done,total);
    } catch (const Failure&) {
        throw;
    } catch (const std::runtime_error& error) {
        throw DecoderError(name_+" couldn't decode the "+role+". "+error.what());
    }
    if (shown.size()!=expected)
        throw DecoderError(name_+" showed "+std::to_string(shown.size())+" of the "+std::to_string(expected)+" pictures in the "+role+".");
    return shown;
}

void PictureCheck::compare(const Movie& master,std::span<const PictureEdit> edits,const Movie& output,const Callbacks& callbacks) {
    if (!requested_) return;
    const auto fail=[](const std::string& reason) {
        throw Failure(HOTSPLICE_VERIFICATION_FAILED,("The picture check failed. "+reason).c_str());
    };
    try {
        std::map<const Movie*,std::vector<Shown>> fixes;
        for (const auto& edit:edits) fixes[edit.donor];
        const uint64_t length=master.tracks[Video].visible_samples();
        uint64_t total=2*length,done=0;
        for (const auto& [fix,_]:fixes) total+=fix->tracks[Video].visible_samples();
        const auto show=[&](const Movie& movie,const char* role) {
            auto pictures=decode(movie,role,false,callbacks,done,total);
            done+=pictures.size();
            return pictures;
        };
        const auto original=show(master,"master");
        for (auto& [fix,pictures]:fixes) pictures=show(*fix,"fix");
        const auto made=show(output,"new movie");
        if (made.size()!=original.size()) fail("The new movie shows a different number of pictures.");
        for (uint64_t frame=0;frame<length;++frame) {
            const auto edit=std::ranges::find_if(edits,[&](const PictureEdit& item) { return item.displayed.uses_donor(frame); });
            const bool replaced=edit!=edits.end();
            const auto source=replaced ? edit->displayed.donor_first+frame-edit->displayed.first : frame;
            const auto& pictures=replaced ? fixes.at(edit->donor) : original;
            if (source>=pictures.size() || made[frame].picture!=pictures[source].picture)
                fail("With "+name_+" ("+version_+"), frame "+std::to_string(frame)+" of the new movie doesn't look like "+
                     (replaced ? "frame "+std::to_string(source)+" of the fix." : "the same frame of the master."));
            if (made[frame].time!=original[frame].time) fail("Frame "+std::to_string(frame)+" is shown at a different time.");
        }
        master.file.unchanged();
        for (const auto& [fix,_]:fixes) fix->file.unchanged();
        output.file.unchanged();
        pictures_=length;
    } catch (const DecoderError& error) {
        fail(error.what());
    }
}
}
