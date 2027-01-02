// SPDX-License-Identifier: GPL-3.0-only
// Damage valid movies, plans and batch lists, then run every library operation on them.
//
//   damaged_inputs FIXTURES WORK [--seed N] [--random N] [--only CASE] [--match TEXT]
//                  [--part I/N] [--skip-systematic] [--dnx-only] [--coded-only]
//
// Case numbers are stable for a seed and fixture set, so --only repeats one case. A crash or a
// hang leaves that case's inputs in WORK. Other failures copy them to WORK/failure-CASE.
#include "hotsplice.h"
#include "../src/engine.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace fs=std::filesystem;
using Bytes=std::vector<uint8_t>;

namespace {
constexpr unsigned case_seconds=60;
constexpr uint64_t case_memory=512ull*1024*1024;
constexpr uint32_t awkward[]={0,1,2,0x7fffffff,0x80000000,0xfffffff8,0xffffffff};

uint64_t case_number=0,cases_run=0;
std::string case_name="setup",last_message;
uint64_t failures=0;
std::map<std::string,uint64_t> outcomes;

[[noreturn]] void die(const char* reason) {
    // write() is safe in a signal handler. printf is not.
    char line[256];
    const int size=std::snprintf(line,sizeof line,"\nFAIL %s: case %llu %s\n",reason,
                                 static_cast<unsigned long long>(case_number),case_name.c_str());
    (void)!write(STDERR_FILENO,line,size_t(size));
    _exit(1);
}

Bytes load(const fs::path& path) {
    std::ifstream file(path,std::ios::binary);
    if (!file) throw std::runtime_error("cannot read "+path.string());
    Bytes bytes(size_t(fs::file_size(path)));
    if (!file.read(reinterpret_cast<char*>(bytes.data()),std::streamsize(bytes.size())))
        throw std::runtime_error("cannot read "+path.string());
    return bytes;
}

void save(const fs::path& path,const Bytes& bytes) {
    fs::remove(path);
    std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
    if (!file.flush()) throw std::runtime_error("cannot write "+path.string());
}

uint32_t get32(const Bytes& b,size_t at) {
    if (at>b.size() || b.size()-at<4) throw std::runtime_error("reference reader: short field");
    return uint32_t(b[at])<<24 | uint32_t(b[at+1])<<16 | uint32_t(b[at+2])<<8 | b[at+3];
}
uint64_t get64(const Bytes& b,size_t at) { return uint64_t(get32(b,at))<<32 | get32(b,at+4); }
void put32(Bytes& b,size_t at,uint32_t v) {
    for (int i=0;i<4;++i) b.at(at+size_t(i))=uint8_t(v>>(24-8*i));
}
void append32(Bytes& b,uint32_t v) { b.resize(b.size()+4); put32(b,b.size()-4,v); }

// This reader shares no code with the library. It finds boxes to damage and
// reads back what the library published.
struct Box {
    std::string type;
    size_t at,size,header;
    std::vector<size_t> parents;
    size_t body() const { return at+header; }
    size_t end() const { return at+size; }
};

size_t child_offset(const std::string& type) {
    if (type=="stsd" || type=="dref") return 8;
    for (const char* name:{"moov","trak","mdia","minf","stbl","dinf","edts","udta","tref","gmhd"})
        if (type==name) return 0;
    if (type=="apch" || type=="ap4h" || type=="CFHD") return 78;
    if (type=="in24") return 44;
    if (type=="lpcm") return 64;
    return SIZE_MAX;
}

void walk(const Bytes& b,size_t start,size_t end,std::vector<size_t>& parents,std::vector<Box>& out) {
    while (end-start>=8) {
        uint64_t size=get32(b,start);
        size_t header=8;
        if (size==1) {
            if (end-start<16) return;
            size=get64(b,start+8);
            header=16;
        }
        if (size<header || size>end-start) return;
        Box box{std::string(b.begin()+long(start)+4,b.begin()+long(start)+8),start,size_t(size),header,parents};
        out.push_back(box);
        const auto inside=child_offset(box.type);
        if (inside<=size-header) {
            parents.push_back(start);
            walk(b,box.body()+inside,box.end(),parents,out);
            parents.pop_back();
        }
        start+=size_t(size);
    }
}
std::vector<Box> boxes(const Bytes& b) {
    std::vector<Box> result;
    std::vector<size_t> parents;
    walk(b,0,b.size(),parents,result);
    return result;
}

const Box& find(const std::vector<Box>& all,const std::string& type,size_t from,size_t end) {
    for (const auto& box:all) if (box.at>=from && box.at<end && box.type==type) return box;
    throw std::runtime_error("reference reader: missing "+type);
}

struct ReferenceTrack { std::string handler; std::vector<Bytes> samples; };

std::vector<ReferenceTrack> reference_tracks(const Bytes& b) {
    const auto all=boxes(b);
    std::vector<ReferenceTrack> result;
    for (const auto& trak:all) {
        if (trak.type!="trak") continue;
        auto in=[&](const char* type) -> const Box& { return find(all,type,trak.at,trak.end()); };
        ReferenceTrack track;
        const auto handler=in("hdlr").body()+8;
        track.handler.assign(b.begin()+long(handler),b.begin()+long(handler)+4);
        const auto sizes=in("stsz").body(),runs=in("stsc").body();
        const bool wide=std::any_of(all.begin(),all.end(),[&](const Box& box) {
            return box.type=="co64" && box.at>=trak.at && box.at<trak.end();
        });
        const auto offsets=in(wide ? "co64" : "stco").body();
        const auto fixed=get32(b,sizes+4),count=get32(b,sizes+8);
        uint32_t sample=0,run=0;
        for (uint32_t chunk=0;chunk<get32(b,offsets+4);++chunk) {
            while (run+1<get32(b,runs+4) && get32(b,runs+8+12*size_t(run+1))<=chunk+1) ++run;
            uint64_t at=wide ? get64(b,offsets+8+8*size_t(chunk)) : get32(b,offsets+8+4*size_t(chunk));
            for (uint32_t i=0;i<get32(b,runs+12+12*size_t(run));++i,++sample) {
                const uint64_t size=fixed ? fixed : get32(b,sizes+12+4*size_t(sample));
                if (at>b.size() || size>b.size()-at) throw std::runtime_error("reference reader: sample outside file");
                track.samples.emplace_back(b.begin()+long(at),b.begin()+long(at+size));
                at+=size;
            }
        }
        if (sample!=count) throw std::runtime_error("reference reader: sample count differs");
        result.push_back(std::move(track));
    }
    return result;
}

// Where the undamaged fix goes. Dependent pictures need whole groups, and their order and keyframe tables change too.
struct Placement { const char* position="2"; uint64_t first=2,end=4; } placement;
bool dependent_pictures=false;

// Everything in the index except the sizes and positions a splice has to change.
Bytes index_without_positions(const Bytes& b) {
    const auto all=boxes(b);
    Bytes result;
    for (const auto& box:all) {
        if (box.parents.empty() && box.type!="moov") continue;
        const auto is_offsets=box.type=="stco" || box.type=="co64";
        const std::string name=is_offsets ? "offs" : box.type;
        result.insert(result.end(),name.begin(),name.end());
        if (is_offsets || box.type=="stsz" || (dependent_pictures && (box.type=="ctts" || box.type=="stss" || box.type=="sdtp"))) continue;
        const auto inside=child_offset(box.type);
        const auto end=inside==SIZE_MAX ? box.end() : std::min(box.end(),box.body()+inside);
        result.insert(result.end(),b.begin()+long(box.body()),b.begin()+long(end));
    }
    return result;
}

void check_published(const Bytes& master,const Bytes& donor,const Bytes& output,size_t position) {
    auto expected=reference_tracks(master),patch=reference_tracks(donor),actual=reference_tracks(output);
    auto picture=[](std::vector<ReferenceTrack>& tracks) -> std::vector<Bytes>& {
        for (auto& track:tracks) if (track.handler=="vide") return track.samples;
        throw std::runtime_error("reference reader: no picture");
    };
    auto& before=picture(expected);
    const auto& replacement=picture(patch);
    // The fixtures have no edit list. A damaged one can hide leading frames, so accept
    // exactly one contiguous replacement at the position or later.
    bool matched=expected.size()==actual.size();
    if (matched) {
        const auto original=before;
        matched=false;
        for (size_t hidden=0;!matched && hidden+position<original.size();++hidden) {
            for (size_t skip=0;!matched && skip<replacement.size();++skip) {
                before=original;
                const auto count=replacement.size()-skip;
                if (count>original.size()-hidden-position) continue;
                std::copy(replacement.begin()+long(skip),replacement.end(),before.begin()+long(hidden+position));
                matched=true;
                for (size_t i=0;matched && i<expected.size();++i)
                    matched=expected[i].handler==actual[i].handler && expected[i].samples==actual[i].samples;
            }
        }
    }
    if (!matched) throw std::runtime_error("published samples differ from the inputs");
    if (index_without_positions(master)!=index_without_positions(output))
        throw std::runtime_error("published index differs from the master");
}

// Work directory names. Each case rewrites only the files it damages.
const fs::path clean_master="clean-master.mov",clean_donor="clean-donor.mov",master_file="master.mov",
    donor_file="donor.mov",output_file="output.mov",plan_file="plan.json",clean_plan="clean-plan.json",
    clean_output="clean-output.mov",batch_file="batch.json";

struct Result { int status; std::string json,message; };

Result execute(uint32_t operation,const std::function<void(hotsplice_request_v1&)>& fill) {
    hotsplice_request_v1 request{};
    request.struct_size=sizeof request;
    request.abi_version=HOTSPLICE_ABI_VERSION;
    request.operation=operation;
    fill(request);
    hotsplice_result_v1 result{};
    result.struct_size=sizeof result;
    result.abi_version=HOTSPLICE_ABI_VERSION;
    const int status=hotsplice_execute(&request,&result);
    Result copy{status,result.json ? result.json : "",result.message ? result.message : ""};
    hotsplice_result_dispose(&result);
    last_message=copy.message;
    if (status==HOTSPLICE_INTERNAL_ERROR) throw std::runtime_error("internal error: "+copy.message);
    if (status!=HOTSPLICE_OK && copy.message.empty()) throw std::runtime_error("refusal without a reason");
    // Every path here is ASCII, so any other byte came from the damaged file. Hot/Splice's own line breaks come
    // before one of these labels.
    std::string plain=copy.message;
    for (const char* label:{"\nYour master: ","\nYour fix: ","\nTo fix it: ","\nExport settings: ","\nTechnical detail: "})
        if (const auto at=plain.find(label); at!=std::string::npos) plain.erase(at,1);
    for (const auto& text:{plain,copy.json})
        if (std::any_of(text.begin(),text.end(),[](unsigned char c) { return c<32 || c>126; }))
            throw std::runtime_error("damaged bytes reached a message or JSON");
    return copy;
}

Result splice(const fs::path& master,const fs::path& donor,const char* position,uint32_t flags=0) {
    fs::remove(output_file);
    auto result=execute(HOTSPLICE_SPLICE,[&](auto& request) {
        request.master=master.c_str();
        request.patch=donor.c_str();
        request.position=position;
        request.output=output_file.c_str();
        request.flags=flags;
    });
    if (fs::exists(output_file)!=(result.status==HOTSPLICE_OK))
        throw std::runtime_error("output presence differs from the reported result");
    return result;
}

uint64_t peak_memory() {
    rusage usage{};
    getrusage(RUSAGE_SELF,&usage);
#ifdef __APPLE__
    return uint64_t(usage.ru_maxrss);
#else
    return uint64_t(usage.ru_maxrss)*1024;
#endif
}

struct Options { uint64_t seed=1,random=20000,only=UINT64_MAX,part=0,parts=1; std::string match{}; bool systematic=true,dnx_only=false,coded_only=false; } options;

// Run one case and record how it ended. Return without running when --only names another case.
void run(const std::string& kind,const std::string& name,const std::function<int()>& work) {
    ++case_number;
    if (options.only!=UINT64_MAX && options.only!=case_number) return;
    if (kind!="control" && name.find(options.match)==std::string::npos) return;
    if (kind!="control" && case_number%options.parts!=options.part) return;
    case_name=kind+": "+name;
    std::string failure;
    const auto memory=peak_memory();
    const auto started=std::chrono::steady_clock::now();
    alarm(case_seconds);
    try {
        const int status=work();
        ++outcomes[kind+(status==HOTSPLICE_OK ? " accepted" : " refused")];
        if (options.only!=UINT64_MAX || !options.match.empty())
            std::printf("case %llu %s: status %d in %.2f s %s\n",static_cast<unsigned long long>(case_number),
                        case_name.c_str(),status,
                        std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count(),last_message.c_str());
    } catch (const std::exception& error) { failure=error.what(); }
    alarm(0);
    ++cases_run;
    if (failure.empty() && peak_memory()>memory+case_memory)
        failure="memory grew by "+std::to_string((peak_memory()-memory)>>20)+" MiB";
    for (const auto& entry:fs::directory_iterator("."))
        if (entry.path().filename().string().starts_with(".media-patch-")) {
            failure+=" temporary file left behind";
            fs::remove(entry.path());
        }
    if (failure.empty()) return;
    ++failures;
    std::printf("FAIL case %llu %s: %s\n",static_cast<unsigned long long>(case_number),
                case_name.c_str(),failure.c_str());
    std::fflush(stdout);
    const fs::path kept="failure-"+std::to_string(case_number);
    fs::create_directory(kept);
    for (const auto& file:{master_file,donor_file,output_file,plan_file,batch_file})
        if (fs::is_regular_file(file)) fs::copy_file(file,kept/file);
}

int damaged_master(const Bytes& bytes,const Bytes& donor) {
    save(master_file,bytes);
    execute(HOTSPLICE_DESCRIBE,[](auto& request) { request.input=master_file.c_str(); });
    const auto result=splice(master_file,clean_donor,placement.position,dependent_pictures ? 0 : HOTSPLICE_FULL_DECODE);
    if (result.status==HOTSPLICE_OK) check_published(bytes,donor,load(output_file),placement.first);
    if (load(master_file)!=bytes) throw std::runtime_error("the master changed");
    return result.status;
}

int damaged_donor(const Bytes& master,const Bytes& bytes) {
    save(donor_file,bytes);
    execute(HOTSPLICE_CHECK_DONOR,[](auto& request) {
        request.master=clean_master.c_str();
        request.patch=donor_file.c_str();
    });
    const auto result=splice(clean_master,donor_file,placement.position);
    if (result.status==HOTSPLICE_OK) check_published(master,bytes,load(output_file),placement.first);
    if (load(donor_file)!=bytes) throw std::runtime_error("the donor changed");
    return result.status;
}

// The media box can state the same extent with a 32-bit or a 64-bit size. Only its
// header changes then, and players read the same samples.
bool same_except_media_header(const Bytes& a,Bytes b) {
    if (a.size()!=b.size()) return false;
    const auto all=boxes(a);
    const auto& media=find(all,"mdat",0,a.size());
    std::copy(a.begin()+long(media.at),a.begin()+long(media.body()),b.begin()+long(media.at));
    return a==b;
}

// verify must never accept a movie that differs from the one the plan describes.
int damaged_output(const Bytes& good,const Bytes& bytes) {
    save(output_file,bytes);
    const auto result=execute(HOTSPLICE_VERIFY,[](auto& request) {
        request.input=clean_plan.c_str();
        request.output=output_file.c_str();
        request.flags=dependent_pictures ? 0 : HOTSPLICE_FULL_DECODE;
    });
    if (result.status==HOTSPLICE_OK && !same_except_media_header(good,bytes)) throw std::runtime_error("verify accepted a damaged movie");
    return result.status;
}

int damaged_plan(const Bytes& good,const Bytes& good_output,const Bytes& bytes) {
    save(plan_file,bytes);
    fs::remove(output_file);
    const auto result=execute(HOTSPLICE_APPLY,[](auto& request) {
        request.input=plan_file.c_str();
        request.output=output_file.c_str();
    });
    if (fs::exists(output_file)!=(result.status==HOTSPLICE_OK))
        throw std::runtime_error("output presence differs from the reported result");
    if (result.status==HOTSPLICE_OK) {
        auto text=bytes;
        while (!text.empty() && (text.back()=='\n' || text.back()=='\r')) text.pop_back();
        // On a case-insensitive disk, a path with different letter case names the same file.
        const auto same_letter=[](uint8_t x,uint8_t y) { return std::tolower(x)==std::tolower(y); };
        if (!std::equal(text.begin(),text.end(),good.begin(),good.end(),same_letter))
            throw std::runtime_error("an edited plan was accepted");
        if (load(output_file)!=good_output) throw std::runtime_error("the same plan wrote a different movie");
    }
    return result.status;
}

int damaged_batch(const Bytes& bytes) {
    save(batch_file,bytes);
    fs::remove(output_file);
    return execute(HOTSPLICE_BATCH,[](auto& request) { request.input=batch_file.c_str(); }).status;
}

// Insert bytes and grow every enclosing box. Media positions stay valid when the index is last.
void insert(Bytes& b,size_t at,const Bytes& extra,const std::vector<size_t>& parents) {
    b.insert(b.begin()+long(at),extra.begin(),extra.end());
    for (auto parent:parents) put32(b,parent,get32(b,parent)+uint32_t(extra.size()));
}
void erase(Bytes& b,const Box& box) {
    for (auto parent:box.parents) put32(b,parent,get32(b,parent)-uint32_t(box.size));
    b.erase(b.begin()+long(box.at),b.begin()+long(box.end()));
}
void replace_body(Bytes& b,const Box& box,const Bytes& body) {
    Bytes whole;
    append32(whole,uint32_t(body.size()+8));
    whole.insert(whole.end(),box.type.begin(),box.type.end());
    whole.insert(whole.end(),body.begin(),body.end());
    erase(b,box);
    insert(b,box.at,whole,box.parents);
}

Bytes nested(const char* type,size_t levels) {
    Bytes result;
    for (size_t i=0;i<levels;++i) {
        append32(result,uint32_t((levels-i)*8));
        result.insert(result.end(),type,type+4);
    }
    return result;
}

using Target=std::function<int(const Bytes&)>;

void systematic(const std::string& kind,const Bytes& good,const Target& target) {
    const auto all=boxes(good);
    std::set<size_t> ends;
    for (const auto& box:all)
        for (size_t end:{box.at,box.at+4,box.body(),box.end()-1,box.end()})
            if (end<good.size()) ends.insert(end);
    for (auto end:ends)
        run(kind,"truncate at "+std::to_string(end),[&] { return target(Bytes(good.begin(),good.begin()+long(end))); });
    for (const auto& box:all) {
        const auto where=box.type+"@"+std::to_string(box.at);
        std::vector<uint32_t> sizes(std::begin(awkward),std::end(awkward));
        for (uint32_t size:{7u,8u,15u,16u,uint32_t(box.size-1),uint32_t(box.size+1),uint32_t(box.size-4)}) sizes.push_back(size);
        for (auto size:sizes)
            run(kind,where+" size "+std::to_string(size),[&] {
                auto b=good;
                put32(b,box.at,size);
                return target(b);
            });
        run(kind,where+" removed",[&] { auto b=good; erase(b,box); return target(b); });
        run(kind,where+" emptied",[&] { auto b=good; replace_body(b,box,{}); return target(b); });
        run(kind,where+" repeated",[&] {
            auto b=good;
            insert(b,box.end(),Bytes(good.begin()+long(box.at),good.begin()+long(box.end())),box.parents);
            return target(b);
        });
        for (size_t field=0;field<24 && box.body()+field*4+4<=box.end();++field)
            for (auto value:awkward)
                run(kind,where+" word "+std::to_string(field)+"="+std::to_string(value),[&] {
                    auto b=good;
                    put32(b,box.body()+field*4,value);
                    return target(b);
                });
    }
}

const Box& picture_box(const std::vector<Box>& all,const Bytes& b,const char* type) {
    for (const auto& trak:all) {
        if (trak.type!="trak") continue;
        const auto& handler=find(all,"hdlr",trak.at,trak.end());
        if (std::memcmp(b.data()+handler.body()+8,"vide",4)==0) return find(all,type,trak.at,trak.end());
    }
    throw std::runtime_error("no picture track");
}

// Damage that a random change is unlikely to reach. The index must be the last box.
void shaped(const std::string& kind,const Bytes& good,const Target& target) {
    const auto all=boxes(good);
    const auto& moov=find(all,"moov",0,good.size());
    const auto& mdat=find(all,"mdat",0,good.size());

    for (size_t levels:{1,7,8,9,64,20000})
        for (const char* type:{"udta","trak","moov","stbl"})
            run(kind,std::to_string(levels)+" nested "+type,[&] {
                auto b=good;
                insert(b,moov.end(),nested(type,levels),{moov.at});
                return target(b);
            });

    run(kind,"every chunk at one position",[&] {
        auto b=good;
        for (const auto& box:all)
            if (box.type=="stco")
                for (uint32_t i=0;i<get32(good,box.body()+4);++i) put32(b,box.body()+8+4*size_t(i),uint32_t(mdat.body()));
        return target(b);
    });

    // A few megabytes of table entries that all reuse one stretch of media.
    run(kind,"overlapping picture chunks claim a huge frame count",[&] {
        constexpr uint32_t chunks=200000,frame=36;
        const auto per_chunk=uint32_t((mdat.size-mdat.header)/frame);
        const auto samples=chunks*per_chunk;
        auto b=good;
        Bytes sizes(4),runs(4),offsets(4),times(4);
        append32(sizes,frame); append32(sizes,samples);
        append32(runs,1); append32(runs,1); append32(runs,per_chunk); append32(runs,1);
        append32(offsets,chunks);
        for (uint32_t i=0;i<chunks;++i) append32(offsets,uint32_t(mdat.body()));
        append32(times,1); append32(times,samples); append32(times,1);
        put32(b,picture_box(all,good,"mdhd").body()+16,samples);
        // Edit from the end of the file so earlier positions stay valid.
        std::vector<std::pair<const Box*,Bytes*>> edits{{&picture_box(all,good,"stsz"),&sizes},
            {&picture_box(all,good,"stsc"),&runs},{&picture_box(all,good,"stco"),&offsets},
            {&picture_box(all,good,"stts"),&times}};
        std::sort(edits.begin(),edits.end(),[](auto& x,auto& y) { return x.first->at>y.first->at; });
        for (auto& [box,body]:edits) replace_body(b,*box,*body);
        const auto scale=get32(good,picture_box(all,good,"mdhd").body()+12);
        const auto movie_scale=get32(good,find(all,"mvhd",0,good.size()).body()+12);
        const auto duration=uint32_t(uint64_t(samples)*movie_scale/scale);
        put32(b,find(all,"mvhd",0,good.size()).body()+16,std::max(duration,get32(good,find(all,"mvhd",0,good.size()).body()+16)));
        put32(b,picture_box(all,good,"tkhd").body()+20,duration);
        return target(b);
    });

    // The H.26x fixtures have no caption track to copy.
    for (uint32_t copies:dependent_pictures ? std::vector<uint32_t>{} : std::vector<uint32_t>{100u,900u,3000u,20000u})
        run(kind,std::to_string(copies)+" extra empty tracks",[&] {
            // Copy the caption track, then give every copy its own ID and empty samples
            // that sit on one unused byte at the end of the media.
            const Box* source=nullptr;
            for (const auto& box:all)
                if (box.type=="trak" && box.end()<=good.size()) {
                    const auto handler=good.data()+find(all,"hdlr",box.at,box.end()).body()+8;
                    if (!std::memcmp(handler,"sbtl",4) || !std::memcmp(handler,"text",4)) source=&box;
                }
            if (!source) throw std::runtime_error("no caption track");
            Bytes track(good.begin()+long(source->at),good.begin()+long(source->end()));
            auto inner=boxes(track);
            Bytes sizes(4); append32(sizes,0); append32(sizes,get32(track,find(inner,"stsz",0,track.size()).body()+8));
            sizes.resize(12+4*size_t(get32(sizes,8)));
            replace_body(track,find(inner,"stsz",0,track.size()),sizes);
            inner=boxes(track);
            const auto& offsets=find(inner,"stco",0,track.size());
            for (uint32_t i=0;i<get32(track,offsets.body()+4);++i)
                put32(track,offsets.body()+8+4*size_t(i),uint32_t(mdat.end()));
            const auto id=find(inner,"tkhd",0,track.size()).body()+12;
            Bytes extra;
            extra.reserve(size_t(copies)*track.size());
            for (uint32_t i=0;i<copies;++i) {
                put32(track,id,1000+i);
                extra.insert(extra.end(),track.begin(),track.end());
            }
            auto b=good;
            insert(b,moov.end(),extra,{moov.at});
            insert(b,mdat.end(),Bytes(1),{mdat.at});
            const auto status=target(b);
            // FFmpeg cannot open these, so the reader has to refuse them before anything is written.
            if (copies>1000 && status!=HOTSPLICE_INPUT_REJECTED)
                throw std::runtime_error("too many tracks were not refused up front");
            return status;
        });

    run(kind,"trailing small boxes",[&] {
        auto b=good;
        for (int i=0;i<100000;++i) { append32(b,8); b.insert(b.end(),{'f','r','e','e'}); }
        return target(b);
    });
    run(kind,"trailing zeros",[&] { auto b=good; b.resize(b.size()+4096); return target(b); });
    for (const char* text:{"","\0","RIFF\0\0\0\0WAVE","ftyp"})
        run(kind,"tiny file",[&] { return target(Bytes(text,text+std::strlen(text))); });
}

class Mutator {
public:
    Mutator(uint64_t seed) : random(seed) {}
    size_t below(size_t limit) { return limit ? size_t(random()%limit) : 0; }

    Bytes movie(const Bytes& good) {
        auto b=good;
        for (size_t edits=1+below(4);edits--;) {
            const auto all=boxes(b);
            if (all.empty()) break;
            const auto& box=all[below(all.size())];
            const auto body=box.size-box.header;
            switch (below(10)) {
            case 0: b[below(b.size())]^=uint8_t(1u<<below(8)); break;
            case 1: b.resize(below(b.size()+1)); break;
            case 2: put32(b,box.at,uint32_t(value(box.size))); break;
            case 3: erase(b,box); break;
            case 4:
                insert(b,box.end(),Bytes(b.begin()+long(box.at),b.begin()+long(box.end())),box.parents);
                break;
            case 5: {   // Copy one box's contents over another of the same type.
                const auto& other=all[below(all.size())];
                if (other.type==box.type && other.at!=box.at) {
                    const auto count=std::min(body,other.size-other.header);
                    const Bytes from(b.begin()+long(other.body()),b.begin()+long(other.body()+count));
                    std::copy(from.begin(),from.end(),b.begin()+long(box.body()));
                }
                break;
            }
            case 6: if (body) b[box.body()+below(std::min<size_t>(body,128))]=uint8_t(random()); break;
            default:
                if (body>=4) {
                    const auto at=box.body()+4*below(std::min<size_t>(body/4,64));
                    put32(b,at,uint32_t(value(get32(b,at))));
                }
            }
        }
        return b;
    }

    Bytes text(const Bytes& good,size_t keep_from) {
        Bytes b(good.begin(),good.begin()+long(keep_from));
        const char* pieces[]={"{","}","[","]","\"","\\u0000","\\ud800","-1","18446744073709551616","1e999","null",
                              ",",":","NaN","/*","\xff","0","\"version\":2,"};
        for (size_t edits=1+below(3);edits--;) {
            const auto at=below(b.size()+1);
            switch (below(5)) {
            case 0: if (at<b.size()) b[at]=uint8_t(random()); break;
            case 1: b.erase(b.begin()+long(at),b.begin()+long(at+below(std::min<size_t>(b.size()-at,40)+1))); break;
            case 2: {
                const std::string piece=pieces[below(std::size(pieces))];
                b.insert(b.begin()+long(at),piece.begin(),piece.end());
                break;
            }
            case 3: if (at<b.size()) b[at]=uint8_t('0'+below(10)); break;
            default: {
                const auto count=below(std::min<size_t>(b.size()-at,200)+1);
                const Bytes part(b.begin()+long(at),b.begin()+long(at+count));
                b.insert(b.begin()+long(at),part.begin(),part.end());
            }
            }
        }
        b.insert(b.end(),good.begin()+long(keep_from),good.end());
        return b;
    }

private:
    std::mt19937_64 random;
    uint64_t value(uint64_t old) {
        switch (below(4)) {
        case 0: return awkward[below(std::size(awkward))];
        case 1: return old+below(17)-8;
        case 2: return old*(1+below(5));
        default: return random();
        }
    }
};

Bytes bytes_of(const std::string& text) { return Bytes(text.begin(),text.end()); }

void run_set(const fs::path& fixtures,const std::string& set) {
    const auto master=load(fixtures/(set+"-master.mov")),donor=load(fixtures/(set+"-donor.mov"));
    save(clean_master,master);
    save(clean_donor,donor);
    const auto planned=execute(HOTSPLICE_PLAN,[](auto& request) {
        request.master=clean_master.c_str();
        request.patch=clean_donor.c_str();
        request.first=placement.first;
        request.end=placement.end;
    });
    if (planned.status) throw std::runtime_error("cannot plan with the undamaged fixtures: "+planned.message);
    const auto plan=bytes_of(planned.json);
    save(clean_plan,plan);
    fs::remove(clean_output);
    const auto applied=execute(HOTSPLICE_APPLY,[](auto& request) {
        request.input=clean_plan.c_str();
        request.output=clean_output.c_str();
    });
    if (applied.status) throw std::runtime_error("cannot patch the undamaged fixtures: "+applied.message);
    const auto output=load(clean_output);
    // The list ends with the output name. Random text edits stop before it.
    const auto head=bytes_of("[{\"master\":\"clean-master.mov\",\"patch\":\"clean-donor.mov\",\"at\":\""+std::string(placement.position)+"\",");
    auto batch=head;
    const auto tail=bytes_of("\"output\":\"output.mov\"}]");
    batch.insert(batch.end(),tail.begin(),tail.end());

    const Target as_master=[&](const Bytes& b) { return damaged_master(b,donor); };
    const Target as_donor=[&](const Bytes& b) { return damaged_donor(master,b); };
    const Target as_output=[&](const Bytes& b) { return damaged_output(output,b); };
    const Target as_plan=[&](const Bytes& b) { return damaged_plan(plan,output,b); };

    // Undamaged files must pass, or the refusals below prove nothing.
    auto accepted=[](int status) {
        if (status) throw std::runtime_error("an undamaged input was refused");
        return status;
    };
    run("control","master",[&] { return accepted(as_master(master)); });
    run("control","donor",[&] { return accepted(as_donor(donor)); });
    run("control","verify",[&] { return accepted(as_output(output)); });
    run("control","plan",[&] { return accepted(as_plan(plan)); });
    run("control","batch",[&] { return accepted(damaged_batch(batch)); });

    if (options.systematic) {
        systematic("master",master,as_master);
        systematic("donor",donor,as_donor);
        systematic("verify",output,as_output);
        const auto all=boxes(master);
        if (find(all,"moov",0,master.size()).end()==master.size()) shaped("master",master,as_master);
        if (find(boxes(donor),"moov",0,donor.size()).end()==donor.size()) shaped("donor",donor,as_donor);
        // A plan names absolute paths and file IDs. Use a fixed count so its length cannot shift case numbers.
        constexpr size_t cuts=1500;
        for (size_t i=0;i<cuts;++i) {
            const auto end=i*plan.size()/cuts;
            run("plan","truncate at "+std::to_string(end),[&] { return as_plan(Bytes(plan.begin(),plan.begin()+long(end))); });
        }
        run("plan","path in different letter case",[&] {
            auto b=plan;
            const std::string name="clean-master.mov";
            *std::search(b.begin(),b.end(),name.begin(),name.end())='C';
            return as_plan(b);
        });
        run("verify","media size stated in 32 bits",[&] {
            auto b=output;
            put32(b,find(boxes(output),"mdat",0,output.size()).at,uint32_t(find(boxes(output),"mdat",0,output.size()).size));
            return as_output(b);
        });
        for (size_t end=0;end<batch.size();++end)
            run("batch","truncate at "+std::to_string(end),[&] { return damaged_batch(Bytes(batch.begin(),batch.begin()+long(end))); });
        for (const char* opening:{"[","{\"a\":","{\"master\":{\"path\":"}) {
            std::string deep;
            while (deep.size()<60000) deep+=opening;
            run("plan",std::string("nested ")+opening,[&] { return as_plan(bytes_of(deep)); });
            run("batch",std::string("nested ")+opening,[&] { return damaged_batch(bytes_of(deep)); });
        }
        run("batch","many entries that are not splices",[&] {
            std::string list="[";
            while (list.size()<1000000) list+="{},";
            return damaged_batch(bytes_of(list+"{}]"));
        });
        // Things that are not regular files must be refused at once.
        run("master","named pipe",[&] {
            fs::remove(master_file);
            if (mkfifo(master_file.c_str(),0600)) throw std::runtime_error("mkfifo failed");
            const auto status=splice(master_file,clean_donor,placement.position).status;
            fs::remove(master_file);
            return status;
        });
        run("master","directory",[&] { return splice(".",clean_donor,placement.position).status; });
        run("master","symbolic link to itself",[&] {
            fs::remove(master_file);
            fs::create_symlink(master_file,master_file);
            const auto status=splice(master_file,clean_donor,placement.position).status;
            fs::remove(master_file);
            return status;
        });
    }
    for (uint64_t i=0;i<options.random;++i) {
        Mutator mutate(options.seed*0x9e3779b97f4a7c15ull+case_number);
        switch (i%10) {
        case 0: case 1: case 2: case 3:
            run("master","random",[&] { return as_master(mutate.movie(master)); }); break;
        case 4: case 5: case 6:
            run("donor","random",[&] { return as_donor(mutate.movie(donor)); }); break;
        case 7: run("verify","random",[&] { return as_output(mutate.movie(output)); }); break;
        case 8: run("plan","random",[&] { return as_plan(mutate.text(plan,plan.size())); }); break;
        default: run("batch","random",[&] { return damaged_batch(mutate.text(batch,head.size())); });
        }
    }
}

void run_wave_donors(const fs::path& fixtures) {
    const auto master=load(fixtures/"hq-master.mov");
    save(clean_master,master);
    for (const std::string wrapper:{"wav","bwf","rf64"}) {
        const auto wave=load(fixtures/(wrapper+"-donor.wav"));
        const auto chunk=[&](std::string_view type) {
            const auto it=std::search(wave.begin(),wave.end(),type.begin(),type.end());
            if (it==wave.end()) throw std::runtime_error("missing WAVE control chunk");
            return size_t(it-wave.begin());
        };
        auto apply=[&](const Bytes& bytes,bool accepted) {
            save(donor_file,bytes);
            fs::remove(output_file);
            const auto result=execute(HOTSPLICE_SPLICE_AUDIO,[](auto& request) {
                request.master=clean_master.c_str();
                request.patch=donor_file.c_str();
                request.output=output_file.c_str();
                request.input="1.2=1.1";
                request.flags=HOTSPLICE_AUDIO_SAMPLE_START;
                request.end=1;
            });
            if ((result.status==HOTSPLICE_OK)!=accepted || fs::exists(output_file)!=accepted)
                throw std::runtime_error("WAVE control had an unexpected publication result: "+result.message);
            if (load(donor_file)!=bytes || load(clean_master)!=master)
                throw std::runtime_error("WAVE control changed an input");
            return result.status;
        };
        run("WAVE control",wrapper,[&] {
            const auto status=apply(wave,true);
            auto original=reference_tracks(master);
            const auto actual=reference_tracks(load(output_file));
            const auto audio=std::find_if(original.begin(),original.end(),[](const ReferenceTrack& t) { return t.handler=="soun"; });
            if (audio==original.end() || audio->samples.empty() || audio->samples.front().size()!=6)
                throw std::runtime_error("unexpected PCM control layout");
            std::copy_n(wave.begin()+long(chunk("data")+8),3,audio->samples.front().begin()+3);
            if (actual.size()!=original.size()) throw std::runtime_error("track count changed");
            for (size_t i=0;i<actual.size();++i)
                if (actual[i].handler!=original[i].handler || actual[i].samples!=original[i].samples)
                    throw std::runtime_error("WAVE control differs from the expected samples");
            return status;
        });
        if (!options.systematic) continue;
        for (const auto cut:std::set<size_t>{0,11,chunk("fmt ")+7,chunk("data")+9,wave.size()-1})
            run("WAVE truncated",wrapper+" at "+std::to_string(cut),[&] {
                return apply(Bytes(wave.begin(),wave.begin()+long(cut)),false);
            });
        for (const auto type:{"fmt ","data"})
            run("WAVE invalid size",wrapper+" "+type,[&] {
                auto bytes=wave;
                std::fill_n(bytes.begin()+long(chunk(type)+4),4,0xfe);
                return apply(bytes,false);
            });
        if (wrapper=="bwf") run("WAVE short bext",wrapper,[&] {
            auto bytes=wave;
            std::fill_n(bytes.begin()+long(chunk("bext")+4),4,0);
            return apply(bytes,false);
        });
        if (wrapper=="rf64") run("WAVE bad ds64 count",wrapper,[&] {
            auto bytes=wave;
            std::fill_n(bytes.begin()+long(chunk("ds64")+24),8,0xff);
            return apply(bytes,false);
        });
    }
}
}

int main(int argc,char** argv) {
    try {
        if (argc<3) throw std::runtime_error("usage: damaged_inputs FIXTURES NEW_WORK_DIRECTORY [options]");
        const auto fixtures=fs::absolute(argv[1]);
        for (int i=3;i<argc;++i) {
            const std::string arg=argv[i];
            auto number=[&] {
                if (++i>=argc) throw std::runtime_error("missing value for "+arg);
                return std::stoull(argv[i]);
            };
            if (arg=="--seed") options.seed=number();
            else if (arg=="--random") options.random=number();
            else if (arg=="--only") options.only=number();
            else if (arg=="--match" && i+1<argc) options.match=argv[++i];
            else if (arg=="--part") {
                char slash{};
                if (++i>=argc || std::sscanf(argv[i],"%llu%c%llu",reinterpret_cast<unsigned long long*>(&options.part),
                                             &slash,reinterpret_cast<unsigned long long*>(&options.parts))!=3 ||
                    slash!='/' || options.part>=options.parts)
                    throw std::runtime_error("use --part I/N with I below N");
            }
            else if (arg=="--skip-systematic") options.systematic=false;
            else if (arg=="--dnx-only") options.dnx_only=true;
            else if (arg=="--coded-only") options.coded_only=true;
            else throw std::runtime_error("unknown option "+arg);
        }
        fs::create_directories(argv[2]);
        fs::current_path(argv[2]);
        if (!fs::is_empty(".")) throw std::runtime_error("the work directory must be empty");
        std::signal(SIGALRM,[](int) { die("no result within the time limit"); });
        patch::quiet_cli_diagnostics();
        if (!options.dnx_only && !options.coded_only) {
            for (const char* set:{"hq","alpha","surround","lpcm","interlaced"}) run_set(fixtures,set);
            run_wave_donors(fixtures);
        }
        // Append new fixture sets to keep the existing case numbers stable.
        if (!options.coded_only) for (const char* set:{"dnxhd","dnxhr","dnxhr-uhd","dnxhd-fields","dnxhr-rgb","dnxhr-sd","dnxhr-8k",
                             "dnxhr-12bit","dnxhr-resolve","dnxhr-adaptive","dnxhr-wide",
                             "cfyuv","cfrgb","cfrgba"}) run_set(fixtures,set);
        dependent_pictures=true;
        placement={"4",4,8};
        for (const char* set:{"h264-mov","h264-mp4","h265-mov","h265-mp4"}) run_set(fixtures,set);
        for (const auto& [name,count]:outcomes)
            std::printf("%-18s %llu\n",name.c_str(),static_cast<unsigned long long>(count));
        std::printf("%llu cases, %llu failures, peak memory %llu MiB\n",static_cast<unsigned long long>(cases_run),
                    static_cast<unsigned long long>(failures),static_cast<unsigned long long>(peak_memory()>>20));
        return failures ? 1 : 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"damaged_inputs: %s\n",error.what());
        return 2;
    }
}
