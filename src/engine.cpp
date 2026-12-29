// SPDX-License-Identifier: GPL-3.0-only
#include "engine.hpp"
#include "internal.hpp"
#include "audio.hpp"
#include <json-c/json.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <numeric>
#include <sstream>
#include <tuple>

extern "C" {
#include <libavutil/mathematics.h>
}

namespace patch {
void Callbacks::check() const {
    if (request.should_cancel && request.should_cancel(request.user))
        throw Failure(HOTSPLICE_CANCELLED,"operation cancelled");
}

void Callbacks::phase(hotsplice_phase phase) const {
    last_update=0;
    if (request.progress) {
        const hotsplice_progress_v1 event{sizeof(event),HOTSPLICE_ABI_VERSION,
                                         uint32_t(phase),0,job_index,job_count};
        request.progress(request.user,&event);
    }
    if (phase!=HOTSPLICE_COMPLETE) check();
}

bool Callbacks::has_details() const {
    return request.progress && (request.flags & HOTSPLICE_DETAILED_PROGRESS);
}

void Callbacks::update(hotsplice_phase phase,uint64_t done,uint64_t total) const {
    if (!has_details() || !total) return;
    const auto progress=std::clamp(uint32_t(double(done)/double(total)*10000.0),1u,10000u);
    if (progress<=last_update) return;
    last_update=progress;
    const hotsplice_progress_v1 event{sizeof(event),HOTSPLICE_ABI_VERSION,
                                     uint32_t(phase),progress,job_index,job_count};
    request.progress(request.user,&event);
}

void require(bool condition, std::string_view detail) {
    if (!condition) throw std::runtime_error(std::string(detail));
}
File::File(const std::string& path) : File(platform::open_input(platform::from_utf8(path))) {}
File::File(platform::Handle owned_fd) : fd(owned_fd) {
    try {
        initial=platform::file_info(fd);
    } catch (...) {
        platform::close(fd);
        throw;
    }
}
File::~File() { platform::close(fd); }
uint64_t File::size() const { return initial.size; }
void File::read(uint64_t at, uint8_t* dest, size_t count) const {
    require(at <= size() && count <= size()-at,"read outside file");
    while (count) {
        auto n=platform::read_at(fd,at,dest,count);
        require(n != 0,"unexpected end of file");
        read_bytes.fetch_add(n,std::memory_order_relaxed);
        at += n;
        dest += n;
        count -= n;
    }
}
Bytes File::read(uint64_t at, size_t count) const {
    Bytes result(count);
    read(at,result.data(),count);
    return result;
}
void File::unchanged() const {
    require(initial.same_snapshot(platform::file_info(fd)),"file changed during operation");
}
std::string File::identity(const Callbacks& callbacks) const {
    platform::Sha256 state;
    Bytes block(1024*1024);
    for (uint64_t pos=0;pos<size();) {
        callbacks.check();
        auto count=std::min<uint64_t>(size()-pos,block.size());
        read(pos,block.data(),count);
        state.update(block.data(),count);
        pos+=count;
    }
    auto digest=state.finish();
    unchanged();
    std::ostringstream hex;
    for (unsigned byte : digest) hex << std::hex << std::setw(2) << std::setfill('0') << byte;
    return hex.str();
}
namespace {
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
Json object() { return Json(json_object_new_object(),json_object_put); }
void set(Json& o,const char* key,json_object* value) {
    require(value && json_object_object_add(o.get(),key,value) == 0,"JSON allocation failed");
}
void num(Json& o,const char* key,uint64_t n) { set(o,key,json_object_new_uint64(n)); }
void str(Json& o,const char* key,const std::string& s) {
    set(o,key,json_object_new_string_len(s.data(),int(s.size())));
}
void real(Json& o,const char* key,double value) { set(o,key,json_object_new_double(value)); }
std::string dump(const Json& o) { return json_object_to_json_string_ext(o.get(),JSON_C_TO_STRING_PLAIN); }
Report report(const Json& data) {
    std::ostringstream summary;
    json_object_object_foreach(data.get(),key,value) {
        if (std::string_view(key)=="credit") continue;
        if (summary.tellp()>0) summary<<' ';
        summary<<key<<'=';
        if (json_object_is_type(value,json_type_double)) summary<<json_object_get_double(value);
        else summary<<json_object_get_string(value);
    }
    json_object* credit{};
    if (json_object_object_get_ex(data.get(),"credit",&credit))
        summary<<'\n'<<json_object_get_string(credit);
    return {dump(data),summary.str()};
}
json_object* field(json_object* o,const char* name,json_type type) {
    json_object* result{};
    require(json_object_object_get_ex(o,name,&result) && json_object_is_type(result,type),
            "invalid plan field " + std::string(name));
    return result;
}
std::string get_str(json_object* o,const char* key) {
    auto* value=field(o,key,json_type_string);
    auto* s=json_object_get_string(value);
    std::string result(s,size_t(json_object_get_string_len(value)));
    require(result.find('\0') == std::string::npos,"NUL in path");
    return result;
}
uint64_t get_num(json_object* o,const char* key) {
    auto* value=field(o,key,json_type_int);
    require(json_object_get_int64(value)>=0,"negative plan index");
    return json_object_get_uint64(value);
}

bool aliases(const File& a, const File& b) {
    return a.initial.same_file(b.initial);
}
std::string absolute(const std::string& p) {
    return platform::to_utf8(std::filesystem::absolute(platform::from_utf8(p)));
}

std::string label_for(uint64_t frame,const Track& track) {
    const auto fps=unsigned(track.nominal_fps);
    if (track.drop_frame) {
        const auto skipped=fps/15;
        const auto block=fps*600-9*skipped;
        const auto remainder=frame%block;
        frame+=9*skipped*(frame/block);
        if (remainder>=skipped) frame+=skipped*((remainder-skipped)/(fps*60-skipped));
    }
    const auto seconds=frame/fps;
    std::ostringstream text;
    text<<std::setfill('0')<<std::setw(2)<<seconds/3600<<':'
        <<std::setw(2)<<seconds/60%60<<':'<<std::setw(2)<<seconds%60
        <<(track.drop_frame?';':':')<<std::setw(fps>=100?3:2)<<frame%fps;
    return text.str();
}

bool has_picture_timecode(const Movie& movie) {
    return movie.linked_timecode && matches_picture_clock(movie.tracks[Video],movie.tracks[Timecode]);
}

bool clock_covers(const Movie& movie,uint64_t frame) {
    return frame<movie.timecode_frames && has_picture_timecode(movie);
}

std::string picture_profile(const Track& video) {
    const std::pair<std::string_view,std::string_view> profiles[]{
        {"apco","ProRes 422 Proxy"},{"apcs","ProRes 422 LT"},{"apcn","ProRes 422"},
        {"apch","ProRes 422 HQ"},{"ap4h","ProRes 4444"},{"ap4x","ProRes 4444 XQ"}};
    const auto profile=std::find_if(std::begin(profiles),std::end(profiles),[&](const auto& type) {
        return type.first==video.codec;
    });
    return profile==std::end(profiles) ? "ProRes" : std::string(profile->second);
}

const char* scan_name(const Track& video) {
    return video.field_type==1 ? "Top field first" : video.field_type==2 ? "Bottom field first" : "Progressive";
}

void describe_pcm(Json& entry,const PcmFormat& pcm) {
    num(entry,"channels",pcm.channels);
    num(entry,"sample_rate",pcm.rate);
    num(entry,"bits_per_sample",pcm.bits);
    str(entry,"sample_type",pcm.floating ? "float" : "integer");
    str(entry,"byte_order",pcm.big_endian ? "big-endian" : "little-endian");
    auto* labels=json_object_new_array();
    set(entry,"channel_labels",labels);
    for (const auto label:pcm.labels)
        require(json_object_array_add(labels,json_object_new_string_len(label.data(),int(label.size())))==0,
                "JSON allocation failed");
}

Json render_settings(const Track& video) {
    auto result=object();
    const auto divisor=std::gcd(video.scale,video.delta);
    str(result,"container","QuickTime MOV");
    str(result,"codec",picture_profile(video));
    num(result,"width",video.width);
    num(result,"height",video.height);
    num(result,"rate_numerator",video.scale/divisor);
    num(result,"rate_denominator",video.delta/divisor);
    str(result,"scan",scan_name(video));
    set(result,"alpha",json_object_new_boolean(video.alpha_mode!=0));
    num(result,"bitstream_color_primaries",video.prores_format[1]);
    num(result,"bitstream_color_transfer",video.prores_format[2]);
    num(result,"bitstream_color_matrix",video.prores_format[3]);
    for (const auto& atom:video.video_extensions) {
        if (atom.type=="pasp") {
            num(result,"pixel_aspect_numerator",u32(atom.data,0));
            num(result,"pixel_aspect_denominator",u32(atom.data,4));
        }
        if (atom.type=="colr") {
            num(result,"mov_color_primaries",uint16_t(atom.data[4]<<8 | atom.data[5]));
            num(result,"mov_color_transfer",uint16_t(atom.data[6]<<8 | atom.data[7]));
            num(result,"mov_color_matrix",uint16_t(atom.data[8]<<8 | atom.data[9]));
            if (atom.data.size()==11) str(result,"color_range",atom.data[10]&0x80 ? "full" : "video");
        }
    }
    return result;
}

uint64_t frame_at_timecode(const Movie& movie,TimecodePosition label,int64_t slate_offset=0) {
    const auto& track=movie.tracks[Timecode];
    if (!has_picture_timecode(movie))
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,
                      "The master has no matching picture timecode. Use a zero-based frame with -at.");
    const auto minute=label.hours*60+label.minutes;
    const auto seconds=minute*60+label.seconds;
    if (label.frames>=track.nominal_fps || label.drop_frame!=track.drop_frame)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,track.nominal_fps==24?
                      "Use 24 fps non-drop timecode with colons and a frame from 00 through 23.":
                      "This timecode differs from the master rate or drop-frame mode. Match the master or use a zero-based frame.");
    auto counter=int64_t(seconds)*track.nominal_fps+label.frames;
    if (track.drop_frame) {
        const auto skipped=unsigned(track.nominal_fps/15);
        counter-=skipped*(minute-minute/10);
        if (minute%10 && !label.seconds && label.frames<skipped) {
            const auto next=label_for(uint64_t(counter+skipped-label.frames),track);
            const auto message="This drop-frame label is skipped. Use "+next+" or a zero-based frame.";
            throw Failure(HOTSPLICE_INVALID_ARGUMENT,message.c_str());
        }
    }
    const auto requested=counter-int64_t(movie.timecode);
    require(requested>=0 && clock_covers(movie,uint64_t(requested)),
            "The linked timecode does not cover this label in the master. Use a zero-based frame with -at.");
    const auto frame=requested+slate_offset;
    const auto frames=movie.tracks[Video].visible_samples();
    require(frame>=0 && uint64_t(frame)<frames,
            "This position falls outside the master range. Use a timecode within the master or a zero-based frame.");
    require(clock_covers(movie,uint64_t(frame)),
            "The slate offset moves this label outside the linked timecode. Use a zero-based frame with -at.");
    return uint64_t(frame);
}

struct Inputs {
    std::string master_path,donor_path;
    File master_fd,donor_fd;
    Movie master,donor;
    Range range,requested;
    Inputs(std::string m,std::string d,Range r) : Inputs(m,d) {
        set_range(r);
    }
    Inputs(std::string m,std::string d,std::optional<Position> placement) : Inputs(m,d) {
        uint64_t count=donor.tracks[Video].visible_samples();
        uint64_t samples=master.tracks[Video].visible_samples();
        if (!placement && count!=samples)
            throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Enter the first frame to replace with -at FRAME or -at TIMECODE. Run hotsplice describe MASTER to check the range.");
        const auto position=placement.value_or(Position{});
        const auto first=position.timecode ? frame_at_timecode(master,*position.timecode) : position.frame;
        require(first<samples && count<=samples-first,"The patch runs past the end of the master. Choose an earlier -at position or export a shorter donor.");
        set_range({first,first+count,0});
    }
    Span video(uint64_t i) const {
        if (range.uses_donor(i))
            return donor.tracks[Video].frames.at(range.donor_first+i-range.first);
        return master.tracks[Video].frames.at(i);
    }
    void unchanged() const { master_fd.unchanged(); donor_fd.unchanged(); }

private:
    Inputs(const std::string& m,const std::string& d)
        : master_path(absolute(m)),donor_path(absolute(d)),master_fd(master_path),donor_fd(donor_path),
          master(master_fd),donor(donor_fd),range{},requested{} {
        require(!aliases(master_fd,donor_fd),"master and donor alias");
    }
    void set_range(Range r) {
        const auto& source=master.tracks[Video];
        const auto& patch=donor.tracks[Video];
        require(r.first < r.end && r.end <= source.visible_samples() &&
                r.donor_first <= patch.visible_samples() &&
                r.end-r.first <= patch.visible_samples()-r.donor_first,"invalid half-open range");
        check_video_compatibility(master,donor);
        requested=r;
        range={r.first+source.first_visible_sample(),r.end+source.first_visible_sample(),
               r.donor_first+patch.first_visible_sample()};
    }
};

Json describe(const std::string& path,const Movie& movie,const Callbacks& callbacks) {
    auto result=object();
    str(result,"path",path);
    str(result,"sha256",movie.file.identity(callbacks));
    num(result,"bytes",movie.file.size());
    num(result,"device",movie.file.initial.device);
    num(result,"inode",movie.file.initial.inode);
    if (movie.file.initial.inode_high) num(result,"inode_high",movie.file.initial.inode_high);
    num(result,"frames",movie.tracks[Video].visible_samples());
    if (movie.tracks[Video].media_start)
        num(result,"hidden_leading_frames",movie.tracks[Video].first_visible_sample());
    num(result,"video_timescale",movie.tracks[Video].scale);
    num(result,"video_frame_ticks",movie.tracks[Video].delta);
    num(result,"movie_timescale",movie.movie_scale);
    num(result,"audio_timescale",movie.tracks[Audio].scale);
    num(result,"pcm_frames",movie.tracks[Audio].samples);
    num(result,"timecode_timescale",movie.tracks[Timecode].scale);
    num(result,"timecode_start_frame",movie.timecode);
    return result;
}

Json serialize(const Inputs& input,const Callbacks& callbacks,uint64_t version=2) {
    auto result=object();
    num(result,"version",version);
    set(result,"master",describe(input.master_path,input.master,callbacks).release());
    set(result,"donor",describe(input.donor_path,input.donor,callbacks).release());
    const auto first_visible=input.master.tracks[Video].first_visible_sample();
    num(result,"first",input.range.first-first_visible);
    num(result,"end",input.range.end-first_visible);
    num(result,"donor_first",input.range.donor_first-input.donor.tracks[Video].first_visible_sample());
    auto* mapping=json_object_new_array();
    set(result,"video_copy_map",mapping);
    auto add=[&](const char* source,uint64_t first,uint64_t end,uint64_t source_first) {
        if (first==end) return;
        auto item=object();
        str(item,"input",source);
        num(item,"output_first",first);
        num(item,"output_end",end);
        num(item,"input_first",source_first);
        json_object_array_add(mapping,item.release());
    };
    add("master",0,input.range.first,0);
    add("donor",input.range.first,input.range.end,input.range.donor_first);
    add("master",input.range.end,input.master.tracks[Video].samples,input.range.end);
    str(result,"pcm_copy","master");
    str(result,"timecode_copy","master");
    if (version==2) {
        auto edit=object();
        str(edit,"kind","picture");
        num(edit,"first",input.range.first-first_visible);
        num(edit,"end",input.range.end-first_visible);
        num(edit,"donor_first",input.range.donor_first-input.donor.tracks[Video].first_visible_sample());
        if (clock_covers(input.master,input.requested.first)) {
            const auto& clock=input.master.tracks[Timecode];
            str(edit,"first_timecode",label_for(input.master.timecode+input.range.first-first_visible,clock));
            if (clock_covers(input.master,input.requested.end-1))
                str(edit,"last_timecode",label_for(input.master.timecode+input.range.end-first_visible-1,clock));
        }
        auto* edits=json_object_new_array();
        set(result,"edits",edits);
        require(json_object_array_add(edits,edit.release())==0,"JSON allocation failed");
    }
    return result;
}

std::unique_ptr<Inputs> load_plan_text(std::string received,const Callbacks& callbacks) {
    require(!received.empty() && received.size() <= 65536,"invalid plan size");
    if (received.back()=='\n') {
        received.pop_back();
        if (!received.empty() && received.back()=='\r') received.pop_back();
    }
    auto parser=std::unique_ptr<json_tokener,decltype(&json_tokener_free)>(
        json_tokener_new_ex(16),json_tokener_free);
    require(bool(parser),"JSON parser allocation failed");
    json_tokener_set_flags(parser.get(),JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json parsed(json_tokener_parse_ex(parser.get(),received.c_str(),int(received.size()+1)),json_object_put);
    require(parsed && json_tokener_get_error(parser.get())==json_tokener_success &&
            json_object_is_type(parsed.get(),json_type_object),"invalid JSON plan");
    auto* root=parsed.get();
    const auto version=get_num(root,"version");
    require(version==1 || version==2,"Unsupported plan format. Generate a new plan with this copy of Hot/Splice.");
    auto input=std::make_unique<Inputs>(get_str(field(root,"master",json_type_object),"path"),
        get_str(field(root,"donor",json_type_object),"path"),
        Range{get_num(root,"first"),get_num(root,"end"),get_num(root,"donor_first")});
    require(received==dump(serialize(*input,callbacks,version)),"stale, edited or noncanonical plan");
    return input;
}

std::unique_ptr<Inputs> load_plan(const std::string& path,const Callbacks& callbacks) {
    File file(path);
    require(file.size() && file.size() <= 65536,"invalid plan size");
    const auto bytes=file.read(0,file.size());
    auto input=load_plan_text(std::string(bytes.begin(),bytes.end()),callbacks);
    file.unchanged();
    return input;
}

void write_all(platform::Handle fd,const Bytes& bytes,size_t count) {
    size_t pos=0;
    while (pos<count) {
        auto written=platform::append(fd,bytes.data()+pos,count-pos);
        require(written!=0,"zero-byte write");
        pos+=written;
    }
}

struct Map {
    struct Copy { const File* file; Span source; };
    std::vector<Copy> copies;
    Bytes metadata;
    uint64_t media_size{};

    explicit Map(const Inputs& input) {
        std::vector<std::vector<uint64_t>> offsets(input.master.tracks.size());
        std::vector<uint32_t> sizes(input.master.tracks[Video].samples);
        struct Item { size_t track; size_t index; const Chunk* chunk; };
        std::vector<Item> items;
        for (size_t j=0;j<input.master.tracks.size();++j) {
            const auto& track=input.master.tracks[j];
            offsets[j].resize(track.chunks.size());
            for (size_t i=0;i<track.chunks.size();++i) items.push_back({j,i,&track.chunks[i]});
        }
        std::sort(items.begin(),items.end(),[](auto a,auto b) {
            return a.chunk->bytes.offset<b.chunk->bytes.offset;
        });
        uint64_t pos=input.master.ftyp.size()+16;
        auto add=[&](const File& file,Span bytes) {
            if (!copies.empty() && copies.back().file==&file &&
                copies.back().source.offset+copies.back().source.size==bytes.offset)
                copies.back().source.size+=bytes.size;
            else copies.push_back({&file,bytes});
            require(bytes.size<=uint64_t(INT64_MAX)-pos,"output size overflow");
            pos+=bytes.size;
            media_size+=bytes.size;
        };
        for (const auto& item:items) {
            const auto& chunk=*item.chunk;
            offsets[item.track][item.index]=pos;
            if (item.track!=Video) {
                add(input.master_fd,chunk.bytes);
                continue;
            }
            for (uint64_t i=chunk.first;i<uint64_t(chunk.first)+chunk.count;++i) {
                auto span=input.video(i);
                sizes[i]=uint32_t(span.size);
                add(input.range.uses_donor(i)?input.donor_fd:input.master_fd,span);
            }
        }
        metadata=input.master.mapped_metadata(offsets,sizes).encode();
        if (input.master.faststart) {
            // All emitted chunk offsets have fixed 64-bit widths, so moving
            // the index ahead of the media does not change the index length.
            const auto index_size=metadata.size();
            for (auto& track:offsets) {
                for (auto& offset:track) offset+=index_size;
            }
            metadata=input.master.mapped_metadata(offsets,sizes).encode();
            require(metadata.size()==index_size,"Movie index size changed while planning faststart output.");
        }
    }
};

void copy_media(platform::Handle fd,const Inputs& input,const Map& map,const Callbacks& callbacks) {
    write_all(fd,input.master.ftyp,input.master.ftyp.size());
    if (input.master.faststart) write_all(fd,map.metadata,map.metadata.size());
    Bytes header{0,0,0,1,'m','d','a','t'};
    append64(header,map.media_size+16);
    write_all(fd,header,header.size());
    Bytes block(1024*1024);
    uint64_t copied=0;
    for (const auto& copy:map.copies) {
        for (uint64_t pos=0;pos<copy.source.size;) {
            callbacks.check();
            auto count=std::min<uint64_t>(copy.source.size-pos,block.size());
            copy.file->read(copy.source.offset+pos,block.data(),count);
            write_all(fd,block,count);
            pos+=count;
            copied+=count;
            callbacks.update(HOTSPLICE_WRITING,copied,map.media_size);
        }
    }
    if (!input.master.faststart) write_all(fd,map.metadata,map.metadata.size());
    write_all(fd,input.master.file_meta,input.master.file_meta.size());
}

uint64_t output_size(const Inputs& input,const Map& map) {
    const auto size=input.master.ftyp.size()+16+map.media_size+map.metadata.size()+input.master.file_meta.size();
    require(size<=uint64_t(INT64_MAX),"The new movie exceeds the supported file size.");
    return size;
}

struct AttributeMismatch : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void check_attributes(const File& master,const File& output,bool private_candidate) {
    auto attrs=platform::attributes(master.fd);
    auto actual=platform::attributes(output.fd);
    if (private_candidate) {
        auto changes_permissions=[](const platform::Attribute& attr){return attr.controls_permissions;};
        std::erase_if(attrs,changes_permissions);
        std::erase_if(actual,changes_permissions);
    }
    auto mismatch=std::mismatch(attrs.begin(),attrs.end(),actual.begin(),actual.end());
    if (mismatch.second!=actual.end() && (mismatch.first==attrs.end() ||
        std::tie(mismatch.second->kind,mismatch.second->name)<std::tie(mismatch.first->kind,mismatch.first->name)))
        throw AttributeMismatch("The output has an extra file attribute: "+mismatch.second->name);
    if (mismatch.first!=attrs.end())
        throw AttributeMismatch("Output file attribute differs from the master: "+mismatch.first->name);
}

uint64_t check(const Inputs& input,const Movie& movie,const Map& map,Verification verification,
               const Callbacks& callbacks) {
    const auto& output=movie.file;
    require(!aliases(input.master_fd,output) && !aliases(input.donor_fd,output),"output aliases input");
    verify_mov_identity(input.master_fd,output,callbacks);
    require(movie.faststart==input.master.faststart && movie.metadata.encode()==map.metadata &&
            movie.ftyp==input.master.ftyp && movie.file_meta==input.master.file_meta &&
            movie.timecode==input.master.timecode,
            "output metadata, offsets or timecode differ");
    require(output.size()==output_size(input,map),"output length differs from copy map");
    const auto& range=input.range;
    uint64_t samples=input.master.tracks[Video].samples;
    DecodeWindow decode{0,samples};
    if (verification==Verification::SeamDecode)
        decode={range.first-(range.first>0),range.end+(range.end<samples)};
    independent_verify(input.master,input.donor,movie,range,decode,callbacks);
    if (input.master.tracks[Video].media_edit || input.donor.tracks[Video].media_edit)
        independent_verify_display(input.master,input.donor,movie,input.requested,callbacks);
    input.unchanged();
    output.unchanged();
    return decode.end-decode.first;
}

const char* verification_name(Verification verification) {
    return verification==Verification::FullDecode?"full-decode":"seam-decode";
}

class Destination {
public:
    explicit Destination(const std::string& output) : Destination(platform::from_utf8(output)) {}
    ~Destination() {
        if (writer!=platform::invalid_handle) {
            if (!temporary.empty()) dir.remove_if_owned(temporary,writer);
            platform::close(writer);
        }
    }
    platform::Handle create() {
        probe_publication();
        dir.begin_staging();
        writer=create_named(temporary,".media-patch-",true);
        return writer;
    }
    void check_space(uint64_t bytes) const { dir.check_space(bytes); }
    platform::FileInfo directory_identity() const { return dir.identity(); }
    void check_preview(uint64_t bytes) const { dir.check_preview(bytes); }
    platform::FileInfo prepare_permissions(platform::Handle writer,const File& candidate,const File& master) {
        candidate.unchanged();
        auto attrs=platform::attributes(master.fd);
        std::erase_if(attrs,[](const platform::Attribute& attr){return !attr.controls_permissions;});
        dir.make_public(writer,attrs);
        auto ready=platform::file_info(candidate.fd);
        require(ready.same_file(candidate.initial) && ready.size==candidate.initial.size &&
                ready.modified==candidate.initial.modified &&
                ready.modified_fraction==candidate.initial.modified_fraction,
                "candidate content changed while setting permissions");
        check_attributes(master,candidate,false);
        return ready;
    }
    void publish(const File& candidate) {
        require(platform::file_info(writer).same_file(candidate.initial),"The writer no longer refers to the verified file.");
        if (!dir.rename_exclusive(temporary,name,writer,"publish without overwrite"))
            throw Failure(HOTSPLICE_DESTINATION_EXISTS,"publish without overwrite: destination already exists");
        temporary.clear();
        dir.flush();
    }
private:
    platform::Directory dir;
    std::string name,temporary;
    platform::Handle writer=platform::invalid_handle;

    explicit Destination(const std::filesystem::path& path)
        : dir(path.has_parent_path()?path.parent_path():std::filesystem::path(".")),
          name(platform::to_utf8(path.filename())) {
        require(!name.empty() && name!="." && name!="..","invalid destination name");
        if (dir.exists(name))
            throw Failure(HOTSPLICE_DESTINATION_EXISTS,"The destination already exists. Choose a new output filename.");
    }

    platform::Handle create_named(std::string& owned_name,std::string_view prefix,bool private_file) {
        for (int attempt=0;attempt<16;++attempt) {
            auto candidate=std::string(prefix)+std::to_string(platform::random_name_value())+".tmp";
            auto fd=dir.create(candidate,private_file);
            if (fd!=platform::invalid_handle) {
                owned_name=std::move(candidate);
                return fd;
            }
        }
        throw std::runtime_error("temporary name collision limit");
    }

    void probe_publication() {
        struct Probe {
            const platform::Directory& dir;
            std::string name{};
            platform::Handle handle=platform::invalid_handle;
            ~Probe() {
                if (handle!=platform::invalid_handle) {
                    if (!name.empty()) dir.remove_if_owned(name,handle);
                    platform::close(handle);
                }
            }
            void remove() {
                require(dir.remove_if_owned(name,handle),"Could not remove the original output probe.");
                platform::close(handle);
                handle=platform::invalid_handle;
                name.clear();
            }
        } source{dir},occupied{dir};
        source.handle=create_named(source.name,".media-patch-probe-",false);
        dir.remember_public_permissions(source.handle);
        occupied.handle=create_named(occupied.name,".media-patch-probe-",true);
        require(!dir.rename_exclusive(source.name,occupied.name,source.handle,"probe exclusive rename at destination"),
                "probe exclusive rename overwrote an existing file");
        auto vacant=occupied.name;
        occupied.remove();
        require(dir.rename_exclusive(source.name,vacant,source.handle,"probe exclusive rename to a vacant name"),
                "probe exclusive rename: destination suddenly exists");
        source.name=std::move(vacant);
        source.remove();
    }
};

void confirm_preview(const Callbacks& callbacks,const Destination& destination,const File& master,
                     const File& donor,const std::string& master_digest,const std::string& donor_digest,
                     Json selection) {
    auto* binding=callbacks.binding;
    if (!binding) return;
    const auto& request=callbacks.request;
    const auto source=[](const char* path,const File& file,const std::string& digest) {
        auto identity=object();
        str(identity,"path",absolute(path));
        str(identity,"sha256",digest);
        num(identity,"device",file.initial.device);
        num(identity,"inode",file.initial.inode);
        num(identity,"inode_high",file.initial.inode_high);
        num(identity,"modified",file.initial.modified);
        num(identity,"modified_fraction",file.initial.modified_fraction);
        num(identity,"changed",file.initial.changed);
        num(identity,"changed_fraction",file.initial.changed_fraction);
        return identity;
    };
    auto snapshot=object();
    set(snapshot,"master",source(request.master,master,master_digest).release());
    set(snapshot,"donor",source(request.patch,donor,donor_digest).release());
    str(snapshot,"output",absolute(request.output));
    const auto directory=destination.directory_identity();
    num(snapshot,"directory_device",directory.device);
    num(snapshot,"directory_inode",directory.inode);
    num(snapshot,"directory_inode_high",directory.inode_high);
    num(snapshot,"flags",request.flags & ~(HOTSPLICE_DRY_RUN|HOTSPLICE_DETAILED_PROGRESS));
    num(snapshot,"operation",request.operation);
    set(snapshot,"selection",selection.release());
    master.unchanged();
    donor.unchanged();
    auto canonical=dump(snapshot);
    if (request.flags&HOTSPLICE_DRY_RUN) binding->snapshot=std::move(canonical);
    else if (canonical!=binding->snapshot)
        throw Failure(HOTSPLICE_INPUT_REJECTED,"The master, fix, or output folder changed since the preview.");
    else binding->matched=true;
}

using Clock = std::chrono::steady_clock;
double seconds(Clock::time_point begin,Clock::time_point end) {
    return std::chrono::duration<double>(end-begin).count();
}

template<class Work>
auto verification_gate(Work work) {
    try {
        return work();
    } catch (const Failure&) {
        throw;
    } catch (const std::system_error&) {
        throw;
    } catch (const std::runtime_error& error) {
        throw Failure(HOTSPLICE_VERIFICATION_FAILED,error.what());
    }
}

struct Publication {
    Clock::time_point identified,copied,verified,finished;
    uint64_t decoded,candidate_reads;
};

template<class Write,class Check,class CheckInputs>
Publication publish_verified(Destination& destination,const File& master,uint64_t size,const Callbacks& callbacks,
                             Write write,Check check_candidate,CheckInputs check_inputs) {
    destination.check_space(size);
    auto identified=Clock::now();
    callbacks.phase(HOTSPLICE_WRITING);
    auto fd=destination.create();
    write(fd);
    auto attrs=platform::attributes(master.fd);
    std::erase_if(attrs,[](const platform::Attribute& attr){return attr.controls_permissions;});
    platform::set_attributes(fd,attrs);
    auto copied=Clock::now();
    callbacks.phase(HOTSPLICE_VERIFYING);
    File candidate(platform::open_readback(fd));
    uint64_t decoded=verification_gate([&] {
        check_attributes(master,candidate,true);
        return check_candidate(candidate);
    });
    auto verified=Clock::now();
    callbacks.phase(HOTSPLICE_PUBLISHING);
    auto ready=destination.prepare_permissions(fd,candidate,master);
    platform::flush_file(fd);
    require(ready.same_snapshot(platform::file_info(fd)),"file changed during operation");
    check_inputs();
    callbacks.check();
    destination.publish(candidate);
    return {identified,copied,verified,Clock::now(),decoded,candidate.read_bytes.load(std::memory_order_relaxed)};
}

Report write_verify_publish(Destination& destination,const Inputs& input,const Map& map,
                            Verification verification,Clock::time_point start,const Callbacks& callbacks) {
    const auto size=output_size(input,map);
    const auto result=publish_verified(destination,input.master_fd,size,callbacks,
        [&](platform::Handle fd) { copy_media(fd,input,map,callbacks); },
        [&](const File& candidate) { return check(input,Movie(candidate),map,verification,callbacks); },
        [&] { input.unchanged(); });
    auto data=object();
    str(data,"verification",verification_name(verification));
    num(data,"decoded_frames",result.decoded);
    set(data,"mov_metadata_verified",json_object_new_boolean(true));
    num(data,"first_frame",input.requested.first);
    num(data,"frames_replaced",input.requested.end-input.requested.first);
    if (clock_covers(input.master,input.requested.first))
        str(data,"first_timecode",label_for(input.master.timecode+input.requested.first,input.master.tracks[Timecode]));
    real(data,"identity_and_plan_s",seconds(start,result.identified));
    real(data,"copy_s",seconds(result.identified,result.copied));
    real(data,"verify_s",seconds(result.copied,result.verified));
    real(data,"flush_publish_s",seconds(result.verified,result.finished));
    real(data,"total_s",seconds(start,result.finished));
    num(data,"source_copy_bytes",map.media_size);
    num(data,"output_bytes",size);
    num(data,"master_read_bytes",input.master_fd.read_bytes.load(std::memory_order_relaxed));
    num(data,"donor_read_bytes",input.donor_fd.read_bytes.load(std::memory_order_relaxed));
    num(data,"candidate_read_bytes",result.candidate_reads);
    str(data,"copy_mode","full-write");
    str(data,"credit","Made with Hot/Splice");
    callbacks.phase(HOTSPLICE_COMPLETE);
    return report(data);
}

void preview_timecode(std::string& summary,Json& details,const Movie& master,uint64_t first,uint64_t last) {
    if (!clock_covers(master,first)) return;
    const auto& clock=master.tracks[Timecode];
    const auto first_label=label_for(master.timecode+first,clock);
    str(details,"first_timecode",first_label);
    summary+="\n  Starts at "+first_label+".";
    if (clock_covers(master,last)) {
        const auto last_label=label_for(master.timecode+last,clock);
        str(details,"last_timecode",last_label);
        summary+=" Last affected frame: "+last_label+".";
    }
}

template<class LoadInputs>
Report apply_to(const std::string& output,Verification verification,
                const Callbacks& callbacks,LoadInputs load_inputs) {
    auto start=Clock::now();
    callbacks.phase(HOTSPLICE_PREPARING);
    const bool preview=callbacks.request.flags&HOTSPLICE_DRY_RUN;
    Destination destination(output);
    auto input=load_inputs();
    if (callbacks.binding) {
        auto selection=object();
        num(selection,"first",input->requested.first);
        num(selection,"end",input->requested.end);
        num(selection,"donor_first",input->requested.donor_first);
        num(selection,"donor_frames",input->donor.tracks[Video].visible_samples());
        const auto master_digest=input->master_fd.identity(callbacks);
        const auto donor_digest=input->donor_fd.identity(callbacks);
        confirm_preview(callbacks,destination,input->master_fd,input->donor_fd,master_digest,donor_digest,
                        std::move(selection));
    }
    if (preview) {
        const auto range=input->requested;
        const auto bytes=output_size(*input,Map(*input));
        destination.check_preview(bytes);
        auto details=object();
        set(details,"dry_run",json_object_new_boolean(true));
        str(details,"output",output);
        str(details,"verification",verification_name(verification));
        num(details,"first_frame",range.first);
        num(details,"end_frame_exclusive",range.end);
        num(details,"donor_first_frame",range.donor_first);
        num(details,"output_bytes",bytes);
        input->unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        auto summary="Would replace master frames "+std::to_string(range.first)+" through "+
                     std::to_string(range.end-1)+" from donor frame "+std::to_string(range.donor_first)+".";
        preview_timecode(summary,details,input->master,range.first,range.end-1);
        return {dump(details),summary+"\nOutput " + output + "\nPreview only."};
    }
    return write_verify_publish(destination,*input,Map(*input),verification,start,callbacks);
}
}

Report inspect(const std::string& path,bool include_identity,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    auto p=absolute(path);
    File file(p);
    if (is_wave(file)) {
        Wave wave(file);
        auto result=object();
        str(result,"container","WAVE");
        num(result,"audio_samples",wave.samples);
        describe_pcm(result,wave.pcm);
        if (!wave.channel_names.empty()) {
            auto* names=json_object_new_array();
            set(result,"channel_names",names);
            for (const auto& name:wave.channel_names)
                require(json_object_array_add(names,name.empty() ? nullptr : json_object_new_string(name.c_str()))==0,
                        "JSON allocation failed");
        }
        if (wave.time_reference) num(result,"bext_time_reference",*wave.time_reference);
        if (include_identity) str(result,"sha256",file.identity(callbacks));
        std::ostringstream summary;
        summary<<wave.pcm.bits<<"-bit "<<(wave.pcm.floating ? "float" : "integer")<<" PCM in WAVE\n"
               <<wave.pcm.rate<<" Hz, "<<wave.pcm.channels<<(wave.pcm.channels==1 ? " channel" : " channels")
               <<", "<<wave.samples<<" sample frames\n";
        if (wave.time_reference) summary<<"Broadcast WAVE starts at sample "<<*wave.time_reference<<" from midnight.\n";
        for (size_t channel=0;channel<wave.channel_names.size();++channel)
            if (!wave.channel_names[channel].empty())
                summary<<"Channel "<<channel+1<<" ("<<wave.channel_names[channel]<<")\n";
        file.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),summary.str()};
    }
    Movie movie(file,MovieUse::Inspect);
    if (!movie.tracks[Video].id) {
        auto result=object();
        str(result,"container","QuickTime MOV");
        auto* tracks=json_object_new_array();
        set(result,"tracks",tracks);
        std::ostringstream summary;
        summary<<"Audio in QuickTime MOV\n";
        unsigned number=0;
        for (const auto index:movie.track_order) {
            const auto& track=movie.tracks[index];
            if (!track.audio_handler) continue;
            auto entry=object();
            num(entry,"audio_track",++number);
            if (!track.handler_name.empty()) str(entry,"name",track.handler_name);
            summary<<"Audio track "<<number;
            if (!track.handler_name.empty()) summary<<" ("<<track.handler_name<<")";
            if (track.kind==Audio) {
                describe_pcm(entry,track.pcm);
                summary<<", "<<track.pcm.channels<<(track.pcm.channels==1 ? " channel" : " channels")
                       <<", "<<track.pcm.rate<<" Hz";
            }
            summary<<'\n';
            require(json_object_array_add(tracks,entry.release())==0,"JSON allocation failed");
        }
        if (include_identity) str(result,"sha256",file.identity(callbacks));
        file.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),summary.str()};
    }
    auto result=include_identity ? describe(p,movie,callbacks) : object();
    const auto& video=movie.tracks[Video];
    const auto& timecode=movie.tracks[Timecode];
    const auto divisor=std::gcd(video.scale,video.delta);
    const auto numerator=video.scale/divisor,denominator=video.delta/divisor;
    const auto format=picture_profile(video);
    const auto scan=scan_name(video);
    num(result,"frames",video.visible_samples());
    set(result,"picture",render_settings(video).release());
    const auto clock=clock_covers(movie,0);
    const auto start=clock ? label_for(movie.timecode,timecode) : std::string{};
    if (clock) str(result,"start_timecode",start);

    auto* tracks=json_object_new_array();
    set(result,"tracks",tracks);
    size_t retained=0;
    bool captions=false;
    unsigned audio_number=0;
    for (const auto index:movie.track_order) {
        const auto& track=movie.tracks[index];
        if (!track.id) continue;
        auto entry=object();
        const char* kind=track.kind==Video ? "picture" : track.kind==Audio ? "pcm" :
                         track.kind==Timecode ? "timecode" : "retained";
        str(entry,"kind",kind);
        if (std::all_of(track.codec.begin(),track.codec.end(),[](unsigned char c) { return c>=32 && c<=126; }))
            str(entry,"codec",track.codec);
        if (track.audio_handler) {
            num(entry,"audio_track",++audio_number);
            if (!track.handler_name.empty()) str(entry,"name",track.handler_name);
        }
        if (track.kind==Audio) describe_pcm(entry,track.pcm);
        require(json_object_array_add(tracks,entry.release())==0,"JSON allocation failed");
        if (track.kind!=Video) ++retained;
        captions|=track.codec=="c608" || track.codec=="c708" || track.codec=="text" || track.codec=="tx3g";
    }
    const auto hdr_transfer=[](uint16_t transfer) { return transfer==16 || transfer==18; };
    const auto hdr=hdr_transfer(video.prores_format[2]) ||
        std::any_of(video.video_extensions.begin(),video.video_extensions.end(),[hdr_transfer](const Atom& atom) {
            return atom.type=="mdcv" || atom.type=="clli" ||
                   (atom.type=="colr" && hdr_transfer(uint16_t(atom.data[6]<<8 | atom.data[7])));
        });
    set(result,"has_captions_or_subtitles",json_object_new_boolean(captions));
    set(result,"has_hdr_signaling",json_object_new_boolean(hdr));
    if (include_identity) {
        auto* flags=json_object_new_array();
        set(result,"prores_frame_header_high_nibbles",flags);
        for (unsigned value=0;value<16;++value)
            if (video.prores_flag_nibbles&(1u<<value))
                require(json_object_array_add(flags,json_object_new_int(value))==0,"JSON allocation failed");
    }
    std::ostringstream summary;
    summary<<format<<" in MOV\n"<<video.width<<" × "<<video.height<<" pixels, ";
    if (denominator==1) summary<<numerator;
    else summary<<std::fixed<<std::setprecision(3)<<double(numerator)/denominator;
    const auto frames=video.visible_samples();
    summary<<" fps, "<<scan<<'\n'<<frames<<(frames==1 ? " picture frame\n" : " picture frames\n");
    if (clock) summary<<"Picture timecode starts at "<<start<<'\n';
    else summary<<"Use a zero-based frame to place a patch.\n";
    audio_number=0;
    for (const auto index:movie.track_order) {
        const auto& track=movie.tracks[index];
        if (!track.audio_handler) continue;
        summary<<"Audio track "<<++audio_number;
        if (!track.handler_name.empty()) summary<<" ("<<track.handler_name<<")";
        if (track.kind==Audio)
            summary<<", "<<track.pcm.channels<<(track.pcm.channels==1 ? " channel" : " channels")
                   <<", "<<track.pcm.rate<<" Hz";
        summary<<'\n';
    }
    if (retained) summary<<retained<<(retained==1 ? " other track is" : " other tracks are")<<" copied from the master.\n";
    if (captions) summary<<"Caption or subtitle track present.\n";
    if (hdr) summary<<"HDR signaling is present. Use a donor with matching color settings.\n";
    file.unchanged();
    callbacks.phase(HOTSPLICE_COMPLETE);
    return {dump(result),summary.str()};
}

Report check_donor(const std::string& master_path,const std::string& donor_path,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    auto result=object();
    const char* input_role="master";
    auto refuse=[&](std::string_view code,const std::string& detail,int status,std::string summary) {
        set(result,"compatible",json_object_new_boolean(false));
        str(result,"reason_code",std::string(code));
        str(result,"reason",detail);
        return Report{dump(result),std::move(summary),status,detail};
    };
    try {
        File master_file(absolute(master_path));
        Movie master(master_file);
        const auto& picture=master.tracks[Video];
        set(result,"render_settings",render_settings(picture).release());
        num(result,"master_frames",picture.visible_samples());
        input_role="donor";
        File donor_file(absolute(donor_path));
        if (aliases(master_file,donor_file))
            return refuse("same_input","The master and donor refer to the same file.",HOTSPLICE_INPUT_REJECTED,
                          "Choose a separate movie for the replacement.");
        Movie donor(donor_file);
        const auto donor_frames=donor.tracks[Video].visible_samples();
        num(result,"donor_frames",donor_frames);
        check_video_compatibility(master,donor);
        if (donor_frames>picture.visible_samples())
            return refuse("donor_exceeds_master","The replacement is longer than the master.",HOTSPLICE_INPUT_REJECTED,
                          "The replacement is longer than the master. Export only the pictures you want to replace.");
        master_file.unchanged();
        donor_file.unchanged();
        set(result,"compatible",json_object_new_boolean(true));
        num(result,"earliest_start_frame",0);
        num(result,"latest_start_frame",picture.visible_samples()-donor_frames);
        num(result,"earliest_end_frame",donor_frames);
        num(result,"latest_end_frame",picture.visible_samples());
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),"The picture settings match. The patch fits from frame 0 through frame "+
                             std::to_string(picture.visible_samples()-donor_frames)+"."};
    } catch (const Failure&) {
        throw;
    } catch (const CompatibilityFailure& error) {
        const std::string_view code=error.code;
        const char* property=code=="picture_rate_mismatch" ? "frame rate" :
                             code=="picture_geometry_mismatch" ? "display size" :
                             code=="picture_metadata_mismatch" ? "picture metadata" : "ProRes picture format";
        return refuse(code,error.what(),HOTSPLICE_INPUT_REJECTED,
                      "The donor's "+std::string(property)+" differs. Match the master and export the patch again.");
    } catch (const std::system_error& error) {
        return refuse(std::string(input_role)+"_unavailable",error.what(),HOTSPLICE_IO_ERROR,
                      "Couldn't open the "+std::string(input_role)+". Check the file path and permissions.");
    } catch (const std::runtime_error& error) {
        return refuse(std::string(input_role)+"_rejected",error.what(),HOTSPLICE_INPUT_REJECTED,
                      "Couldn't read the "+std::string(input_role)+" as a compatible ProRes MOV. Use --json for the reason.");
    }
}

Report resolve_timecode(const std::string& path,TimecodePosition position,int64_t slate_offset,
                        const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    File file(absolute(path));
    Movie movie(file);
    const auto frame=frame_at_timecode(movie,position,slate_offset);
    const auto label=label_for(movie.timecode+frame,movie.tracks[Timecode]);
    auto result=object();
    num(result,"frame",frame);
    str(result,"timecode",label);
    set(result,"slate_offset_frames",json_object_new_int64(slate_offset));
    file.unchanged();
    callbacks.phase(HOTSPLICE_COMPLETE);
    return {dump(result),"Frame "+std::to_string(frame)+" at "+label+"."};
}
std::string plan(const std::string& m,const std::string& d,uint64_t first,uint64_t end,uint64_t donor_first,
                 const Callbacks& callbacks) {
    return dump(serialize(Inputs(m,d,Range{first,end,donor_first}),callbacks));
}
Report apply(const std::string& path,const std::string& output,Verification verification,
             const Callbacks& callbacks,bool plan_is_text) {
    return apply_to(output,verification,callbacks,[&] {
        return plan_is_text ? load_plan_text(path,callbacks) : load_plan(path,callbacks);
    });
}
Report splice(const std::string& master,const std::string& donor,std::optional<Position> position,
              const std::string& output,Verification verification,const Callbacks& callbacks) {
    return apply_to(output,verification,callbacks,
                    [&] { return std::make_unique<Inputs>(master,donor,position); });
}

namespace {

Json meter_receipt(const PcmLevels& levels) {
    auto receipt=object();
    str(receipt,"loudness_status",levels.loudness_status);
    if (levels.loudness_lufs) real(receipt,"integrated_lufs",*levels.loudness_lufs);
    auto* peaks=json_object_new_array();
    set(receipt,"true_peaks",peaks);
    for (size_t index=0;index<levels.peak_dbtp.size();++index) {
        auto reading=object();
        num(reading,"channel",index+1);
        const auto peak=levels.peak_dbtp[index];
        if (peak) real(reading,"dbtp",*peak);
        else str(reading,"status","silent");
        require(json_object_array_add(peaks,reading.release())==0,"JSON allocation failed");
    }
    return receipt;
}

std::string level_summary(const PcmLevels& levels) {
    std::ostringstream text;
    text<<std::fixed<<std::setprecision(1);
    if (levels.loudness_lufs) text<<*levels.loudness_lufs<<" LUFS";
    else text<<"loudness unavailable";
    const auto max=std::max_element(levels.peak_dbtp.begin(),levels.peak_dbtp.end());
    if (max!=levels.peak_dbtp.end() && *max) text<<", true peak "<<**max<<" dBTP";
    else if (max!=levels.peak_dbtp.end()) text<<", silent";
    else text<<", true peak unavailable";
    return text.str();
}

}

Report splice_audio(const hotsplice_request_v1& request,std::optional<Position> position,
                    Verification verification,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    const bool preview=request.flags&HOTSPLICE_DRY_RUN;
    Destination destination{std::string(request.output)};
    File master_file(absolute(request.master)),donor_file(absolute(request.patch));
    Movie master(master_file);
    AudioSelection selection;
    selection.length=request.end;
    selection.donor_start=request.patch_first;
    if (request.flags&HOTSPLICE_AUDIO_FADE) selection.fade=request.audio_fade_samples;
    if (request.input) selection.routes=request.input;
    if (request.flags&HOTSPLICE_AUDIO_SAMPLE_START) selection.start_sample=request.first;
    if (request.position && std::string_view(request.position)=="bext") selection.start_at_bext=true;
    if (position)
        selection.start_picture=position->timecode ? frame_at_timecode(master,*position->timecode) : position->frame;
    if (selection.start_picture)
        require(*selection.start_picture<master.tracks[Video].visible_samples(),"Choose a picture position within the master.");
    AudioSplice edit(master,donor_file,selection);
    const bool full_decode=verification==Verification::FullDecode;
    std::vector<FadeLevels> metrics;
    const bool identify=!preview || callbacks.binding;
    const auto master_digest=identify ? master_file.identity(callbacks) : std::string{};
    const auto donor_digest=identify ? donor_file.identity(callbacks) : std::string{};
    if (callbacks.binding) {
        auto selected=object();
        num(selected,"fade",selection.fade);
        auto* tracks=json_object_new_array();
        set(selected,"tracks",tracks);
        for (const auto& change:edit.edits) {
            auto track=object();
            num(track,"track",change.master_track);
            num(track,"first",change.start);
            num(track,"end",change.end);
            num(track,"donor_first",change.donor_start);
            auto* routes=json_object_new_array();
            set(track,"routes",routes);
            for (const auto& channel:change.routes) {
                auto route=object();
                num(route,"channel",channel.master_channel);
                num(route,"donor_track",channel.donor_track);
                num(route,"donor_channel",channel.donor_channel);
                num(route,"donor_stored_samples",edit.wave ? edit.wave->samples :
                    edit.donor_tracks[channel.donor_track]->samples);
                require(json_object_array_add(routes,route.release())==0,"JSON allocation failed");
            }
            require(json_object_array_add(tracks,track.release())==0,"JSON allocation failed");
        }
        confirm_preview(callbacks,destination,master_file,donor_file,master_digest,donor_digest,std::move(selected));
    }
    if (preview) destination.check_preview(master_file.size());
    if (preview && selection.fade) metrics=edit.measure_fades(nullptr,callbacks);
    const auto result=preview ? Publication{} : publish_verified(destination,master_file,master_file.size(),callbacks,
        [&](platform::Handle fd) {
            edit.write([&](const Bytes& bytes,size_t count) { write_all(fd,bytes,count); },callbacks);
        },
        [&](const File& candidate) {
            edit.verify(candidate,selection,callbacks);
            verify_mov_identity(master_file,candidate,callbacks);
            independent_verify_picture(master,Movie(candidate),full_decode,callbacks);
            if (selection.fade) metrics=edit.measure_fades(&candidate,callbacks);
            return full_decode ? master.tracks[Video].samples : 0;
        },
        [&] { master_file.unchanged(); donor_file.unchanged(); });
    auto receipt=object();
    if (preview) {
        set(receipt,"dry_run",json_object_new_boolean(true));
        str(receipt,"output",request.output);
        str(receipt,"verification",verification_name(verification));
    }
    str(receipt,"operation","audio");
    str(receipt,"cut",selection.fade ? "linear-fade" : "hard");
    if (selection.fade) {
        set(receipt,"processed_audio",json_object_new_boolean(true));
        str(receipt,"fade_algorithm","linear-integer-nearest-even-v1");
        str(receipt,"fade_caution","Overlapping sounds can cancel each other during a fade. Listen to both joins.");
        str(receipt,"meter","libebur128 1.2.6");
        str(receipt,"meter_scope","selected presented PCM track, per-track advisory");
    }
    if (position && position->timecode) str(receipt,"start_timecode",request.position);
    if (!preview) {
        str(receipt,"master_sha256",master_digest);
        str(receipt,"donor_sha256",donor_digest);
    }
    if (edit.wave && edit.wave->time_reference) num(receipt,"donor_bext_time_reference",*edit.wave->time_reference);
    if (!preview) {
        num(receipt,"decoded_frames",result.decoded);
        set(receipt,"mov_metadata_verified",json_object_new_boolean(true));
    }
    num(receipt,"output_bytes",master_file.size());
    auto* edits=json_object_new_array();
    set(receipt,"edits",edits);
    std::string summary;
    for (size_t index=0;index<edit.edits.size();++index) {
        const auto& track=edit.edits[index];
        if (preview) {
            if (!summary.empty()) summary+='\n';
            summary+="Would replace audio track "+std::to_string(track.master_track+1)+", samples "+
                     std::to_string(track.start)+" through "+std::to_string(track.end-1)+" from donor sample "+
                     std::to_string(track.donor_start)+".";
            for (const auto& route:track.routes)
                summary+="\n  Channel "+std::to_string(route.master_channel+1)+" from donor track "+
                         std::to_string(route.donor_track+1)+" channel "+std::to_string(route.donor_channel+1)+".";
        }
        auto fields=object();
        num(fields,"master_track",track.master_track+1);
        num(fields,"first_sample",track.start);
        num(fields,"end_sample_exclusive",track.end);
        num(fields,"donor_first_sample",track.donor_start);
        const auto& video=master.tracks[Video];
        const auto rate=edit.master_tracks[track.master_track]->pcm.rate;
        const auto frame_for=[&](uint64_t sample) {
            return uint64_t(av_rescale_rnd(int64_t(sample),video.scale,
                                           int64_t(rate)*video.delta,AV_ROUND_DOWN));
        };
        const auto first=selection.start_picture.value_or(frame_for(track.start));
        preview_timecode(summary,fields,master,first,std::max(first,frame_for(track.end-1)));
        if (selection.fade) {
            auto* windows=json_object_new_array();
            set(fields,"fade_windows",windows);
            const auto add_window=[&](uint64_t first,uint64_t last) {
                if (preview) summary+="\n  Fade samples "+std::to_string(first)+" through "+std::to_string(last-1)+".";
                auto window=object();
                num(window,"first_sample",first);
                num(window,"end_sample_exclusive",last);
                require(json_object_array_add(windows,window.release())==0,"JSON allocation failed");
            };
            if (track.fade_in) add_window(track.start,track.start+track.fade_in);
            if (track.fade_out) add_window(track.end-track.fade_out,track.end);
            num(fields,"processed_sample_words",(track.fade_in+track.fade_out)*track.routes.size());
            num(fields,"fade_words_differing_from_master",track.changed_from_master);
            num(fields,"fade_words_differing_from_donor",track.changed_from_donor);
            const auto& measurement=metrics.at(index);
            auto levels=object();
            num(levels,"presented_samples",measurement.samples);
            num(levels,"sample_rate_hz",edit.master_tracks[track.master_track]->pcm.rate);
            set(levels,"master",meter_receipt(measurement.master).release());
            set(levels,"output",meter_receipt(measurement.output).release());
            if (measurement.master.loudness_lufs && measurement.output.loudness_lufs)
                real(levels,"delta_lu",*measurement.output.loudness_lufs-*measurement.master.loudness_lufs);
            set(fields,"programme_levels",levels.release());
            if (preview) {
                summary+="\n  Master: "+level_summary(measurement.master)+".";
                summary+="\n  Preview: "+level_summary(measurement.output)+".";
            }
        }
        auto* routes=json_object_new_array();
        set(fields,"routes",routes);
        const auto& target=edit.master_tracks[track.master_track]->pcm;
        for (const auto& route:track.routes) {
            auto route_json=object();
            num(route_json,"master_channel",route.master_channel+1);
            num(route_json,"donor_track",route.donor_track+1);
            num(route_json,"donor_channel",route.donor_channel+1);
            set(route_json,"byte_order_converted",json_object_new_boolean(
                target.big_endian!=edit.donor_format(route.donor_track).big_endian));
            require(json_object_array_add(routes,route_json.release())==0,"JSON allocation failed");
        }
        require(json_object_array_add(edits,fields.release())==0,"JSON allocation failed");
    }
    str(receipt,"credit","Made with Hot/Splice");
    if (preview) { master_file.unchanged(); donor_file.unchanged(); }
    callbacks.phase(HOTSPLICE_COMPLETE);
    if (preview) {
        if (selection.fade) summary+="\nOverlapping sounds can cancel each other during a fade. Listen to both joins.";
        return {dump(receipt),summary+"\nOutput "+request.output+"\nPreview only."};
    }
    return {dump(receipt),selection.fade ? "Wrote and verified the new master with the requested audio fades. Use --json for the processed ranges." :
                                         "Wrote and verified the new master with an exact audio patch."};
}

Report verify(const std::string& path,const std::string& output,Verification verification,
              const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    auto input=load_plan(path,callbacks);
    File file(output);
    callbacks.phase(HOTSPLICE_VERIFYING);
    std::string mismatch;
    auto decoded=verification_gate([&] {
        Movie movie(file);
        const auto frames=check(*input,movie,Map(*input),verification,callbacks);
        try {
            check_attributes(input->master_fd,file,false);
        } catch (const AttributeMismatch& error) {
            mismatch=error.what();
        }
        input->unchanged();
        file.unchanged();
        return frames;
    });
    auto data=object();
    str(data,"verification",verification_name(verification));
    num(data,"decoded_frames",decoded);
    set(data,"media_verified",json_object_new_boolean(true));
    set(data,"mov_metadata_verified",json_object_new_boolean(true));
    set(data,"extended_attributes_verified",json_object_new_boolean(mismatch.empty()));
    set(data,"native_file_flags_verified",json_object_new_boolean(false));
    callbacks.phase(HOTSPLICE_COMPLETE);
    if (!mismatch.empty()) {
        str(data,"file_attribute_difference",mismatch);
        return {dump(data),"The media matched. A file attribute differs from the master. Use --json for details.",
                HOTSPLICE_VERIFICATION_FAILED,std::move(mismatch)};
    }
    return report(data);
}
}
