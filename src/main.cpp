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
constexpr const char* as_is_notice=
    "Hot/Splice is free, open source software under the GNU GPL v3, provided as is, without warranty. "
    "Use at your own risk. Keep your original master and check every new file.";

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
       <<"  "<<command_name<<" plan MASTER DONOR FIRST END DONOR_FIRST\n"
       <<"  "<<command_name<<" apply [--full-decode] PLAN OUTPUT\n"
       <<"  "<<command_name<<" verify [--full-decode] PLAN OUTPUT\n"
       <<"  "<<command_name<<" batch [--full-decode] SPLICE_LIST.json\n"
       <<"\nAdd --json for a result on stdout and JSON progress events on stderr.\n"
       <<"Add --dry-run to preview a patch without writing any files.\n"
       <<"Add --progress for time estimates or --verbose for technical details.\n"
       <<"Use --version or about for version and license information.\n"
       <<"Use COMMAND --help for examples and options for a specific job.\n"
       <<"POSITION is a zero-based frame or a timecode using the master's rate and drop-frame mode.\n"
       <<"Use three frame digits for timecode at 100 fps or higher.\n"
       <<"A positive slate offset moves the resolved position later.\n\n";
    examples(out);
    out<<'\n'<<issue_line<<'\n';
}

struct CommandHelp { std::string_view name,usage,description,example; };
constexpr CommandHelp help_entries[]{
    {"about","","Show the version and license notice.","about"},
    {"inspect","INPUT","Show the media format, timecode and tracks. With --json, include the input identity.","inspect master.mov"},
    {"describe","INPUT","Show the media format, timecode and tracks.","describe master.mov"},
    {"check-donor","MASTER DONOR","Check whether the donor can replace pictures in this master.","check-donor master.mov fix.mov"},
    {"timecode","INPUT LABEL [--slate-offset FRAMES]","Resolve a covered timecode label to a zero-based frame.","timecode master.mov 01:00:03:00 --slate-offset -2"},
    {"plan","MASTER DONOR FIRST END DONOR_FIRST","Create a picture plan. FIRST and DONOR_FIRST are included. END is excluded.","plan master.mov fix.mov 72 96 0 > patch.json"},
    {"apply","PLAN OUTPUT","Write and verify a saved picture plan. Use --dry-run to preview it.","apply patch.json corrected.mov"},
    {"verify","PLAN OUTPUT","Check an existing movie against a saved picture plan.","verify --full-decode patch.json corrected.mov"},
    {"batch","LIST.json","Apply jobs in order. Each job needs master, patch, at, and output. Use --dry-run to preview the jobs.","batch --dry-run jobs.json"},
    {"splice","-i MASTER -patch DONOR [-at POSITION] OUTPUT","Replace pictures. Use --dry-run to preview. If the picture counts match, -at defaults to frame zero.","splice -i master.mov -patch fix.mov -at 72 corrected.mov"},
    {"audio","-i MASTER -audio DONOR [-map-a DEST=SOURCE] [-at POSITION | -at-sample N] [--fade SAMPLES] OUTPUT","Insert a short PCM WAV or MOV fix into the master. Use -from-sample for a donor offset, -samples for length, or -at bext for Broadcast WAVE placement. Use --fade to blend the edges of an integer PCM fix and --dry-run to preview.","audio -i master.mov -audio dialogue-fix.wav -map-a 1.1=1.1 -at 01:00:03:00 corrected.mov"},
};

std::string command_error(std::string_view word) {
    std::string message="Unknown command or option "+std::string(word)+".";
    constexpr std::string_view options[]{"--json","--help","--version","--progress","--verbose","--dry-run","--full-decode",
        "--slate-offset","-i","-patch","-audio","-at","-at-sample","-from-sample","-samples","-map-a","--fade"};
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
    if (!suggestion.empty()) return message+" Did you mean "+std::string(suggestion)+"?";
    return message+" Run "+std::string(command_name)+" --help for examples.";
}

std::string help_text(std::string_view name) {
    std::ostringstream out;
    if (name.empty()) usage(out);
    else {
        const auto it=std::find_if(std::begin(help_entries),std::end(help_entries),
                                   [name](const auto& entry) { return entry.name==name; });
        if (it==std::end(help_entries)) throw std::runtime_error(command_error(name));
        out<<"Usage\n  "<<command_name<<' '<<it->name<<' '<<it->usage<<"\n\n"<<it->description<<"\n";
        if (name=="splice" || name=="audio" || name=="apply" || name=="verify" || name=="batch")
            out<<"Use --full-decode to compare every picture and --progress for estimates. Press Ctrl+C to cancel.\n";
        out<<"Use --json for machine-readable results and progress.\n\nExample\n  "<<command_name<<' '<<it->example<<'\n';
    }
    return out.str();
}

struct ApplyOptions {
    uint32_t flags=0;

    bool accept(std::string_view arg) {
        if (arg=="--full-decode") {
            if (flags & HOTSPLICE_FULL_DECODE)
                throw std::runtime_error("duplicate --full-decode");
            flags|=HOTSPLICE_FULL_DECODE;
            return true;
        }
        return false;
    }
};

void parse_splice(int argc,const char* const* argv,hotsplice_request_v1& request) {
    const char *master=nullptr,*donor=nullptr,*at=nullptr;
    ApplyOptions options;
    auto take=[&](const char*& target,std::string_view option,int& i) {
        if (target) throw std::runtime_error("duplicate "+std::string(option));
        if (i+1>=argc-1 || std::string_view(argv[i+1]).empty())
            throw std::runtime_error("missing value for "+std::string(option));
        target=argv[++i];
    };
    for (int i=1;i<argc-1;++i) {
        std::string_view arg=argv[i];
        if (arg=="-i") take(master,arg,i);
        else if (arg=="-patch") take(donor,arg,i);
        else if (arg=="-at") take(at,arg,i);
        else if (!options.accept(arg)) throw std::runtime_error(command_error(arg));
    }
    std::string_view output=argv[argc-1];
    if (!master || !donor || output.empty() || output.starts_with('-'))
        throw std::runtime_error("Enter a master with -i, a donor with -patch, and a new output path. Run hotsplice splice --help for an example.");
    request.operation=HOTSPLICE_SPLICE;
    request.master=master;
    request.patch=donor;
    request.position=at;
    request.output=argv[argc-1];
    request.flags=options.flags;
}

void parse_audio(int argc,const char* const* argv,hotsplice_request_v1& request,std::string& routes) {
    enum Option { Master,Donor,Position,SampleStart,DonorStart,Count,Route,Fade };
    const std::pair<std::string_view,Option> names[]{
        {"-i",Master},{"-audio",Donor},{"-at",Position},{"-at-sample",SampleStart},
        {"-from-sample",DonorStart},{"-samples",Count},{"-map-a",Route},
        {"--fade",Fade},{"-xfade-samples",Fade}
    };
    std::bitset<8> used;
    ApplyOptions options;
    for (int i=1;i<argc-1;++i) {
        const std::string_view arg=argv[i];
        if (options.accept(arg)) continue;
        const auto found=std::find_if(std::begin(names),std::end(names),[&](const auto& name) { return name.first==arg; });
        if (found==std::end(names)) throw std::runtime_error(command_error(arg));
        const auto option=found->second;
        if (used.test(option) && option!=Route) throw std::runtime_error("Use "+std::string(arg)+" only once.");
        if (i+1>=argc-1 || !*argv[i+1]) throw std::runtime_error("Enter a value for "+std::string(arg)+".");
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
    if (!request.master || !request.patch || output.empty() || output.starts_with('-'))
        throw std::runtime_error("Enter a master with -i, a donor with -audio, and a new output path.");
    request.operation=HOTSPLICE_SPLICE_AUDIO;
    request.output=argv[argc-1];
    request.input=routes.c_str();
    request.flags=options.flags;
    if (used.test(SampleStart)) request.flags|=HOTSPLICE_AUDIO_SAMPLE_START;
    if (used.test(Fade)) request.flags|=HOTSPLICE_AUDIO_FADE;
}

void parse_timecode(int argc,const char* const* argv,hotsplice_request_v1& request) {
    if (argc>=5 && std::string_view(argv[4])!="--slate-offset")
        throw std::runtime_error(command_error(argv[4]));
    if (argc!=4 && !(argc==6 && std::string_view(argv[4])=="--slate-offset"))
        throw std::runtime_error("Enter a movie and timecode label. See --help for examples.");
    request.operation=HOTSPLICE_RESOLVE_TIMECODE;
    request.input=argv[2];
    request.position=argv[3];
    if (argc==4) return;
    const std::string_view text=argv[5];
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
        } else json+=char(*p);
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
           operation==HOTSPLICE_VERIFY || operation==HOTSPLICE_BATCH || operation==HOTSPLICE_SPLICE_AUDIO;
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
        std::cerr<<". Verified the picture and the rest of the audio.\n";
        if (request.flags&HOTSPLICE_AUDIO_FADE)
            std::cerr<<"Overlapping sounds can cancel each other during a fade. Listen to both joins. Use --json for peak and loudness results.\n";
        if (report) json_object_put(report);
        return;
    }
    if (request.operation==HOTSPLICE_BATCH) {
        std::cerr<<"Batch finished. Each output was verified before publication.\n";
        return;
    }
    if (request.operation==HOTSPLICE_VERIFY) {
        std::cerr<<"The movie matches the saved plan.\n";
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
        std::cerr<<". Verified the rest of the picture and sound.\n";
    } else std::cerr<<"Wrote and verified the new master.\n";
    if (report) json_object_put(report);
}

std::vector<const char*> command_options(int argc,const char* const* argv,size_t positional,ApplyOptions& options) {
    std::vector<const char*> paths;
    for (int i=2;i<argc;++i) {
        if (std::string_view(argv[i]).starts_with('-')) {
            if (!options.accept(argv[i])) throw std::runtime_error(command_error(argv[i]));
        } else paths.push_back(argv[i]);
    }
    if (paths.size()!=positional)
        throw std::runtime_error("Check the file arguments with "+std::string(command_name)+" "+argv[1]+" --help.");
    return paths;
}

std::string plain_error(int status,const char* detail) {
    const std::string_view message=detail ? detail : "The operation failed.";
    if (status==HOTSPLICE_VERIFICATION_FAILED)
        return "The movie did not match the expected result. Check the master and the fix, then run again with --verbose for details.";
    if (status==HOTSPLICE_INPUT_REJECTED && (message.find("atom")!=message.npos ||
        message.find("track header")!=message.npos || message.find("mdat")!=message.npos))
        return "Hot/Splice could not read this movie layout. In your editing app, export a self-contained QuickTime MOV with ProRes picture and try again.";
    if (status==HOTSPLICE_IO_ERROR && message.starts_with("open:"))
        return "Hot/Splice could not open the selected file. Check that it exists and that you can read it, then select it again.";
    if (status==HOTSPLICE_IO_ERROR && message.starts_with("open destination directory"))
        return "Hot/Splice could not open the output folder. Choose an existing folder you can write to.";
    return std::string(message);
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

void json_result(int status,const char* data,const char* message,bool plan=false) {
    std::cout<<"{\"version\":1,\"status\":"<<status<<",\"result\":"<<(data?data:"null")
             <<",\"message\":"<<quote(message);
    if (plan && !status && data) std::cout<<",\"plan_text\":"<<quote(data);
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
    if (!prompt("Drop the finished master here and press Enter. Press Enter on a blank line to cancel.",line)) return 0;
    auto master=guided_path(line);
    if (master.empty() || !prompt("Drop the picture fix or audio file here and press Enter.",line)) return 0;
    auto donor=guided_path(line);
    if (donor.empty()) return 0;
    auto suffix=patch::platform::to_utf8(patch::platform::from_utf8(donor).extension());
    std::transform(suffix.begin(),suffix.end(),suffix.begin(),[](unsigned char ch) {
        return ch>='A' && ch<='Z' ? char(ch+'a'-'A') : char(ch);
    });
    bool audio=suffix==".wav" || suffix==".wave" || suffix==".rf64" || suffix==".bw64";
    if (!audio) {
        if (!prompt("What should this fix change? Press Enter for picture, or type audio for a sound fix.",line)) return 0;
        const auto choice=trimmed(line);
        audio=choice=="audio";
        if (!audio && !choice.empty() && choice!="picture") {
            std::cerr<<"Choose picture or audio.\n";
            return HOTSPLICE_INVALID_ARGUMENT;
        }
    }
    if (!prompt(audio ? "Where does the audio fix start? Enter a timecode or picture frame, or type sample followed by a sample number." :
                        "Where does the picture fix start? Enter a timecode or frame number. Press Enter for a full-length fix.",line)) return 0;
    auto position=std::string(trimmed(line));
    if (audio && position.empty()) return 0;
    std::string routes;
    if (audio) {
        if (!prompt("Press Enter to match the audio automatically. To place a stem on specific channels, enter master track.channel=fix track.channel (for example 2.1=1.1). Separate several matches with commas.",line)) return 0;
        routes=trimmed(line);
    }
    const auto master_path=patch::platform::from_utf8(master);
    const auto suggested=patch::platform::to_utf8(master_path.parent_path()/master_path.stem())+
                        "-fixed"+patch::platform::to_utf8(master_path.extension());
    if (!prompt("Where should the new movie go? Press Enter to use "+suggested+".",line)) return 0;
    auto output=guided_path(line);
    if (output.empty()) output=suggested;
    const bool sample=audio && position.starts_with("sample ");
    if (sample) position=std::string(trimmed(std::string_view(position).substr(7)));
    std::vector<std::string> args{invoked,"-i",master,audio ? "-audio" : "-patch",donor};
    if (sample || !position.empty()) args.insert(args.end(),{sample ? "-at-sample" : "-at",position});
    if (!routes.empty()) args.insert(args.end(),{"-map-a",routes});
    args.push_back(output);
    std::vector<const char*> argv;
    for (const auto& arg:args) argv.push_back(arg.c_str());
    patch::PreviewBinding binding;
    for (;;) {
        argv.push_back("--dry-run");
        const auto preview=run(int(argv.size()),argv.data(),&binding);
        argv.pop_back();
        if (preview) return preview==HOTSPLICE_CANCELLED ? 130 : 1;
        if (!prompt("Write this new movie? Type yes to confirm.",line) ||
            (trimmed(line)!="yes" && trimmed(line)!="y")) {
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
    bool verbose=false;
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
        } else if (std::string_view(argv[i])=="--verbose") {
            verbose=true;
        } else arguments.push_back(argv[i]);
    }
    argc=int(arguments.size());
    argv=arguments.data();
    hotsplice_request_v1 request{};
    std::string audio_routes,approved_plan;
    request.struct_size=sizeof(request);
    request.abi_version=HOTSPLICE_ABI_VERSION;
    operation_signals(interrupt);
    request.should_cancel=cancellation;
    try {
        if (duplicate_json) throw std::runtime_error("duplicate --json");
        if (duplicate_progress) throw std::runtime_error("duplicate --progress");
        if (duplicate_preview) throw std::runtime_error("Use --dry-run only once.");
        std::string_view cmd=argc>1?argv[1]:"";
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
                                   ",\"notice\":"+quote(as_is_notice)+"}";
                json_result(HOTSPLICE_OK,details.c_str(),nullptr);
            } else {
                std::cout<<"Hot/Splice "<<MEDIA_PATCH_VERSION<<" (beta)\n"<<as_is_notice<<'\n';
                if (cmd=="about") std::cout<<issue_line<<'\n';
            }
            return stdout_status(0,json);
        } else if (cmd=="splice" || cmd=="audio") {
            if (cmd=="audio") parse_audio(argc-1,argv+1,request,audio_routes);
            else parse_splice(argc-1,argv+1,request);
        } else if (cmd.starts_with('-')) {
            if (std::any_of(argv+1,argv+argc,[](const char* arg) { return std::string_view(arg)=="-audio"; }))
                parse_audio(argc,argv,request,audio_routes);
            else parse_splice(argc,argv,request);
        }
        else if ((cmd=="inspect" || cmd=="describe") && argc==3) {
            request.operation=cmd=="describe" || (!json && !verbose) ? HOTSPLICE_DESCRIBE : HOTSPLICE_INSPECT;
            request.input=argv[2];
        } else if (cmd=="timecode") {
            parse_timecode(argc,argv,request);
        } else if (cmd=="check-donor" && argc==4) {
            request.operation=HOTSPLICE_CHECK_DONOR;
            request.master=argv[2];
            request.patch=argv[3];
        } else if (cmd=="plan" && argc==7) {
            request.operation=HOTSPLICE_PLAN;
            request.master=argv[2];
            request.patch=argv[3];
            request.first=index(argv[4]);
            request.end=index(argv[5]);
            request.patch_first=index(argv[6]);
        } else if (cmd=="_apply-stdin") {
            const auto paths=command_options(argc,argv,1,options);
            if (terminal(stdin)) throw std::runtime_error("The approved plan must arrive through a pipe.");
            approved_plan=read_plan_input();
            request.operation=HOTSPLICE_APPLY;
            request.flags=options.flags|HOTSPLICE_PLAN_TEXT;
            request.input=approved_plan.c_str();
            request.output=paths[0];
        } else if (cmd=="apply" || cmd=="verify") {
            const auto paths=command_options(argc,argv,2,options);
            request.operation=cmd=="apply"?HOTSPLICE_APPLY:HOTSPLICE_VERIFY;
            request.flags=options.flags;
            request.input=paths[0];
            request.output=paths[1];
        } else if (cmd=="batch") {
            const auto paths=command_options(argc,argv,1,options);
            request.operation=HOTSPLICE_BATCH;
            request.flags=options.flags;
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
                throw std::runtime_error("Use --dry-run with splice, audio, apply, or batch.");
            request.flags|=HOTSPLICE_DRY_RUN;
        }
    } catch (const std::exception& error) {
        if (json) json_result(HOTSPLICE_INVALID_ARGUMENT,nullptr,error.what());
        else std::cerr<<command_name<<": "<<error.what()<<'\n';
        return stdout_status(HOTSPLICE_INVALID_ARGUMENT,json);
    }

    hotsplice_result_v1 result{};
    result.struct_size=sizeof(result);
    result.abi_version=HOTSPLICE_ABI_VERSION;
    const auto interactive=!json && terminal(stderr);
    const auto show_progress=detailed || (!preview && writes_or_verifies(request.operation) && interactive);
    ProgressDisplay display{json,interactive};
    if (json || show_progress) {
        request.user=&display;
        request.progress=ProgressDisplay::update;
    }
    if (show_progress) request.flags|=HOTSPLICE_DETAILED_PROGRESS;
    patch::quiet_cli_diagnostics();
    const int status=binding ? patch::execute_guided(&request,&result,*binding) : hotsplice_execute(&request,&result);
    display.clear();
    if (json) json_result(status,result.json,result.message,request.operation==HOTSPLICE_PLAN);
    else {
        if (preview && result.summary) std::cout<<result.summary<<'\n';
        else if (!status && !verbose && writes_or_verifies(request.operation)) plain_completion(request,result.json);
        else if (!status && request.operation==HOTSPLICE_PLAN && terminal(stdout))
            std::cout<<"The inputs are compatible for this range. Redirect the plan to a file to use it with apply.\n";
        else if (result.summary && request.operation==HOTSPLICE_DESCRIBE) std::cout<<result.summary;
        else if (result.summary && (request.operation==HOTSPLICE_RESOLVE_TIMECODE || request.operation==HOTSPLICE_CHECK_DONOR))
            (status ? std::cerr : std::cout)<<result.summary<<'\n';
        else if (result.summary && request.operation!=HOTSPLICE_INSPECT) std::cerr<<result.summary<<'\n';
        else if (result.json) std::cout<<result.json<<'\n';
        if (status && !(result.summary && (request.operation==HOTSPLICE_CHECK_DONOR ||
                                            (interactive && request.operation==HOTSPLICE_VERIFY))))
            std::cerr<<command_name<<": "<<(verbose && result.message ? std::string(result.message) :
                                            plain_error(status,result.message))<<'\n';
    }
    hotsplice_result_dispose(&result);
    if (binding || json || status==HOTSPLICE_INVALID_ARGUMENT) return stdout_status(status,json);
    return stdout_status(status==HOTSPLICE_CANCELLED ? 130 : status!=HOTSPLICE_OK,false);
}

#ifdef _WIN32
int wmain(int argc,wchar_t** argv) {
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
