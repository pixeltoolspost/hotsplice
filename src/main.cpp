// SPDX-License-Identifier: GPL-3.0-only
#include "hotsplice.h"
#include "engine.hpp"
#include "platform.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <json-c/json.h>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
constexpr std::string_view command_name=MEDIA_PATCH_CLI_NAME;
constexpr std::string_view issue_line="Bugs and ideas: https://github.com/pixeltoolspost/hotsplice/issues/new/choose";
constexpr const char* author_credit="Developed by Jason Bowdach. Published by PixelTools.";
constexpr const char* as_is_notice=
    "Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. "
    "Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery.";
constexpr std::string_view full_notice_line="Full notice, codecs, patents and trademarks: https://github.com/pixeltoolspost/hotsplice/blob/main/NOTICE";
constexpr const char* repair_notice="Earlier QC results, such as photosensitivity or loudness tests, and any sidecar checksum no longer describe the new file.";
constexpr std::string_view delivery_advice=
    "Watch and listen to both joins, then check the new file in your own editing and QC tools before delivery.\n";

bool terminal(FILE* stream) {
#ifdef _WIN32
    return _isatty(_fileno(stream))!=0;
#else
    return isatty(fileno(stream))!=0;
#endif
}

static uint64_t index(std::string_view text) {
    uint64_t n{};
    auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),n);
    if(error!=std::errc{} || end!=text.data()+text.size())
        throw std::runtime_error("Frame and sample indices must be unsigned decimal integers.");
    return n;
}

void examples(std::ostream& out) {
    out<<"Examples\n"
       <<"  "<<command_name<<" describe master.mov\n"
       <<"  "<<command_name<<" -i master.mov -patch fix.mov -at 01:00:03:00 corrected.mov\n"
       <<"  "<<command_name<<" -i master.mov -audio dialogue-fix.wav -map-a 1.1=1.1 -at-sample 144000 corrected-audio.mov\n";
}

void usage(std::ostream& out) {
    out<<"Hot/Splice\u2122 (by PixelTools)\n"
       <<"Usage\n"
       <<"  "<<command_name<<" -i MASTER -patch DONOR [-at POSITION] OUTPUT\n"
       <<"  "<<command_name<<" -i MASTER -audio DONOR [-map-a DEST=SOURCE] [-at POSITION | -at-sample N] [--fade SAMPLES] OUTPUT\n"
       <<"  "<<command_name<<" describe INPUT\n"
       <<"  "<<command_name<<" check-donor MASTER DONOR\n"
       <<"  "<<command_name<<" timecode INPUT LABEL [--slate-offset FRAMES]\n"
       <<"  "<<command_name<<" plan [--all-levels] MASTER DONOR FIRST END DONOR_FIRST\n"
       <<"  "<<command_name<<" plan-many [--all-levels] MASTER FIXES.json\n"
       <<"  "<<command_name<<" splice-many [--full-decode] [--accept-levels] MASTER FIXES.json OUTPUT\n"
       <<"  "<<command_name<<" apply [--full-decode] [--accept-levels] PLAN OUTPUT\n"
       <<"  "<<command_name<<" verify [--full-decode] [--archive PLAN_SHA256 OUTPUT_SHA256] PLAN OUTPUT\n"
       <<"  "<<command_name<<" batch [--full-decode] SPLICE_LIST.json\n"
       <<"\nAdd --json for a result on stdout and JSON progress events on stderr.\n"
       <<"Add --dry-run to preview a patch without writing any files.\n"
       <<"Add --progress for time estimates or --verbose for technical details.\n"
       <<"Provided as is, without warranty. Use about for the version, license and notices.\n"
       <<"Use COMMAND --help for examples and options for a specific job.\n"
       <<"POSITION is a zero-based frame or a timecode using the master's rate and drop-frame mode.\n"
       <<"Run "<<command_name<<" help shorthand for keypad timecode, marks and audio maps.\n"
       <<"Use three frame digits for timecode at 100 fps or higher.\n"
       <<"A positive slate offset moves the resolved position later.\n\n";
    examples(out);
    out<<'\n'<<issue_line<<'\n';
}

struct CommandHelp { std::string_view name,usage,description,example; };
constexpr CommandHelp help_entries[]{
    {"about","","Show the version and license notice.","about"},
    {"inspect","INPUT","Show the media format, timecode and tracks. With --json, include the input identity.","inspect master.mov"},
    {"describe","INPUT [--expect-codec NAME] [--expect-rate RATE] [--expect-raster NAME]","Show the media format, timecode and tracks. Optionally check picture delivery settings.","describe master.mov"},
    {"export-command","MASTER","Print a suggested FFmpeg command for a supported master.","export-command master.mov"},
    {"check-donor","MASTER DONOR","Check whether the donor can replace pictures in this master.","check-donor master.mov fix.mov"},
    {"timecode","INPUT LABEL [--slate-offset FRAMES]","Resolve a covered timecode label to a zero-based frame.","timecode master.mov 01:00:03:00 --slate-offset -2"},
    {"plan","[--all-levels] MASTER DONOR FIRST END DONOR_FIRST","Create a picture plan. FIRST and DONOR_FIRST are included. END is excluded.","plan master.mov fix.mov 72 96 0 > patch.json"},
    {"plan-many","[--all-levels] MASTER FIXES.json","Check a list of 2 to 32 picture and sound fixes and create one saved plan.","plan-many master.mov fixes.json > repairs.json"},
    {"splice-many","MASTER FIXES.json OUTPUT","Make 2 to 32 picture and sound fixes from a list and write one new master. Use --dry-run to preview.","splice-many --dry-run master.mov fixes.json corrected.mov"},
    {"apply","PLAN OUTPUT","Write and verify a saved plan. Use --dry-run to preview it.","apply patch.json corrected.mov"},
    {"verify","[--archive PLAN_SHA256 OUTPUT_SHA256] [--source-map MAP.json] PLAN OUTPUT","Check an existing movie against a saved plan.","verify --full-decode patch.json corrected.mov"},
    {"batch","LIST.json","Apply jobs in order. Each job needs master, patch, at, and output. Use --dry-run to preview the jobs.","batch --dry-run jobs.json"},
    {"splice","-i MASTER -patch DONOR [-at POSITION] OUTPUT","Replace pictures. Use --dry-run to preview. If the picture counts match, -at defaults to frame zero.","splice -i master.mov -patch fix.mov -at 72 corrected.mov"},
    {"audio","-i MASTER -audio DONOR [-map-a DEST=SOURCE] [-at POSITION | -at-sample N] [--fade SAMPLES] OUTPUT","Insert a short PCM WAV or MOV fix into the master. Use -from-sample for a donor offset, -samples for length, or -at bext for Broadcast WAVE placement. Use --fade to blend the edges of an integer PCM fix and --dry-run to preview.","audio -i master.mov -audio dialogue-fix.wav -map-a 1.1=1.1 -at 01:00:03:00 corrected.mov"},
};

std::string command_error(std::string_view word) {
    std::string message="Unknown command or option "+std::string(word)+".";
    constexpr std::string_view options[]{"--json","--help","--version","--progress","--verbose","--dry-run","--full-decode","--picture-check","--accept-levels","--all-levels","--archive","--source-map","--pse-not-tested",
        "--slate-offset","-i","-patch","-audio","-at","-at-sample","-from-sample","-samples","-map-a","--fade",
        "--at","--map","--in","--out","--duration","--source-in","--track","--expect-codec","--expect-rate","--expect-raster"};
    size_t closest=3;
    std::string_view suggestion;
    const auto consider=[&](std::string_view candidate) {
        if (word.size()>candidate.size()+2 || candidate.size()>word.size()+2) return;
        std::vector<size_t> distances(candidate.size()+1);
        std::iota(distances.begin(),distances.end(),0);
        for (const auto character:word) {
            auto diagonal=distances[0]++;
            for (size_t col=1;col<distances.size();++col) {
                const auto up=distances[col];
                distances[col]=std::min({up+1,distances[col-1]+1,diagonal+(character!=candidate[col-1])});
                diagonal=up;
            }
        }
        if (distances.back()<closest) {
            closest=distances.back();
            suggestion=candidate;
        }
    };
    if (word.starts_with('-')) for (const auto option:options) consider(option);
    else for (const auto& help:help_entries) consider(help.name);
    const auto command=std::string(command_name);
    if (!closest && word.starts_with('-'))
        return std::string(word)+" doesn't work with this command. Run "+command+" --help to see where it belongs. "
               "Picture and sound fixes are separate runs.";
    if (!closest) return "Put "+std::string(word)+" first, as in "+command+" "+std::string(word)+". Its options go after it.";
    if (!suggestion.empty()) return message+" Did you mean "+std::string(suggestion)+"?";
    if (word.starts_with('-')) message+=" If this is a file name, put ./ in front of it.";
    return message+" Run "+std::string(command_name)+" --help for examples.";
}

constexpr std::pair<std::string_view,std::string_view> command_aliases[]{
    {"tc","timecode"},{"desc","describe"},{"check","check-donor"},
    {"patch","splice"},{"overwrite","splice"},{"drop-in","splice"},{"punch-in","audio"}
};

std::string_view canonical_command(std::string_view name) {
    for (const auto& [alias,command]:command_aliases)
        if (name==alias) return command;
    return name;
}

std::string help_text(std::string_view name) {
    std::ostringstream out;
    name=canonical_command(name);
    if (name.empty()) usage(out);
    else if (name=="shorthand") {
        out<<"Editor shorthand\n"
           <<"  Below 100 fps, tc:1000300 or tc:1.03. uses the linked clock. A period enters two zeros.\n"
           <<"  At 100 fps and above, enter exactly nine keypad digits (HHMMSSFFF) or a full timecode label.\n"
           <<"  Use df: or ndf: to require that clock mode. Quote labels with a semicolon.\n"
           <<"  Bare 72 and 72f are frame 72. Use head, tail, head+12 or 01:00:03:00-1:00.\n"
           <<"  Use 2s only when elapsed seconds land on a whole frame.\n"
           <<"  Use 35mm4p:12ft8f for 35 mm 4-perf footage at 24 fps.\n"
           <<"  Use --in 72 --out 95 or --in 72 --duration 24f. Out is inclusive.\n"
           <<"  Use --source-in 2 for two frames of leading donor handles.\n"
           <<"  For PCM maps, use A2.L=A1.L, A2.LR=A1.LR or A1-A4=A1-A4.\n"
           <<"  Speaker names and layouts require declared channel labels.\n"
           <<"  Commands: tc, desc, check, patch, overwrite, drop-in and punch-in.\n"
           <<"  Use describe --expect-codec, --expect-rate or --expect-raster to check delivery settings.\n"
           <<"  See docs/SHORTHAND.md for all forms and examples.\n";
    } else {
        const auto it=std::find_if(std::begin(help_entries),std::end(help_entries),
                                   [name](const auto& entry) { return entry.name==name; });
        if (it==std::end(help_entries)) throw std::runtime_error(command_error(name));
        out<<"Usage\n  "<<command_name<<' '<<it->name<<' '<<it->usage<<'\n';
        if (name=="plan")
            out<<"  "<<command_name<<" plan MASTER DONOR --in POSITION (--out POSITION | --duration COUNT) [--source-in POSITION]\n";
        if (name=="splice")
            out<<"  "<<command_name<<" splice -i MASTER -patch DONOR --in POSITION (--out POSITION | --duration COUNT) [--source-in POSITION] OUTPUT\n";
        out<<'\n'<<it->description<<'\n';
        if (name=="splice" || name=="audio" || name=="plan" || name=="timecode")
            out<<"Run "<<command_name<<" help shorthand for editor entry and aliases.\n";
        if (name=="splice" || name=="splice-many" || name=="apply")
            out<<"Hot/Splice stops when the levels of a picture fix look wrong. Add --accept-levels to keep them.\n";
        if (name=="plan" || name=="plan-many" || name=="splice" || name=="splice-many" || name=="apply" || name=="batch")
            out<<"Use --all-levels to check every inserted picture in longer fixes when Hot/Splice can decode them.\n";
        if (name=="plan" || name=="plan-many" || name=="splice" || name=="splice-many" || name=="batch")
            out<<"Use --pse-not-tested to mark the UK DPP PSE result Not tested after a picture repair. Hot/Splice never runs a PSE test.\n";
        if (name=="verify")
            out<<"For archive copies, use --archive PLAN_SHA256 OUTPUT_SHA256 with saved checksums. Add --source-map MAP.json to remap input paths.\n";
        if (name=="splice" || name=="splice-many" || name=="audio" || name=="apply" || name=="verify" || name=="batch")
            out<<"Use --full-decode to compare every picture and --progress for estimates. Press Ctrl+C to cancel.\n";
        if (name=="splice" || name=="splice-many" || name=="apply" || name=="verify" || name=="batch")
            out<<"Hot/Splice can't decode H.264, H.265, XDCAM, AVC-Intra or JPEG 2000. For those masters, add\n"
                 "--picture-check ffmpeg to compare every picture with the FFmpeg on this computer. On a Mac,\n"
                 "--picture-check apple does the same for MOV and MP4. D-10/IMX and UHD AVC picture repairs\n"
                 "require --picture-check ffmpeg when writing or verifying a file.\n";
        out<<"Use --json for machine-readable results and progress.\n\nExample\n  "<<command_name<<' '<<it->example<<'\n';
    }
    return out.str();
}

struct ApplyOptions {
    uint32_t flags=0;
    const char* picture_check=nullptr;
    const char *plan_hash=nullptr,*output_hash=nullptr,*source_map=nullptr;
    bool verify_only=false;

    // Takes the option at argv[i], and its value if it has one. Positions from end on aren't options.
    bool accept(const char* const* argv,int end,int& i) {
        const std::string_view arg=argv[i];
        if (arg=="--picture-check") {
            if (picture_check) throw std::runtime_error("duplicate --picture-check");
            if (i+1>=end || !*argv[i+1] || *argv[i+1]=='-')
                throw std::runtime_error("Name a decoder after --picture-check: apple, ffmpeg, or the full path to an FFmpeg program.");
            picture_check=argv[++i];
            flags|=HOTSPLICE_PICTURE_CHECK;
            return true;
        }
        if (arg=="--full-decode") {
            if (flags & HOTSPLICE_FULL_DECODE)
                throw std::runtime_error("duplicate --full-decode");
            flags|=HOTSPLICE_FULL_DECODE;
            return true;
        }
        if (arg=="--all-levels") {
            if (flags&HOTSPLICE_ALL_LEVELS) throw std::runtime_error("duplicate --all-levels");
            flags|=HOTSPLICE_ALL_LEVELS;
            return true;
        }
        if (verify_only && arg=="--archive") {
            if (plan_hash || i+2>=end) throw std::runtime_error("Use --archive once, followed by the saved plan and output SHA-256 digests.");
            plan_hash=argv[++i];
            output_hash=argv[++i];
            flags|=HOTSPLICE_ARCHIVE_VERIFY;
            return true;
        }
        if (verify_only && arg=="--source-map") {
            if (source_map || i+1>=end) throw std::runtime_error("Name one JSON source map after --source-map.");
            source_map=argv[++i];
            return true;
        }
        if (arg=="--accept-levels") {
            flags|=HOTSPLICE_ACCEPT_LEVELS;
            return true;
        }
        return false;
    }
};

bool range_option(std::string_view arg,std::string_view value,patch::EditorRange& range) {
    std::string_view* field=nullptr;
    if (arg=="--in" || arg=="--record-in" || arg=="--mark-in") field=&range.in;
    else if (arg=="--out" || arg=="--record-out" || arg=="--mark-out") field=&range.out;
    else if (arg=="--duration" || arg=="--dur") field=&range.duration;
    else if (arg=="--source-in" || arg=="--donor-in") field=&range.source_in;
    if (!field) return false;
    if (!field->empty() || value.empty()) throw std::runtime_error("Enter one value for "+std::string(arg)+".");
    *field=value;
    return true;
}

void check_range(const patch::EditorRange& range) {
    if (range.in.empty() || range.out.empty()==range.duration.empty())
        throw std::runtime_error("Enter --in and exactly one of --out or --duration.");
}

void check_output_name(std::string_view output) {
    if (output.size()>1 && output.starts_with('-'))
        throw std::runtime_error("Put the name of the new movie last. If the name starts with a dash, write it as ./"+
                                 std::string(output)+".");
}

void picture_track(std::string_view value,patch::EditorOptions& editor) {
    if (editor.picture_track || value!="V1")
        throw std::runtime_error("Use --track V1 once for the movie's sole picture track.");
    editor.picture_track=true;
}

void parse_splice(int argc,const char* const* argv,hotsplice_request_v1& request,patch::EditorOptions& editor) {
    const char *master=nullptr,*donor=nullptr,*at=nullptr;
    ApplyOptions options;
    auto take=[&](const char*& target,std::string_view option,int& i) {
        if (target) throw std::runtime_error("duplicate "+std::string(option));
        if (i+1>=argc-1 || std::string_view(argv[i+1]).empty())
            throw std::runtime_error("Enter a value for "+std::string(option)+" and put the name of the new movie last.");
        target=argv[++i];
    };
    for (int i=1;i<argc-1;++i) {
        std::string_view arg=argv[i];
        if (arg=="-i") take(master,arg,i);
        else if (arg=="-patch") take(donor,arg,i);
        else if (arg=="-at" || arg=="--at") {
            take(at,"-at",i);
            editor.alias|=arg=="--at";
        } else if (arg=="--track") {
            const char* value=nullptr;
            take(value,arg,i);
            picture_track(value,editor);
        } else if (i+1<argc-1 && range_option(arg,argv[i+1],editor.range)) ++i;
        else if (!options.accept(argv,argc-1,i)) throw std::runtime_error(command_error(arg));
    }
    std::string_view output=argv[argc-1];
    check_output_name(output);
    if (!master || !donor || output.empty())
        throw std::runtime_error("Enter a master with -i, a donor with -patch, and a new output path. Run hotsplice splice --help for an example.");
    const auto& marks=editor.range;
    if (!marks.in.empty() || !marks.out.empty() || !marks.duration.empty() || !marks.source_in.empty()) {
        if (at) throw std::runtime_error("Choose -at or a marked range.");
        check_range(marks);
    }
    request.operation=HOTSPLICE_SPLICE;
    request.master=master;
    request.patch=donor;
    request.position=at;
    request.output=argv[argc-1];
    request.flags=options.flags;
    request.picture_check=options.picture_check;
}

void parse_audio(int argc,const char* const* argv,hotsplice_request_v1& request,std::string& routes,
                 patch::EditorOptions& editor) {
    enum Option { Master,Donor,Position,SampleStart,DonorStart,Count,Route,Fade };
    const std::pair<std::string_view,Option> names[]{
        {"-i",Master},{"-audio",Donor},{"-at",Position},{"--at",Position},{"-at-sample",SampleStart},
        {"-from-sample",DonorStart},{"-samples",Count},{"-map-a",Route},{"--map",Route},
        {"--fade",Fade},{"-xfade-samples",Fade}
    };
    std::bitset<8> used;
    ApplyOptions options;
    for (int i=1;i<argc-1;++i) {
        const std::string_view arg=argv[i];
        if (options.accept(argv,argc-1,i)) continue;
        const auto found=std::find_if(std::begin(names),std::end(names),[&](const auto& name) { return name.first==arg; });
        if (found==std::end(names)) throw std::runtime_error(command_error(arg));
        const auto option=found->second;
        editor.alias|=arg=="--at" || arg=="--map";
        if (used.test(option) && option!=Route) throw std::runtime_error("Use "+std::string(arg)+" only once.");
        if (i+1>=argc-1 || !*argv[i+1])
            throw std::runtime_error("Enter a value for "+std::string(arg)+" and put the name of the new movie last.");
        const auto* value=argv[++i];
        used.set(option);
        switch (option) {
        case Master: request.master=value; break;
        case Donor: request.patch=value; break;
        case Position: request.position=value; break;
        case SampleStart: request.first=index(value); break;
        case DonorStart: request.patch_first=index(value); break;
        case Count:
            request.end=index(value);
            if (!request.end) throw std::runtime_error("Enter a positive sample count.");
            break;
        case Route:
            if (!routes.empty()) routes+=',';
            routes+=value;
            break;
        case Fade:
            request.audio_fade_samples=index(value);
            if (request.audio_fade_samples<2) throw std::runtime_error("Choose a fade of at least two samples.");
            break;
        }
    }
    if (used.test(Position) && used.test(SampleStart))
        throw std::runtime_error("Choose one audio start using -at or -at-sample.");
    const std::string_view output=argv[argc-1];
    check_output_name(output);
    if (!request.master || !request.patch || output.empty())
        throw std::runtime_error("Enter a master with -i, a donor with -audio, and a new output path.");
    request.operation=HOTSPLICE_SPLICE_AUDIO;
    request.output=argv[argc-1];
    request.input=routes.c_str();
    request.flags=options.flags;
    request.picture_check=options.picture_check;
    if (used.test(SampleStart)) request.flags|=HOTSPLICE_AUDIO_SAMPLE_START;
    if (used.test(Fade)) request.flags|=HOTSPLICE_AUDIO_FADE;
}

void parse_picture_expectations(int argc,const char* const* argv,patch::EditorOptions& editor) {
    for (int i=3;i<argc;i+=2) {
        const std::string_view option=argv[i];
        std::string_view* field=nullptr;
        if (option=="--expect-codec") field=&editor.codec;
        else if (option=="--expect-rate") field=&editor.rate;
        else if (option=="--expect-raster") field=&editor.raster;
        else throw std::runtime_error(command_error(option));
        if (i+1>=argc || !*argv[i+1] || !field->empty())
            throw std::runtime_error("Enter one value for "+std::string(option)+".");
        *field=argv[i+1];
    }
}

void parse_timecode(int argc,const char* const* argv,hotsplice_request_v1& request) {
    const bool offset_option=argc>=5 && std::string_view(argv[4])=="--slate-offset";
    if (argc>=5 && !offset_option)
        throw std::runtime_error(command_error(argv[4]));
    if (argc!=4 && !(argc==6 && offset_option))
        throw std::runtime_error("Enter a movie and timecode label. See --help for examples.");
    request.operation=HOTSPLICE_RESOLVE_TIMECODE;
    request.input=argv[2];
    request.position=argv[3];
    if (argc==4) return;
    std::string_view text=argv[5];
    if (text.ends_with('f')) text.remove_suffix(1);
    if (text.starts_with('+')) {
        text.remove_prefix(1);
        if (text.starts_with('-')) throw std::runtime_error("Enter one sign for the slate offset.");
    }
    int64_t offset{};
    auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),offset);
    if (error!=std::errc{} || end!=text.data()+text.size() || offset>UINT32_MAX || offset<-int64_t(UINT32_MAX))
        throw std::runtime_error("Enter the slate offset as a whole number of frames.");
    if (offset<0) request.flags|=HOTSPLICE_NEGATIVE_SLATE_OFFSET;
    request.first=uint64_t(offset<0 ? -offset : offset);
}
}

namespace {
volatile std::sig_atomic_t interrupted=0;
void interrupt(int) { interrupted=1; }
void operation_signals(void (*handler)(int)) {
    std::signal(SIGINT,handler);
#ifndef _WIN32
    std::signal(SIGHUP,handler);
    std::signal(SIGTERM,handler);
#endif
}
int cancellation(void*) { return interrupted!=0; }

// The length of a valid UTF-8 character, or zero.
size_t utf8_length(const unsigned char* text) {
    const auto lead=text[0];
    if (lead<0x80) return 1;
    const size_t length=lead>=0xc2 && lead<0xe0 ? 2 : lead>=0xe0 && lead<0xf0 ? 3 : lead>=0xf0 && lead<0xf5 ? 4 : 0;
    for (size_t i=1;i<length;++i) if ((text[i]&0xc0)!=0x80) return 0;
    if ((lead==0xe0 && text[1]<0xa0) || (lead==0xed && text[1]>0x9f) ||
        (lead==0xf0 && text[1]<0x90) || (lead==0xf4 && text[1]>0x8f)) return 0;
    return length;
}

std::string quote(const char* text) {
    if (!text) return "null";
    constexpr char hex[]="0123456789abcdef";
    std::string json=R"(")";
    for (auto* p=reinterpret_cast<const unsigned char*>(text);*p;++p) {
        if (*p=='"' || *p=='\\') {
            json+='\\';
            json+=char(*p);
        } else if (*p<0x20) {
            json+="\\u00";
            json+=hex[*p>>4];
            json+=hex[*p&15];
        } else if (const auto length=utf8_length(p)) {
            json.append(reinterpret_cast<const char*>(p),length);
            p+=length-1;
        } else json+="\\ufffd"; // A file name can hold bytes that JSON can't.
    }
    json+='"';
    return json;
}

struct ProgressDisplay {
    using Clock=std::chrono::steady_clock;
    bool json{},interactive{};
    Clock::time_point started{},last_print{};
    size_t line_width{};

    static void update(void* user,const hotsplice_progress_v1* event) {
        static_cast<ProgressDisplay*>(user)->show(*event);
    }

    void clear() {
        if (interactive && line_width) {
            std::cerr<<'\r'<<std::string(line_width,' ')<<'\r';
            line_width=0;
        }
    }

    void show(const hotsplice_progress_v1& event) {
        const auto now=Clock::now();
        if (!event.reserved) started=now;
        if (event.reserved && event.reserved<10000 && now-last_print<std::chrono::milliseconds(200)) return;
        last_print=now;
        const auto elapsed=std::chrono::duration<double>(now-started).count();
        const auto seconds=event.reserved && elapsed>=0.5 ?
            uint64_t(elapsed*(10000-event.reserved)/event.reserved+0.5) : 0;
        if (json) {
            std::cerr<<"{\"event\":\"progress\",\"phase\":"<<event.phase
                     <<",\"job_index\":"<<event.job_index<<",\"job_count\":"<<event.job_count;
            if (event.reserved) std::cerr<<",\"percent\":"<<event.reserved/100;
            if (seconds) std::cerr<<",\"seconds_remaining\":"<<seconds;
            std::cerr<<"}\n";
            return;
        }
        if (event.phase==HOTSPLICE_COMPLETE) {
            clear();
            return;
        }
        const char* labels[]={"Preparing inputs","Writing the new master","Verifying the movie","Publishing the file"};
        if (event.phase<HOTSPLICE_PREPARING || event.phase>HOTSPLICE_PUBLISHING) return;
        std::string line=labels[event.phase-HOTSPLICE_PREPARING];
        if (event.job_count>1) line+=" ("+std::to_string(event.job_index+1)+" of "+std::to_string(event.job_count)+")";
        if (event.reserved) line+="  "+std::to_string(event.reserved/100)+"%";
        if (seconds) line+="  About "+std::to_string(seconds)+"s left";
        clear();
        std::cerr<<line;
        if (interactive) line_width=line.size();
        else std::cerr<<'\n';
    }
};

bool writes_or_verifies(uint32_t operation) {
    return operation==HOTSPLICE_APPLY || operation==HOTSPLICE_SPLICE ||
           operation==HOTSPLICE_VERIFY || operation==HOTSPLICE_BATCH || operation==HOTSPLICE_SPLICE_AUDIO ||
           operation==HOTSPLICE_SPLICE_MANY;
}

std::string json_text(json_object* object,const char* name) {
    json_object* value{};
    return json_object_object_get_ex(object,name,&value) ? json_object_get_string(value) : "";
}

// Nothing for masters that Hot/Splice decodes itself.
std::string picture_check_status(json_object* receipt) {
    json_object* check{};
    return receipt && json_object_object_get_ex(receipt,"picture_check",&check) ? json_text(check,"status") : "";
}

std::string picture_check_line(const char* text) {
    const std::unique_ptr<json_object,decltype(&json_object_put)> receipt(text ? json_tokener_parse(text) : nullptr,json_object_put);
    json_object *jobs{},*check{};
    if (receipt && json_object_object_get_ex(receipt.get(),"jobs",&jobs)) {
        std::string found;
        for (size_t i=0;i<json_object_array_length(jobs);++i) {
            const auto status=picture_check_status(json_object_array_get_idx(jobs,i));
            if (!status.empty()) found=status;
        }
        // One setting covers the whole batch.
        if (found=="checked") return "Picture check passed for every job. Every picture matches its master or its fix.\n";
        return found.empty() ? "" : "Picture check: not done. No decoder has looked at the pictures Hot/Splice can't decode.\n";
    }
    const auto status=picture_check_status(receipt.get());
    if (status=="not_checked") return "Picture check: not done. No decoder has looked at these pictures.\n";
    if (status!="checked") return {};
    json_object_object_get_ex(receipt.get(),"picture_check",&check);
    return "Picture check passed. "+json_text(check,"decoder")+" ("+json_text(check,"version")+") decoded all "+
           json_text(check,"pictures")+" pictures, and each one matches the master or the fix.\n";
}

std::string levels_line(json_object* receipt) {
    json_object* check{};
    if (!receipt || !json_object_object_get_ex(receipt,"levels_check",&check)) return {};
    return "Levels check examined "+json_text(check,"checked")+" of "+json_text(check,"inserted")+" inserted pictures.\n";
}

void print_broadcast_notes(json_object* report) {
    if (!report) return;
    json_object *label{},*warnings{};
    if (json_object_object_get_ex(report,"broadcast_label",&label)) std::cerr<<json_object_get_string(label)<<'\n';
    if (json_object_object_get_ex(report,"broadcast_warnings",&warnings))
        for (size_t i=0;i<json_object_array_length(warnings);++i)
            std::cerr<<"Warning: "<<json_object_get_string(json_object_array_get_idx(warnings,i))<<'\n';
}

void print_output_md5(json_object* receipt) {
    if (!receipt) return;
    const auto md5=json_text(receipt,"output_md5");
    if (!md5.empty()) std::cerr<<"Output MD5 "<<md5<<'\n';
}

void plain_completion(const hotsplice_request_v1& request,const char* receipt) {
    if (request.operation==HOTSPLICE_SPLICE_AUDIO) {
        auto* report=receipt ? json_tokener_parse(receipt) : nullptr;
        json_object *edits{},*timecode{},*first{};
        const auto tracks=report && json_object_object_get_ex(report,"edits",&edits) ?
            json_object_array_length(edits) : 0;
        std::cerr<<"Fixed the audio";
        if (report && json_object_object_get_ex(report,"start_timecode",&timecode))
            std::cerr<<" starting at "<<json_object_get_string(timecode);
        else if (tracks==1 && json_object_object_get_ex(json_object_array_get_idx(edits,0),"first_sample",&first))
            std::cerr<<" starting at sample "<<json_object_get_uint64(first);
        else if (tracks>1) std::cerr<<" on "<<tracks<<" tracks";
        if (request.flags&HOTSPLICE_AUDIO_FADE) std::cerr<<" with fades";
        const auto picture_note=report ? json_text(report,"picture_note") : std::string{};
        if (picture_note.empty()) std::cerr<<". Verified the picture and the rest of the audio.\n";
        else std::cerr<<". Verified the rest of the audio. "<<picture_note<<'\n';
        std::cerr<<delivery_advice;
        if (request.flags&HOTSPLICE_AUDIO_FADE)
            std::cerr<<"Overlapping sounds can cancel each other during a fade. Listen to both joins. Use --json for peak and loudness results.\n";
        print_output_md5(report);
        print_broadcast_notes(report);
        if (report) json_object_put(report);
        return;
    }
    if (request.operation==HOTSPLICE_BATCH) {
        const std::unique_ptr<json_object,decltype(&json_object_put)> report(receipt ? json_tokener_parse(receipt) : nullptr,json_object_put);
        json_object* jobs{};
        if (report && json_object_object_get_ex(report.get(),"jobs",&jobs)) {
            for (size_t i=0;i<json_object_array_length(jobs);++i) {
                auto* job=json_object_array_get_idx(jobs,i);
                if (const auto line=levels_line(job); !line.empty()) std::cerr<<"Job "<<i+1<<". "<<line;
                print_output_md5(job);
                print_broadcast_notes(job);
            }
        }
        std::cerr<<"Batch finished. Each output was verified before publication.\n"<<picture_check_line(receipt)<<delivery_advice;
        return;
    }
    if (request.operation==HOTSPLICE_VERIFY) {
        if (request.flags&HOTSPLICE_ARCHIVE_VERIFY)
            std::cerr<<"Verified the archive copy by content. The full output SHA-256 matched. Use --json for source paths.\n";
        std::cerr<<"The movie matches the saved plan. That shows what was copied. It can't show that the fix is right or that the file meets a delivery spec.\n"
                 <<picture_check_line(receipt);
        const std::unique_ptr<json_object,decltype(&json_object_put)> report(
            receipt ? json_tokener_parse(receipt) : nullptr,json_object_put);
        print_output_md5(report.get());
        print_broadcast_notes(report.get());
        return;
    }
    auto* report=receipt ? json_tokener_parse(receipt) : nullptr;
    json_object *number{},*first{},*label{};
    if (report && json_object_object_get_ex(report,"frames_replaced",&number) &&
        json_object_object_get_ex(report,"first_frame",&first)) {
        const auto frames=json_object_get_uint64(number);
        std::cerr<<"Fixed "<<frames<<(frames==1 ? " frame starting at " : " frames starting at ");
        if (json_object_object_get_ex(report,"first_timecode",&label)) std::cerr<<json_object_get_string(label);
        else std::cerr<<"frame "<<json_object_get_uint64(first);
        std::cerr<<". Verified the rest of the picture and sound.\n"<<picture_check_line(receipt)<<delivery_advice;
    } else std::cerr<<"Wrote and verified the new master.\n"<<picture_check_line(receipt)<<delivery_advice;
    std::cerr<<levels_line(report);
    print_output_md5(report);
    print_broadcast_notes(report);
    if (report) json_object_put(report);
}

std::vector<const char*> command_options(int argc,const char* const* argv,size_t positional,ApplyOptions& options) {
    std::vector<const char*> paths;
    for (int i=2;i<argc;++i) {
        if (std::string_view(argv[i]).starts_with('-')) {
            if (!options.accept(argv,argc,i)) throw std::runtime_error(command_error(argv[i]));
        } else paths.push_back(argv[i]);
    }
    if (paths.size()!=positional)
        throw std::runtime_error("Check the file arguments with "+std::string(command_name)+" "+argv[1]+" --help.");
    return paths;
}

std::string reason_sentence(std::string_view message) {
    std::string reason=" Reason: "+std::string(message);
    if (!reason.ends_with('.')) reason+='.';
    return reason+' ';
}

// Engine text that needs a plain explanation. The reason stays in the message for support.
constexpr std::pair<std::string_view,std::string_view> explanations[]{
    {"invalid half-open range","This range doesn't fit both files. Count frames from 0, make the end larger than the start, "
                               "and check both lengths with describe."},
    {"stale, edited or noncanonical plan","This plan was edited, or the master or fix has changed since you made it. Make a new plan."},
    {"invalid JSON input","This isn't a fix list or plan that Hot/Splice can read. Check it for a missing comma or bracket, or make a new plan."},
    {"invalid plan size or NUL","This isn't a plan that Hot/Splice can read. Make a new plan."},
    {"invalid UTF-16 text","The text in this file is damaged. Save it again, or make a new plan."},
    {"invalid plan field","A value in this file is missing or has the wrong type. If you saved --json output, save its plan_text instead."},
    {"negative plan index","Frame and sample numbers start at 0."},
    {"output aliases input","This is the master or the fix itself. Choose the new movie to verify."},
    {"master and donor alias","The master and the fix are the same file. Choose a separate movie for the fix."},
    {"expected a regular file","Choose a file, not a folder or a device."},
    {"frame indices must be unsigned decimal integers","Enter a frame number such as 72 or a timecode such as 01:00:03:00."},
    {"incompatible ","The fix doesn't match the master. Run check-donor on both files, then export the fix with the master's settings."},
};

std::string plain_error(int status,const char* detail,const std::string& missing_file={}) {
    const std::string_view message=detail ? detail : "The operation failed.";
    for (const auto& [text,explanation]:explanations) {
        const auto start=message.find(text);
        if (start==message.npos) continue;
        // A fix list names the entry first, as in "Fix 2: ".
        const auto entry=message.starts_with("Fix ") ? message.substr(0,start) : std::string_view{};
        auto text_out=std::string(entry)+std::string(explanation)+reason_sentence(message.substr(start));
        text_out.pop_back();
        return text_out;
    }
    if (status==HOTSPLICE_VERIFICATION_FAILED)
        return "The movie did not match the expected result."+reason_sentence(message)+
               "Check the master and the fix, then try again.";
    constexpr std::string_view master_prefix="Master rejected: ";
    if (status==HOTSPLICE_INPUT_REJECTED && message.starts_with(master_prefix)) {
        const auto reason=message.substr(master_prefix.size());
        // Capitalized reasons already say what to do.
        if (reason.empty() || reason.front()<'a' || reason.front()>'z')
            return "Hot/Splice can't use this master. "+std::string(reason);
        return "Hot/Splice can't use this master."+reason_sentence(reason)+
               "In your editing app, export a self-contained QuickTime MOV in a supported format, such as ProRes or DNxHR, and try again.";
    }
    if (status==HOTSPLICE_INPUT_REJECTED && message.find("DNx")==message.npos && message.find("MXF")==message.npos &&
        message.find("CineForm")==message.npos &&
        (message.starts_with("unsupported ") || message.starts_with("missing ") || message.find("atom")!=message.npos ||
        message.find("track header")!=message.npos || message.find("mdat")!=message.npos))
        return "Hot/Splice could not read this movie layout."+reason_sentence(message)+"In your editing app, export a self-contained QuickTime MOV in a supported format, such as ProRes or DNxHR, and try again.";
    if (status==HOTSPLICE_IO_ERROR && message.starts_with("open:"))
        return "Hot/Splice could not open "+(missing_file.empty() ? "the selected file" : missing_file)+
               ". Check that it exists and that you can read it, then select it again.";
    if (status==HOTSPLICE_IO_ERROR && message.starts_with("open destination directory"))
        return "Hot/Splice could not open the output folder. Choose an existing folder you can write to.";
    return std::string(message);
}

// The first input that isn't there. Other open failures keep the general message.
std::string missing_input(const hotsplice_request_v1& request) {
    const bool audio=request.operation==HOTSPLICE_SPLICE_AUDIO;
    for (const auto* path:{request.flags&HOTSPLICE_ARCHIVE_VERIFY ? request.position : request.master,
                           request.flags&HOTSPLICE_ARCHIVE_VERIFY ? request.output : request.patch,
                           audio || request.flags&HOTSPLICE_PLAN_TEXT ? nullptr : request.input}) {
        std::error_code error;
        if (path && !std::filesystem::exists(patch::platform::from_utf8(path),error)) return path;
    }
    return {};
}

// Names and media text can hold control characters that would move the cursor or hide a message.
std::string printable(std::string text) {
    for (auto& character:text)
        if ((static_cast<unsigned char>(character)<0x20 && character!='\n') || character==0x7f) character='?';
    return text;
}

void batch_failure(const char* receipt) {
    auto* report=receipt ? json_tokener_parse(receipt) : nullptr;
    json_object *completed{},*failed{};
    if (report && json_object_object_get_ex(report,"completed",&completed) &&
        json_object_object_get_ex(report,"failed_index",&failed)) {
        const auto finished=json_object_get_uint64(completed);
        std::cerr<<"Job "<<json_object_get_uint64(failed)+1<<" failed. "<<finished
                 <<(finished==1 ? " job" : " jobs")<<" finished before it. Later jobs weren't started.\n";
        json_object* failure{};
        if (json_object_object_get_ex(report,"failed_result",&failure)) std::cerr<<levels_line(failure);
    }
    if (report) json_object_put(report);
}

std::string read_plan_input() {
#ifdef _WIN32
    _setmode(_fileno(stdin),_O_BINARY);
#endif
    std::array<char,65537> input{};
    std::cin.read(input.data(),input.size());
    const auto size=static_cast<size_t>(std::cin.gcount());
    if (std::cin.bad() || !size || size>=input.size()
        || std::string_view(input.data(),size).find('\0')!=std::string_view::npos)
        throw std::runtime_error("Invalid plan input.");
    return std::string(input.data(),size);
}

void json_result(int status,const char* data,const char* message,bool plan=false,bool include_notice=false,bool repaired=false,
                 const char* plan_findings=nullptr) {
    std::cout<<"{\"version\":1,\"status\":"<<status<<",\"result\":"<<(data?data:"null")
             <<",\"message\":"<<quote(message);
    if (plan && !status && data) std::cout<<",\"plan_text\":"<<quote(data);
    if (plan_findings && *plan_findings) std::cout<<",\"findings\":"<<plan_findings;
    if (include_notice) std::cout<<",\"notice\":"<<quote(as_is_notice);
    if (repaired) std::cout<<",\"repair_notice\":"<<quote(repair_notice);
    if (status) {
        const char* code="internal_error";
        switch (status) {
        case HOTSPLICE_INVALID_ARGUMENT: code="invalid_argument"; break;
        case HOTSPLICE_INPUT_REJECTED: code="input_rejected"; break;
        case HOTSPLICE_DESTINATION_EXISTS: code="destination_exists"; break;
        case HOTSPLICE_VERIFICATION_FAILED: code="verification_failed"; break;
        case HOTSPLICE_CANCELLED: code="cancelled"; break;
        case HOTSPLICE_IO_ERROR: code="io_error"; break;
        }
        std::cout<<",\"error_code\":"<<quote(code);
    }
    std::cout<<"}\n";
}

int stdout_status(int status,bool json) {
    std::cout.flush();
    if (std::cout) return status;
    std::cerr<<command_name<<": Couldn't write the complete result to stdout. Check the receiving file or process.\n";
    return json ? HOTSPLICE_IO_ERROR : 1;
}
}

static int run(int argc,const char* const* argv,patch::PreviewBinding* binding=nullptr);

static std::string_view trimmed(std::string_view text) {
    const auto start=text.find_first_not_of(" \t\r\n");
    return start==text.npos ? std::string_view{} :
        text.substr(start,text.find_last_not_of(" \t\r\n")-start+1);
}

static std::string guided_path(std::string_view text) {
    text=trimmed(text);
#ifdef _WIN32
    // Console and Explorer drop quoted paths. PowerShell may prefix them with &.
    if (text.starts_with("& ")) text=trimmed(text.substr(2));
    if (text.size()>=2 && (text.front()=='\'' || text.front()=='"') && text.front()==text.back()) {
        const auto quote=text.front();
        text=text.substr(1,text.size()-2);
        std::string path;
        for (size_t i=0;i<text.size();++i) {
            if (quote=='\'' && text[i]==quote && i+1<text.size() && text[i+1]==quote) ++i;
            path+=text[i];
        }
        return path;
    }
    return std::string(text);
#else
    std::error_code error;
    if (std::filesystem::exists(patch::platform::from_utf8(std::string(text)),error))
        return std::string(text);
    std::string path;
    const bool quoted=text.starts_with('\'') || text.starts_with('"');
    char quote=0;
    for (size_t i=0;i<text.size();++i) {
        const auto ch=text[i];
        if (quote && ch==quote) {
            quote=0;
        } else if (quoted && (ch=='\'' || ch=='"') && !quote) {
            quote=ch;
        } else if (ch=='\\' && quote!='\'' && i+1<text.size()) {
            path+=text[++i];
        } else {
            path+=ch;
        }
    }
    return quote ? std::string(text) : path;
#endif
}

static bool guide_line(std::string& answer) {
#ifdef _WIN32
    std::wstring line;
    const auto input=GetStdHandle(STD_INPUT_HANDLE);
    for (;;) {
        wchar_t chunk[512];
        DWORD read{};
        if (!ReadConsoleW(input,chunk,DWORD(std::size(chunk)),&read,nullptr) || !read) return false;
        line.append(chunk,read);
        if (line.back()==L'\n') {
            answer=patch::platform::to_utf8(line);
            return true;
        }
    }
#else
    return bool(std::getline(std::cin,answer));
#endif
}

static std::string lowercase(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(),result.end(),result.begin(),[](unsigned char ch) {
        return ch>='A' && ch<='Z' ? char(ch+'a'-'A') : char(ch);
    });
    return result;
}

static bool file_exists(const std::string& name) {
    std::error_code error;
    return std::filesystem::exists(patch::platform::from_utf8(name),error);
}

constexpr char levels_question[]="The levels of this fix look wrong, as the warning says. Keep them anyway? Type yes to accept.";

static bool accepted(std::string_view answer) {
    const auto word=lowercase(trimmed(answer));
    return word=="yes" || word=="y";
}

static std::string levels_warning(const char* receipt) {
    auto* report=receipt ? json_tokener_parse(receipt) : nullptr;
    json_object* warning{};
    std::string text;
    if (report && json_object_object_get_ex(report,"levels_warning",&warning)) text=json_object_get_string(warning);
    json_object_put(report);
    return text;
}

static int guided(const char* invoked) {
    std::cout<<"Hot/Splice\u2122 (by PixelTools)\nFix a finished movie and write a new copy.\n\n"
             <<as_is_notice<<"\n\n";
    examples(std::cout);
    std::cout<<'\n';
    const auto prompt=[](std::string_view label,std::string& answer) {
        // The operation handler only polls for interruption while the engine is running.
        operation_signals(SIG_DFL);
        std::cout<<label<<"\n> "<<std::flush;
        return guide_line(answer);
    };
    std::string line;
    // Ask again for a file that isn't there. A blank line cancels.
    const auto prompt_file=[&](std::string_view label) {
        while (prompt(label,line)) {
            auto name=guided_path(line);
            if (name.empty() || file_exists(name)) return name;
            std::cout<<"There is no file at "<<printable(name)<<". Try again.\n";
        }
        return std::string{};
    };
    const auto master=prompt_file("Drop the finished master here and press Enter. Press Enter on a blank line to cancel.");
    if (master.empty()) return 0;
    const auto donor=prompt_file("Drop the picture fix or audio file here and press Enter.");
    if (donor.empty()) return 0;
    const auto suffix=lowercase(patch::platform::to_utf8(patch::platform::from_utf8(donor).extension()));
    bool audio=suffix==".wav" || suffix==".wave" || suffix==".rf64" || suffix==".bw64";
    if (!audio) {
        if (!prompt("What should this fix change? Press Enter for picture, or type audio for a sound fix.",line)) return 0;
        const auto choice=lowercase(trimmed(line));
        audio=choice=="audio" || choice=="punch-in";
        if (!audio && !choice.empty() && choice!="picture" && choice!="v1" &&
            choice!="patch" && choice!="overwrite" && choice!="drop-in") {
            std::cerr<<"Choose picture or audio.\n";
            return HOTSPLICE_INVALID_ARGUMENT;
        }
    }
    if (!prompt(audio ? "Where does the audio fix start? Use timecode, a frame such as 72f, or sample followed by a number." :
                        "Where does the picture fix start? Use timecode, a frame such as 72f, or in 72 out 95. Press Enter for a full-length fix.",line)) return 0;
    auto position=std::string(trimmed(line));
    if (audio && position.empty()) return 0;
    std::string routes;
    if (audio) {
        if (!prompt("Press Enter to match the audio automatically. To place a stem on specific channels, enter master track.channel=fix track.channel (for example A2.L=A1.L or 2.1=1.1). Separate several matches with commas.",line)) return 0;
        routes=trimmed(line);
    }
    const auto master_path=patch::platform::from_utf8(master);
    const auto suggested_stem=patch::platform::to_utf8(master_path.parent_path()/master_path.stem())+"-fixed";
    const auto suggested_extension=patch::platform::to_utf8(master_path.extension());
    auto suggested=suggested_stem+suggested_extension;
    for (int copy=2;copy<100 && file_exists(suggested);++copy)
        suggested=suggested_stem+"-"+std::to_string(copy)+suggested_extension;
    if (!prompt("Where should the new movie go? Press Enter to use "+suggested+".",line)) return 0;
    auto output=guided_path(line);
    if (output.empty()) output=suggested;
    const bool sample=audio && position.starts_with("sample ");
    if (sample) position=std::string(trimmed(std::string_view(position).substr(7)));
    std::vector<std::string> args{invoked,"-i",master,audio ? "-audio" : "-patch",donor};
    if (!audio && position.starts_with("in ")) {
        std::istringstream words(position);
        std::string in,first,mode,last,source_in,source,extra;
        words>>in>>first>>mode>>last>>source_in>>source>>extra;
        if (first.empty() || last.empty() || (mode!="out" && mode!="dur") ||
            (!source_in.empty() && (source_in!="source-in" || source.empty())) || !extra.empty()) {
            std::cerr<<"Enter in 72 out 95 or in 72 dur 24f. Add source-in 2 to skip two donor frames.\n";
            return HOTSPLICE_INVALID_ARGUMENT;
        }
        args.insert(args.end(),{"--in",first,mode=="out" ? "--out" : "--duration",last});
        if (!source.empty()) args.insert(args.end(),{"--source-in",source});
    } else if (sample || !position.empty()) args.insert(args.end(),{sample ? "-at-sample" : "-at",position});
    if (!routes.empty()) args.insert(args.end(),{"-map-a",routes});
    args.push_back(output);
    std::vector<const char*> argv;
    for (const auto& arg:args) argv.push_back(arg.c_str());
    patch::PreviewBinding binding;
#ifdef __APPLE__
    constexpr std::string_view check_question="Hot/Splice can't decode this master's pictures. A decoder on this Mac can compare every one, "
        "which takes longer. Type apple or ffmpeg to add that check, or press Enter to go without it.";
#else
    constexpr std::string_view check_question="Hot/Splice can't decode this master's pictures. FFmpeg can compare every one if it's on this "
        "computer, which takes longer. Type ffmpeg to add that check, or press Enter to go without it.";
#endif
    std::string decoder;
    bool asked=false,pse_asked=false;
    for (;;) {
        argv.push_back("--dry-run");
        binding.levels_warning.clear();
        binding.accepted_levels.clear();
        const auto preview=run(int(argv.size()),argv.data(),&binding);
        argv.pop_back();
        const auto remove_check=[&] { argv.erase(argv.end()-3,argv.end()-1); };
        if (preview==HOTSPLICE_INVALID_ARGUMENT && decoder.empty() && binding.picture_check_required) {
            if (!prompt("This repair requires FFmpeg. Type ffmpeg or enter the full path to FFmpeg. Press Enter to cancel.",line))
                return 0;
            decoder=guided_path(line);
            if (decoder.empty()) return 0;
            argv.insert(argv.end()-1,{"--picture-check",decoder.c_str()});
            continue;
        }
        if (preview && preview!=HOTSPLICE_CANCELLED && !decoder.empty() && !binding.picture_check_required) {
            // The reason is on screen. Go back to the preview without the check and ask again.
            remove_check();
            decoder.clear();
            asked=false;
            continue;
        }
        if (preview) return preview==HOTSPLICE_CANCELLED ? 130 : 1;
        if (binding.pictures_unchecked && !asked) {
            asked=true;
            if (!prompt(check_question,line)) return 0;
            decoder=guided_path(line);
            if (!decoder.empty()) {
                argv.insert(argv.end()-1,{"--picture-check",decoder.c_str()});
                continue;
            }
        }
        if (binding.pse_reset_available && !pse_asked) {
            pse_asked=true;
            if (!prompt("Mark the new MXF's UK DPP PSE result Not tested? Type yes to reset it, or press Enter to keep it.",line)) return 0;
            if (accepted(line)) {
                argv.insert(argv.begin()+1,"--pse-not-tested");
                continue;
            }
        }
        if (!binding.levels_warning.empty()) {
            if (!prompt(levels_question,line) || !accepted(line)) {
                std::cout<<"Cancelled. Nothing was written.\n";
                return 0;
            }
            binding.accepted_levels=binding.levels_warning;
        }
        if (!prompt("Write this new movie? Type yes to confirm.",line) ||
            !accepted(line)) {
            std::cout<<"Cancelled.\n";
            return 0;
        }
        const auto status=run(int(argv.size()),argv.data(),&binding);
        if (status==HOTSPLICE_OK) return 0;
        if (binding.matched || (status!=HOTSPLICE_INPUT_REJECTED && status!=HOTSPLICE_INVALID_ARGUMENT &&
            status!=HOTSPLICE_DESTINATION_EXISTS && status!=HOTSPLICE_IO_ERROR))
            return status==HOTSPLICE_CANCELLED ? 130 : 1;
        std::cout<<"The previous confirmation was refused. Checking for a fresh preview.\n";
    }
}

static int run(int argc,const char* const* argv,patch::PreviewBinding* binding) {
    if (argc==1 && terminal(stdin) && terminal(stdout)) return guided(argv[0]);
    if (argc==2) {
        constexpr std::pair<std::string_view,std::string_view> lines[]{
            {"fixitinpost","This is post. There is nowhere further to send it."},
            {"final","final.mov\nfinal_v2.mov\nfinal_v7_FINAL_USE_THIS (2).mov\nOne more can't hurt."},
            {"leader","8 7 6 5 4 3 2\n(pop)"},
            {"roomtone","Quiet, please. Recording room tone.\n...\nThank you."},
            {"sync","It's two frames out. It was always two frames out."},
            {"enhance","Enhancing... no. We copy frames. We don't invent them."},
            {"lut","A LUT will not fix this. A splice might."},
            {"blackframe","86,399 good frames. One black one.\nGuess which one they saw."},
            {"picturelock","Picture lock: a hopeful name for a short pause."},
            {"qc","QC report: 1 issue.\nAfter the fix: 1 different issue."},
            {"friday","Delivery: Friday 6:00pm.\nNotes received: Friday 5:52pm."},
            {"rerender","Twelve hours of render for four frames?\nNo. Go home."},
            {"splicer","Scrape, cement, clamp, wait.\nOr just type the command."},
            {"trimbin","The frame you need is in the trim bin.\nAt the bottom."},
            {"greasepencil","Mark in. Mark out.\nSleeve wipes off both."},
            {"gate","Check the gate.\n...\nHair."},
            {"onefoot","One frame short.\nEverybody check the floor."},
            {"negcutter","The neg cutter would like to know who touched this.\nGloves, please."},
        };
        for (const auto& [word,line]:lines) {
            if (word==argv[1]) {
                std::cout<<line<<'\n';
                return stdout_status(0,false);
            }
        }
    }
    bool json=false;
    bool detailed=false;
    bool preview=false;
    bool verbose=false,pse_not_tested=false,duplicate_pse=false;
    bool duplicate_preview=false;
    bool duplicate_json=false,duplicate_progress=false;
    std::vector<const char*> arguments{argv[0]};
    for (int i=1;i<argc;++i) {
        if (std::string_view(argv[i])=="--json") {
            duplicate_json=json;
            json=true;
        } else if (std::string_view(argv[i])=="--progress") {
            duplicate_progress=detailed;
            detailed=true;
        } else if (std::string_view(argv[i])=="--dry-run") {
            duplicate_preview=preview;
            preview=true;
        } else if (std::string_view(argv[i])=="--pse-not-tested") {
            duplicate_pse=pse_not_tested;
            pse_not_tested=true;
        } else if (std::string_view(argv[i])=="--verbose") {
            verbose=true;
        } else arguments.push_back(argv[i]);
    }
    argc=int(arguments.size());
    argv=arguments.data();
    hotsplice_request_v1 request{};
    patch::EditorOptions editor;
    std::string audio_routes,approved_plan;
    request.struct_size=sizeof(request);
    request.abi_version=HOTSPLICE_ABI_VERSION;
    operation_signals(interrupt);
    request.should_cancel=cancellation;
    try {
        if (duplicate_pse) throw std::runtime_error("Use --pse-not-tested only once.");
        if (duplicate_json) throw std::runtime_error("duplicate --json");
        if (duplicate_progress) throw std::runtime_error("duplicate --progress");
        if (duplicate_preview) throw std::runtime_error("Use --dry-run only once.");
        std::string_view cmd=argc>1?argv[1]:"";
        const auto canonical=canonical_command(cmd);
        editor.alias=canonical!=cmd;
        cmd=canonical;
        ApplyOptions options;
        const bool asked_help=std::any_of(argv+1,argv+argc,[](std::string_view arg) { return arg=="--help" || arg=="-h"; });
        if (cmd.empty() || cmd=="help" || asked_help) {
            std::string_view topic;
            if (cmd=="help" && argc>2) topic=argv[2];
            else if (!cmd.starts_with('-')) topic=cmd;
            else if (cmd=="--help" && argc==3) topic=argv[2];
            const auto help=help_text(topic);
            if (json) {
                const auto details="{\"help\":"+quote(help.c_str())+"}";
                json_result(HOTSPLICE_OK,details.c_str(),nullptr);
            } else std::cout<<help;
            return stdout_status(0,json);
        } else if (cmd=="--version" || cmd=="about") {
            if (argc!=2 || preview || detailed || verbose)
                throw std::runtime_error("Use --version or about with no arguments. Add --json for a machine-readable result.");
            if (json) {
                const auto details=std::string("{\"version\":")+quote(MEDIA_PATCH_VERSION)+
                                   ",\"credit\":"+quote(author_credit)+",\"notice\":"+quote(as_is_notice)+"}";
                json_result(HOTSPLICE_OK,details.c_str(),nullptr);
            } else {
                std::cout<<"Hot/Splice "<<MEDIA_PATCH_VERSION<<"\n"<<author_credit<<'\n'<<as_is_notice<<'\n';
                if (cmd=="about") std::cout<<full_notice_line<<'\n'<<issue_line<<'\n';
            }
            return stdout_status(0,json);
        } else if (cmd=="export-command" && argc==3 && !preview && !detailed && !verbose) {
            const auto report=patch::export_command(argv[2],patch::Callbacks{request});
            if (json) json_result(report.status,report.json.c_str(),nullptr);
            else std::cout<<report.summary;
            return stdout_status(report.status,json);
        } else if (cmd=="splice" || cmd=="audio") {
            if (cmd=="audio") parse_audio(argc-1,argv+1,request,audio_routes,editor);
            else parse_splice(argc-1,argv+1,request,editor);
        } else if (cmd.starts_with('-')) {
            if (std::any_of(argv+1,argv+argc,[](const char* arg) { return std::string_view(arg)=="-audio"; }))
                parse_audio(argc,argv,request,audio_routes,editor);
            else parse_splice(argc,argv,request,editor);
        } else if ((cmd=="inspect" && argc==3) || (cmd=="describe" && argc>=3)) {
            if (cmd=="describe") parse_picture_expectations(argc,argv,editor);
            request.operation=cmd=="describe" || (!json && !verbose) ? HOTSPLICE_DESCRIBE : HOTSPLICE_INSPECT;
            request.input=argv[2];
        } else if (cmd=="timecode") {
            parse_timecode(argc,argv,request);
        } else if (cmd=="check-donor" && argc==4) {
            request.operation=HOTSPLICE_CHECK_DONOR;
            request.master=argv[2];
            request.patch=argv[3];
        } else if (cmd=="plan" || cmd=="plan-many" || cmd=="_plan-many-stdin") {
            int first=2;
            if (argc>first && std::string_view(argv[first])=="--all-levels") {
                request.flags=HOTSPLICE_ALL_LEVELS;
                ++first;
            }
            if (cmd=="plan") {
                if (argc<first+5) throw std::runtime_error("Use plan [--all-levels] MASTER DONOR FIRST END DONOR_FIRST.");
                request.operation=HOTSPLICE_PLAN;
                request.master=argv[first++];
                request.patch=argv[first++];
                if (argc==first+3 && !std::string_view(argv[first]).starts_with("--")) {
                    request.first=index(argv[first]);
                    request.end=index(argv[first+1]);
                    request.patch_first=index(argv[first+2]);
                } else {
                    for (int i=first;i<argc;i+=2) {
                        const std::string_view option=argv[i];
                        if (i+1>=argc) throw std::runtime_error("Enter a value for "+std::string(option)+".");
                        if (option=="--track") picture_track(argv[i+1],editor);
                        else if (!range_option(option,argv[i+1],editor.range))
                            throw std::runtime_error(command_error(option));
                    }
                    check_range(editor.range);
                }
            } else {
                const bool piped=cmd=="_plan-many-stdin";
                if (argc!=first+(piped ? 1 : 2)) throw std::runtime_error("Use plan-many [--all-levels] MASTER FIXES.json.");
                request.operation=HOTSPLICE_PLAN_MANY;
                request.master=argv[first++];
                if (piped) {
                    if (terminal(stdin)) throw std::runtime_error("The fix list must arrive through a pipe.");
                    approved_plan=read_plan_input();
                    request.flags|=HOTSPLICE_PLAN_TEXT;
                    request.input=approved_plan.c_str();
                } else request.input=argv[first];
            }
        } else if (cmd=="splice-many") {
            const auto paths=command_options(argc,argv,3,options);
            request.operation=HOTSPLICE_SPLICE_MANY;
            request.flags=options.flags;
            request.picture_check=options.picture_check;
            request.master=paths[0];
            request.input=paths[1];
            request.output=paths[2];
        } else if (cmd=="_apply-stdin") {
            const auto paths=command_options(argc,argv,1,options);
            if (terminal(stdin)) throw std::runtime_error("The approved plan must arrive through a pipe.");
            approved_plan=read_plan_input();
            request.operation=HOTSPLICE_APPLY;
            request.flags=options.flags|HOTSPLICE_PLAN_TEXT;
            request.picture_check=options.picture_check;
            request.input=approved_plan.c_str();
            request.output=paths[0];
        } else if (cmd=="apply" || cmd=="verify") {
            options.verify_only=cmd=="verify";
            const auto paths=command_options(argc,argv,2,options);
            if (options.source_map && !options.plan_hash)
                throw std::runtime_error("Use --source-map with --archive.");
            request.operation=cmd=="apply"?HOTSPLICE_APPLY:HOTSPLICE_VERIFY;
            request.master=options.plan_hash;
            request.patch=options.output_hash;
            request.position=options.source_map;
            request.flags=options.flags;
            request.picture_check=options.picture_check;
            request.input=paths[0];
            request.output=paths[1];
        } else if (cmd=="batch") {
            const auto paths=command_options(argc,argv,1,options);
            request.operation=HOTSPLICE_BATCH;
            request.flags=options.flags;
            request.picture_check=options.picture_check;
            request.input=paths[0];
        } else {
            const auto known=std::find_if(std::begin(help_entries),std::end(help_entries),
                                          [cmd](const auto& entry) { return entry.name==cmd; });
            if (known!=std::end(help_entries)) {
                const auto option=std::find_if(argv+2,argv+argc,[](std::string_view arg) { return arg.starts_with("--"); });
                if (option!=argv+argc) throw std::runtime_error(command_error(*option));
                throw std::runtime_error("Check the arguments with "+std::string(command_name)+" "+std::string(cmd)+" --help.");
            }
            throw std::runtime_error(command_error(cmd));
        }
        if (preview) {
            if (!writes_or_verifies(request.operation) || request.operation==HOTSPLICE_VERIFY)
                throw std::runtime_error("Use --dry-run with splice, splice-many, audio, apply, or batch.");
            request.flags|=HOTSPLICE_DRY_RUN;
        }
    } catch (const std::exception& error) {
        if (json) json_result(HOTSPLICE_INVALID_ARGUMENT,nullptr,error.what());
        else std::cerr<<command_name<<": "<<printable(error.what())<<'\n';
        return stdout_status(HOTSPLICE_INVALID_ARGUMENT,json);
    }

    hotsplice_result_v1 result{};
    result.struct_size=sizeof(result);
    result.abi_version=HOTSPLICE_ABI_VERSION;
    const auto interactive=!json && terminal(stderr);
    const auto show_progress=detailed || (!preview && writes_or_verifies(request.operation) && interactive);
    ProgressDisplay display{json,interactive};
    editor.echo=[&](const std::string& message) {
        display.clear();
        if (json) std::cerr<<"{\"event\":\"resolved_edit\",\"summary\":"<<quote(message.c_str())<<"}\n";
        else std::cerr<<message<<'\n';
        std::cerr.flush();
        if (!std::cerr)
            throw patch::Failure(HOTSPLICE_IO_ERROR,"Could not show preview details. Check the terminal or stderr output.");
    };
    // JSON receipts already carry the metadata and clock findings. Preserve
    // the existing progress and resolved-edit event stream for integrations.
    if (!json) editor.advisory=editor.echo;
    std::string plan_findings;
    if (json) editor.plan_findings=[&](std::string findings) { plan_findings=std::move(findings); };
    if (json || show_progress) {
        request.user=&display;
        request.progress=ProgressDisplay::update;
    }
    if (show_progress) request.flags|=HOTSPLICE_DETAILED_PROGRESS;
    if (pse_not_tested) request.flags|=HOTSPLICE_PSE_NOT_TESTED;
    patch::quiet_cli_diagnostics();
    if (binding) editor.accepted_levels=binding->accepted_levels;
    int status=patch::execute_cli(&request,&result,binding,editor);
    display.clear();
    if (binding && preview && !status) {
        binding->levels_warning=levels_warning(result.json);
        const std::unique_ptr<json_object,decltype(&json_object_put)> receipt(json_tokener_parse(result.json),json_object_put);
        binding->pictures_unchecked=picture_check_status(receipt.get())=="not_checked";
        binding->pse_reset_available=receipt && json_object_get_boolean(
            json_object_object_get(receipt.get(),"pse_reset_available"));
    }
    // Only a person at a terminal gets this question. Scripts and agents get the refusal.
    if (status==HOTSPLICE_INPUT_REJECTED && !binding && interactive && terminal(stdin)) {
        if (const auto warning=levels_warning(result.json); !warning.empty()) {
            std::cerr<<warning<<"\n\n"<<levels_question<<"\n> "<<std::flush;
            operation_signals(SIG_DFL);
            std::string answer;
            const bool keep=guide_line(answer) && accepted(answer);
            operation_signals(interrupt);
            hotsplice_result_dispose(&result);
            if (!keep) {
                std::cerr<<"Cancelled. Nothing was written.\n";
                return 1;
            }
            result={};
            result.struct_size=sizeof(result);
            result.abi_version=HOTSPLICE_ABI_VERSION;
            editor.accepted_levels=warning;
            status=patch::execute_cli(&request,&result,binding,editor);
            display.clear();
        }
    }
    // Guided mode already shows the same notice before it asks for files.
    const bool direct_preview=preview && !binding && status==HOTSPLICE_OK;
    bool repaired=!preview && !status && writes_or_verifies(request.operation) && request.operation!=HOTSPLICE_VERIFY;
    if (!preview && status && request.operation==HOTSPLICE_BATCH && result.json) {
        const std::unique_ptr<json_object,decltype(&json_object_put)> receipt(json_tokener_parse(result.json),json_object_put);
        json_object* completed{};
        repaired=receipt && json_object_object_get_ex(receipt.get(),"completed",&completed) && json_object_get_uint64(completed)>0;
    }
    if (json) json_result(status,result.json,result.message,
                          request.operation==HOTSPLICE_PLAN || request.operation==HOTSPLICE_PLAN_MANY,
                          direct_preview,repaired,plan_findings.c_str());
    else {
        if (direct_preview) std::cout<<as_is_notice<<"\n\n";
        if (preview && result.summary) std::cout<<result.summary<<'\n';
        else if (!status && !verbose && writes_or_verifies(request.operation)) plain_completion(request,result.json);
        else if (!status && request.operation==HOTSPLICE_PLAN && terminal(stdout))
            std::cout<<"The inputs are compatible for this range. Redirect the plan to a file to use it with apply.\n";
        else if (result.summary && request.operation==HOTSPLICE_DESCRIBE) std::cout<<result.summary;
        else if (result.summary && (request.operation==HOTSPLICE_RESOLVE_TIMECODE || request.operation==HOTSPLICE_CHECK_DONOR))
            (status ? std::cerr : std::cout)<<result.summary<<'\n';
        else if (result.summary && request.operation!=HOTSPLICE_INSPECT &&
                 request.operation!=HOTSPLICE_PLAN && request.operation!=HOTSPLICE_PLAN_MANY) std::cerr<<result.summary<<'\n';
        else if (status && !verbose && request.operation==HOTSPLICE_BATCH) batch_failure(result.json);
        else if (result.json && !(status && !levels_warning(result.json).empty())) {
#ifdef _WIN32
            // Windows PowerShell 5.1 rereads redirected output in the console's code page, which would damage a path.
            const bool plan=request.operation==HOTSPLICE_PLAN || request.operation==HOTSPLICE_PLAN_MANY;
            if (plan && !terminal(stdout)) std::cout<<patch::platform::ascii_json(result.json)<<'\n';
            else
#endif
            std::cout<<result.json<<'\n';
        }
        if (repaired) std::cerr<<repair_notice<<"\n";
        if (status && !(result.summary && (request.operation==HOTSPLICE_CHECK_DONOR ||
                                            (interactive && request.operation==HOTSPLICE_VERIFY))))
            std::cerr<<command_name<<": "<<printable(verbose && result.message ? std::string(result.message) :
                                                     plain_error(status,result.message,missing_input(request)))<<'\n';
        if (status && request.operation!=HOTSPLICE_BATCH && !levels_warning(result.json).empty())
            std::cerr<<"If you meant to change the levels, run the command again with --accept-levels.\n";
        if (!status && (request.operation==HOTSPLICE_PLAN || request.operation==HOTSPLICE_PLAN_MANY)) {
            if (result.summary) std::cerr<<result.summary<<'\n';
            if (result.message) std::cerr<<"Warning: "<<result.message<<'\n';
        }
    }
    hotsplice_result_dispose(&result);
    if (binding || json || status==HOTSPLICE_INVALID_ARGUMENT) return stdout_status(status,json);
    return stdout_status(status==HOTSPLICE_CANCELLED ? 130 : status!=HOTSPLICE_OK,false);
}

#ifdef _WIN32
// Write UTF-8 to a console window in Unicode, whatever its code page is. Leave files and pipes alone.
class ConsoleText : public std::streambuf {
public:
    ConsoleText(std::ostream& stream,DWORD id) : stream_(stream),console_(GetStdHandle(id)) {
        DWORD mode{};
        if (console_ && console_!=INVALID_HANDLE_VALUE && GetConsoleMode(console_,&mode)) original_=stream_.rdbuf(this);
    }
    ~ConsoleText() {
        if (original_) stream_.rdbuf(original_);
    }
    ConsoleText(const ConsoleText&)=delete;
    ConsoleText& operator=(const ConsoleText&)=delete;

protected:
    int_type overflow(int_type value) override {
        if (traits_type::eq_int_type(value,traits_type::eof())) return traits_type::not_eof(value);
        const char character=traits_type::to_char_type(value);
        return xsputn(&character,1)==1 ? value : traits_type::eof();
    }
    std::streamsize xsputn(const char* text,std::streamsize count) override {
        for (std::streamsize i=0;i<count;++i) {
            if (text[i]=='\n') pending_+='\r';
            pending_+=text[i];
        }
        // Keep an unfinished character for the next write.
        size_t ready=pending_.size();
        for (size_t back=1;back<=3 && back<=pending_.size();++back) {
            const auto byte=static_cast<unsigned char>(pending_[pending_.size()-back]);
            if (byte<0x80) break;
            if (byte>=0xc0) {
                if (back<(byte>=0xf0 ? 4u : byte>=0xe0 ? 3u : 2u)) ready-=back;
                break;
            }
        }
        std::wstring wide(ready,L'\0');
        wide.resize(ready ? MultiByteToWideChar(CP_UTF8,0,pending_.data(),int(ready),wide.data(),int(ready)) : 0);
        pending_.erase(0,ready);
        for (size_t at=0;at<wide.size();) {
            DWORD written{};
            if (!WriteConsoleW(console_,wide.data()+at,DWORD(std::min<size_t>(wide.size()-at,8192)),&written,nullptr) || !written)
                return 0;
            at+=written;
        }
        return count;
    }

private:
    std::ostream& stream_;
    HANDLE console_;
    std::streambuf* original_{};
    std::string pending_;
};

int wmain(int argc,wchar_t** argv) {
    ConsoleText output(std::cout,STD_OUTPUT_HANDLE),errors(std::cerr,STD_ERROR_HANDLE);
    try {
        std::vector<std::string> arguments;
        arguments.reserve(argc);
        for (int i=0;i<argc;++i) arguments.push_back(patch::platform::to_utf8(argv[i]));
        std::vector<const char*> pointers;
        pointers.reserve(argc);
        for (const auto& arg : arguments) pointers.push_back(arg.c_str());
        return run(argc,pointers.data());
    } catch (const std::exception& error) {
        std::cerr<<command_name<<": "<<error.what()<<'\n';
        return HOTSPLICE_INVALID_ARGUMENT;
    }
}
#else
int main(int argc,char** argv) { return run(argc,argv); }
#endif
