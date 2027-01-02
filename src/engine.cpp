// SPDX-License-Identifier: GPL-3.0-only
#include "picture_check.hpp"
#include "engine.hpp"
#include "json_input.hpp"
#include "internal.hpp"
#include "mxf.hpp"
#ifdef HOTSPLICE_MXF_WRITE
#include "mxf_verify.hpp"
#endif
#include "levels.hpp"
#include "proof.hpp"
#include "codecs/h26x.hpp"
#include "codecs/vc3.hpp"
#include "audio.hpp"
#include <json-c/json.h>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <map>
#include <memory>
#include <set>
#include <numeric>
#include <sstream>
#include <tuple>

extern "C" {
#include <libavutil/mathematics.h>
#include <libavutil/md5.h>
#include <libavutil/mem.h>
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
File::File(const std::string& name) : File(platform::open_input(platform::from_utf8(name))) {
    path=std::filesystem::absolute(platform::from_utf8(name));
}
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
    if (path.empty()) return;
    bool same=false;
    try {
        const platform::UniqueHandle current(platform::open_shared(path));
        same=platform::file_info(current.get()).same_file(initial);
    } catch (const std::runtime_error&) {} // nothing there, or no longer a file
    if (!same) {
        const auto message=platform::to_utf8(path.filename())+" was moved or replaced while Hot/Splice was using it. Check its folder, then try again.";
        throw Failure(HOTSPLICE_IO_ERROR,message.c_str());
    }
}
namespace {
template<class Digest,class Update>
std::string file_checksum(const File& file,const Callbacks& callbacks,Digest finish,Update update) {
    Bytes block(1024*1024);
    for (uint64_t pos=0;pos<file.size();) {
        callbacks.check();
        const auto count=std::min<uint64_t>(file.size()-pos,block.size());
        file.read(pos,block.data(),count);
        update(block.data(),count);
        pos+=count;
    }
    const auto digest=finish();
    file.unchanged();
    std::ostringstream hex;
    for (unsigned byte : digest) hex << std::hex << std::setw(2) << std::setfill('0') << byte;
    return hex.str();
}

std::string output_md5(const File& file,const Callbacks& callbacks) {
    const std::unique_ptr<AVMD5,decltype(&av_free)> state(av_md5_alloc(),av_free);
    if (!state) throw std::bad_alloc();
    av_md5_init(state.get());
    return file_checksum(file,callbacks,[&] {
        std::array<uint8_t,16> digest{};
        av_md5_final(state.get(),digest.data());
        return digest;
    },[&](const uint8_t* data,size_t size) { av_md5_update(state.get(),data,size); });
}
}

std::string File::identity(const Callbacks& callbacks) const {
    platform::Sha256 state;
    return file_checksum(*this,callbacks,[&] { return state.finish(); },
                         [&](const uint8_t* data,size_t size) { state.update(data,size); });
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

bool has_field(json_object* obj,const char* key) {
    return json_object_object_get_ex(obj,key,nullptr);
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

// The start stored in the file. Enough to describe the movie, not to place or label a frame.
bool has_start_timecode(const Movie& movie) {
    return movie.timecode_frames && has_picture_timecode(movie);
}

bool clock_covers(const Movie& movie,uint64_t frame) {
    return frame<movie.timecode_frames && has_picture_timecode(movie) && !movie.timecode_problem;
}

const char* timecode_warning(const Movie& movie) {
    const auto& picture=movie.tracks[Video];
    if (movie.timecode_problem) return movie.timecode_problem;
    if (!picture.id || !movie.tracks[Timecode].id) return nullptr;
    if (!movie.linked_timecode)
        return "Master timecode is present but is not linked to the picture. The output retains this layout.";
    if (!has_picture_timecode(movie))
        return "Master timecode does not match the picture clock. The output retains both clocks.";
    if (movie.timecode_frames<picture.visible_samples())
        return "Master timecode does not cover every displayed frame. The output retains the existing coverage.";
    return nullptr;
}

std::string add_color_warnings(Json& result,const Movie& movie,std::string_view role={}) {
    const auto& video=movie.tracks[Video];
    if (!video.picture.is_prores() || movie.mxf) return {};
    const auto colr=std::ranges::find_if(video.video_extensions,[](const Atom& atom) {
        return atom.type=="colr" && is_numeric_color(atom.data);
    });
    if (colr==video.video_extensions.end()) return {};

    constexpr const char* fields[]{"color primaries","transfer function","color matrix"};
    std::string summary;
    for (size_t i=0;i<std::size(fields);++i) {
        const auto container=uint16_t(colr->data[4+2*i]<<8 | colr->data[5+2*i]);
        const auto picture=video.prores_format[1+i];
        // 2 is unspecified everywhere. 0 is too, except as a MOV matrix, where it declares identity (RGB).
        const bool unspecified_container=container==2 || (container==0 && i!=2);
        if (container==picture || unspecified_container || picture==0 || picture==2) continue;
        const auto warning=std::string(role)+terminal_text(platform::to_utf8(movie.file.path.filename()))+" has conflicting "+fields[i]+
            ": MOV tag "+color_code_name(i,container)+", ProRes frame header "+color_code_name(i,picture)+".";
        auto* warnings=json_object_object_get(result.get(),"color_warnings");
        if (!warnings) {
            warnings=json_object_new_array();
            set(result,"color_warnings",warnings);
        }
        require(json_object_array_add(warnings,json_object_new_string(warning.c_str()))==0,"JSON allocation failed");
        summary+="Warning: "+warning+"\n";
    }
    return summary;
}

void add_master_warning(Json& data,const Movie& master) {
    if (const auto warning=timecode_warning(master)) str(data,"master_timecode_warning",warning);
}

std::string warning_line(const Movie& master) {
    if (const auto warning=timecode_warning(master)) return std::string("Warning: ")+warning+"\n";
    return {};
}

void echo_master_warning(const Movie& master,const Callbacks& callbacks) {
    if (const auto warning=timecode_warning(master); warning && callbacks.editor && callbacks.editor->advisory)
        callbacks.editor->advisory(std::string("Warning: ")+warning);
}

const char* pse_declaration(uint8_t value) {
    switch (value) {
        case 0: return "passed";
        case 1: return "failed";
        case 2: return "not tested";
        default: return "unknown declaration";
    }
}

void describe_broadcast(Json& report,std::ostream& summary,const mxf::Broadcast& broadcast,bool reset_pse=false) {
    const auto pse=reset_pse ? std::optional<uint8_t>{2} : broadcast.pse;
    if (broadcast.label.empty() && broadcast.specification_ids.empty()) return;
    auto fields=object();
    if (!broadcast.label.empty()) {
        str(fields,"label",std::string(broadcast.label));
        summary<<"Labelled "<<broadcast.label;
        if (!broadcast.parts.empty()) summary<<", "<<broadcast.parts.size()<<(broadcast.parts.size()==1 ? " part" : " parts");
        if (pse) summary<<", PSE: "<<pse_declaration(*pse);
        summary<<".\n";
    }
    if (!broadcast.shim.empty()) str(fields,"shim_name",broadcast.shim);
    set(fields,"as11_core",json_object_new_boolean(broadcast.core));
    set(fields,"uk_dpp",json_object_new_boolean(broadcast.dpp));
    if (pse) {
        str(fields,"pse",pse_declaration(*pse));
        num(fields,"pse_code",*pse);
    }
    if (broadcast.loudness) {
        num(fields,"audio_loudness_standard_code",*broadcast.loudness);
        if (*broadcast.loudness==1) str(fields,"audio_loudness_standard","EBU R 128");
    }
    auto* ids=json_object_new_array();
    set(fields,"specification_ids",ids);
    for (const auto& id:broadcast.specification_ids)
        require(json_object_array_add(ids,json_object_new_string(mxf::hex(id).c_str()))==0,"JSON allocation failed");
    auto* parts=json_object_new_array();
    set(fields,"parts",parts);
    for (const auto& part:broadcast.parts) {
        auto item=object();
        num(item,"number",part.number);
        num(item,"total",part.total);
        num(item,"first_frame",part.first);
        num(item,"end_frame_exclusive",part.end);
        require(json_object_array_add(parts,item.release())==0,"JSON allocation failed");
    }
    set(report,"broadcast",fields.release());
}

bool has_ancillary(const Movie& movie) {
    return movie.mxf && std::ranges::any_of(movie.mxf->retained,[](const Track& track) {
        return track.codec=="anc" || track.codec=="vbi";
    });
}

bool touches_segmentation(const Movie& movie,uint64_t first,uint64_t end) {
    const auto& parts=movie.mxf->facts.broadcast.parts;
    if (parts.empty()) return false;
    return std::ranges::none_of(parts,[&](const mxf::BroadcastPart& part) {
        return part.first<=first && end<=part.end;
    });
}

bool audio_touches_segmentation(const Movie& movie,uint64_t first,uint64_t end,uint32_t rate) {
    if (!movie.mxf || movie.mxf->facts.broadcast.parts.empty()) return false;
    const auto& video=movie.tracks[Video];
    const auto frame=[&](uint64_t sample) {
        return uint64_t(av_rescale_rnd(int64_t(sample),video.scale,int64_t(rate)*video.delta,AV_ROUND_DOWN));
    };
    return touches_segmentation(movie,frame(first),frame(end-1)+1);
}

std::string broadcast_edit_notes(Json& report,const Movie& master,std::span<const PictureEdit> pictures,
                                 bool sound,bool sound_touches_parts=false) {
    if (!master.mxf) return {};
    const auto& broadcast=master.mxf->facts.broadcast;
    std::ostringstream summary;
    const bool reset_pse=json_object_get_boolean(json_object_object_get(report.get(),"pse_not_tested"));
    describe_broadcast(report,summary,broadcast,reset_pse);
    if (auto label=summary.str(); !label.empty()) {
        label.pop_back();
        str(report,"broadcast_label",label);
    }
    auto warnings=Json(json_object_new_array(),json_object_put);
    const auto warn=[&](const char* warning) {
        require(json_object_array_add(warnings.get(),json_object_new_string(warning))==0,"JSON allocation failed");
        summary<<"Warning: "<<warning<<'\n';
    };
    if (!pictures.empty() && broadcast.dpp)
        warn(reset_pse ?
            "The output PSE result is marked Not tested. Run PSE on the repaired programme." :
            "The UK DPP metadata is kept from the master. Run PSE on the repaired programme.");
    if (sound && broadcast.loudness)
        warn("The UK DPP loudness declaration is kept from the master. Measure the repaired programme mix.");
    if (sound_touches_parts || std::ranges::any_of(pictures,[&](const PictureEdit& picture) {
        return touches_segmentation(master,picture.displayed.first,picture.displayed.end);
    })) warn("A repair crosses an AS-11 part boundary or touches filler. Check the affected parts.");
    if (has_ancillary(master))
        warn("ANC and VBI tracks present in the master are kept. Check embedded and separate captions if dialogue changes.");
    if (std::ranges::any_of(pictures,[](const PictureEdit& picture) { return has_ancillary(*picture.donor); }))
        warn("The picture fix carries ANC or VBI. The output uses the master's tracks.");
    if (json_object_array_length(warnings.get())) set(report,"broadcast_warnings",warnings.release());
    return summary.str();
}

Movie read_master(const File& file,const Callbacks& callbacks,MovieUse use=MovieUse::Picture) {
    try {
        return Movie(file,callbacks,use);
    } catch (const Failure&) {
        throw;
    } catch (const std::system_error&) {
        throw;
    } catch (const std::runtime_error& error) {
        const auto message=std::string("Master rejected: ")+error.what();
        throw Failure(HOTSPLICE_INPUT_REJECTED,message.c_str());
    }
}

#ifdef HOTSPLICE_MXF_WRITE
constexpr bool mxf_enabled=true;
#else
constexpr bool mxf_enabled=false;
#endif
constexpr uint64_t mxf_plan_version=5;
constexpr char check_advice[]="Check the new file in your own editing and QC tools before delivery.";

std::string cineform_layout(const Track& video) {
    return "CineForm "+std::to_string(video.picture.depth)+"-bit "+
           (!video.picture.is_rgb() ? "4:2:2" : video.alpha_mode ? "RGBA" : "RGB");
}

std::string picture_label_note(const Track& video) {
    if (!video.dnx_container_depth) return {};
    return "The "+std::string(video.wrapper.empty() ? "MOV" : "MXF")+" labels the picture "+std::to_string(video.dnx_container_depth)+"-bit. Its pictures are "+
           std::to_string(video.picture.depth)+"-bit. The new file keeps the master's label.";
}

// MaxCLL and MaxFALL are measured over the whole program. A new picture can make them wrong, and
// Hot/Splice never measures light levels. Zero means the value was never measured.
std::string light_level_note(const Track& video) {
    for (const auto& atom:video.video_extensions)
        if (atom.type=="clli" && u32(atom.data,0))
            return light_level_name(atom)+" describe the old picture. Hot/Splice keeps them and doesn't measure the fix. "
                   "If the fix could be brighter or replaces the brightest pictures, measure the new file and check them.";
    return {};
}

void describe_picture_support(Json& result,const Track& video) {
    if (video.picture.is_cineform()) str(result,"picture_repair_support","beta");
    str(result,"picture_repair_advice",check_advice);
}

const char* scan_name(const Track& video) {
    return video.picture.scan==PictureScan::TopFieldFirst ? "Top field first" :
           video.picture.scan==PictureScan::BottomFieldFirst ? "Bottom field first" : "Progressive";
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
    str(result,"container",container_name(video));
    str(result,"codec",picture_profile(video));
    num(result,"width",video.width);
    num(result,"height",video.height);
    num(result,"rate_numerator",video.scale/divisor);
    num(result,"rate_denominator",video.delta/divisor);
    str(result,"scan",scan_name(video));
    set(result,"alpha",json_object_new_boolean(video.alpha_mode!=0));
    if (!video.wrapper.empty()) str(result,"wrapping",video.wrapper=="MXF OP-Atom" ? "clip" : "frame");
    if (video.picture.is_dnx()) {
        if (video.wrapper.empty()) {
            str(result,"sample_entry",video.codec);
            str(result,"wrapping",video.field_type ? "two VC-3 field coding units per QuickTime sample" :
                                                   "one VC-3 coding unit per QuickTime sample");
        }
        num(result,"cid",video.picture.cid);
        num(result,"bit_depth",video.picture.depth);
        if (video.dnx_container_depth) num(result,"container_bit_depth",video.dnx_container_depth);
        num(result,"sample_bytes",video.picture.unit_bytes);
        if (vc3::thin_raster(video.width,video.height)) {
            num(result,"pixel_aspect_numerator",4);
            num(result,"pixel_aspect_denominator",3);
        }
        if (video.picture.is_rgb()) str(result,"chroma","RGB 4:4:4");
        else if (video.picture.is_444()) str(result,"chroma","YCbCr 4:4:4");
        else num(result,"bitstream_color_matrix",video.picture.color_volume ? 9 : 1);
        str(result,"color_range",video.dnx_range==2 ? "full" : "video");
    } else if (video.picture.is_cineform()) {
        str(result,"sample_entry",video.codec);
        str(result,"wrapping","one CineForm intra picture per QuickTime sample");
        num(result,"bit_depth",video.picture.depth);
        const bool rgb=video.picture.chroma==PictureChroma::Rgb444;
        str(result,"chroma",rgb ? "4:4:4" : "4:2:2");
        if (rgb) str(result,"pixel_format",video.alpha_mode ? "RGBA" : "RGB");
    } else if (video.coded) {
        const auto& syntax=video.coded->syntax;
        if (video.wrapper.empty()) str(result,"sample_entry",video.codec);
        num(result,"bit_depth",video.picture.depth);
        str(result,"chroma",video.picture.chroma==PictureChroma::Yuv420 ? "4:2:0" : video.picture.is_rgb() ? "RGB 4:4:4" : video.picture.is_444() ? "4:4:4" : "4:2:2");
        if (video.coded->bits_per_second) num(result,"bits_per_second",video.coded->bits_per_second);
        if (!video.wrapper.empty()) return result;
        num(result,"profile",syntax.profile);
        num(result,"level",syntax.level);
        num(result,"reference_frames",syntax.references);
    } else {
        num(result,"bitstream_color_primaries",video.prores_format[1]);
        num(result,"bitstream_color_transfer",video.prores_format[2]);
        num(result,"bitstream_color_matrix",video.prores_format[3]);
    }
    for (const auto& atom:video.video_extensions) {
        if (atom.type=="pasp") {
            num(result,"pixel_aspect_numerator",u32(atom.data,0));
            num(result,"pixel_aspect_denominator",u32(atom.data,4));
        }
        if (atom.type=="colr" && is_numeric_color(atom.data)) {
            num(result,"mov_color_primaries",uint16_t(atom.data[4]<<8 | atom.data[5]));
            num(result,"mov_color_transfer",uint16_t(atom.data[6]<<8 | atom.data[7]));
            num(result,"mov_color_matrix",uint16_t(atom.data[8]<<8 | atom.data[9]));
            if (atom.data.size()==11 && !video.picture.is_dnx()) str(result,"color_range",atom.data[10]&0x80 ? "full" : "video");
        }
        if (atom.type=="mdcv") str(result,"mastering_display",mastering_display_name(atom));
        if (atom.type=="clli") {
            num(result,"max_content_light_level",u32(atom.data,0)>>16);
            num(result,"max_frame_average_light_level",u32(atom.data,0)&0xffff);
        }
    }
    return result;
}

Json master_metadata(const Movie& master) {
    const auto& picture=master.tracks[Video];
    const auto tags=clip_tags(master);
    auto result=object();
    for (const auto key:{"camera_make","camera_model","camera_identifier","lens","reel","scene","take",
                         "vendor","timecode_reel","log_gamut","color_space_tag","dolby_vision"}) {
        auto values=Json(json_object_new_array(),json_object_put);
        for (const auto& [field,value]:tags)
            if (field==key)
                require(json_object_array_add(values.get(),json_object_new_string_len(value.data(),int(value.size())))==0,
                        "JSON allocation failed");
        if (json_object_array_length(values.get())) set(result,key,values.release());
        else str(result,key,"not present");
    }
    if (has_start_timecode(master))
        str(result,"start_timecode",label_for(master.timecode,master.tracks[Timecode]));
    else if (master.tracks[Timecode].id)
        num(result,"stored_timecode_counter",master.timecode);
    else str(result,"start_timecode","not present");

    auto color=object();
    auto settings=picture.id ? render_settings(picture) : object();
    for (const auto key:{"bitstream_color_primaries","bitstream_color_transfer","bitstream_color_matrix",
                        "mov_color_primaries","mov_color_transfer","mov_color_matrix","color_range"}) {
        if (auto* value=json_object_object_get(settings.get(),key)) set(color,key,json_object_get(value));
        else str(color,key,"not present");
    }
    const auto extension=[&](std::string_view type) -> const Atom* {
        auto entry=std::find_if(picture.video_extensions.begin(),picture.video_extensions.end(),
            [type](const Atom& atom) { return atom.type==type; });
        return entry==picture.video_extensions.end() ? nullptr : &*entry;
    };
    if (const auto* colr=extension("colr"); colr && !is_numeric_color(colr->data)) {
        auto icc=object();
        str(icc,"type",std::string(colr->data.begin(),colr->data.begin()+4));
        num(icc,"profile_bytes",colr->data.size()-4);
        set(color,"icc_profile",icc.release());
    } else str(color,"icc_profile","not present");
    if (const auto* atom=extension("mdcv")) {
        auto display=object();
        const auto val=[&](size_t i) { return uint16_t(atom->data[i]<<8 | atom->data[i+1]); };
        const char* fields[]{"green_x","green_y","blue_x","blue_y","red_x","red_y","white_x","white_y"};
        for (size_t i=0;i<std::size(fields);++i) num(display,fields[i],val(i*2));
        num(display,"maximum_luminance",u32(atom->data,16));
        num(display,"minimum_luminance",u32(atom->data,20));
        set(color,"mastering_display",display.release());
    } else str(color,"mastering_display","not present");
    if (const auto* atom=extension("clli")) {
        auto light=object();
        num(light,"max_cll",uint16_t(atom->data[0]<<8 | atom->data[1]));
        num(light,"max_fall",uint16_t(atom->data[2]<<8 | atom->data[3]));
        set(color,"content_light",light.release());
    } else str(color,"content_light","not present");
    if (const auto* atom=extension("gama")) num(color,"gamma_16_16",u32(atom->data,0));
    else str(color,"gamma_16_16","not present");
    set(result,"color",color.release());
    return result;
}

// Stored color codes use the ITU-T H.273 numbers. The number stays visible for QC reports.
std::string color_code(std::string_view key,uint64_t code) {
    using Name=std::pair<uint64_t,const char*>;
    static constexpr Name primaries[]{{1,"BT.709"},{2,"unspecified"},{5,"BT.601 625-line"},{6,"BT.601 525-line"},
                                      {9,"BT.2020"},{11,"DCI-P3"},{12,"P3-D65"}};
    static constexpr Name transfers[]{{1,"BT.709"},{2,"unspecified"},{6,"BT.601"},{8,"linear"},{13,"sRGB"},
                                      {14,"BT.2020 10-bit"},{15,"BT.2020 12-bit"},{16,"PQ"},{17,"DCI gamma 2.6"},{18,"HLG"}};
    static constexpr Name matrices[]{{1,"BT.709"},{2,"unspecified"},{5,"BT.601"},{6,"BT.601"},{9,"BT.2020"}};
    const auto names=key.ends_with("primaries") ? std::span<const Name>(primaries) :
                     key.ends_with("transfer") ? std::span<const Name>(transfers) : std::span<const Name>(matrices);
    const auto match=std::find_if(names.begin(),names.end(),[code](const Name& entry) { return entry.first==code; });
    return match==names.end() ? "code "+std::to_string(code) : std::string(match->second)+" ("+std::to_string(code)+")";
}

std::string metadata_text(std::string_view key,json_object* value) {
    if (json_object_is_type(value,json_type_array)) {
        std::string text;
        for (size_t i=0;i<json_object_array_length(value);++i)
            text+=(i ? ", " : "")+std::string(json_object_get_string(json_object_array_get_idx(value,i)));
        return text;
    }
    if (key.find("_color_")!=key.npos) return color_code(key,json_object_get_uint64(value));
    std::ostringstream text;
    const auto number=[&](const char* name) { return double(json_object_get_uint64(json_object_object_get(value,name))); };
    if (key=="gamma_16_16") text<<double(json_object_get_uint64(value))/65536;
    else if (key=="icc_profile") text<<"embedded, "<<uint64_t(number("profile_bytes"))<<" bytes";
    else if (key=="content_light") text<<"MaxCLL "<<number("max_cll")<<" cd/m², MaxFALL "<<number("max_fall")<<" cd/m²";
    else if (key=="mastering_display") {
        for (const std::string color:{"red","green","blue","white"})
            text<<color<<' '<<number((color+"_x").c_str())/50000<<' '<<number((color+"_y").c_str())/50000<<", ";
        text<<number("minimum_luminance")/10000<<" to "<<number("maximum_luminance")/10000<<" cd/m²";
    } else text<<json_object_get_string(value);
    return text.str();
}

std::string metadata_summary(json_object* metadata) {
    if (!metadata) return {};
    constexpr std::pair<const char*,const char*> labels[]{
        {"camera_make","Camera make"},{"camera_model","Camera model"},{"camera_identifier","Camera ID"},
        {"lens","Lens"},{"reel","Reel"},{"scene","Scene"},{"take","Take"},{"vendor","Vendor"},
        {"timecode_reel","Timecode reel"},{"log_gamut","Log or gamut"},{"color_space_tag","Color space"},
        {"dolby_vision","Dynamic HDR metadata"},{"start_timecode","Start timecode"},
        {"stored_timecode_counter","Stored timecode frame count"},
        {"bitstream_color_primaries","Picture primaries"},{"bitstream_color_transfer","Picture transfer"},
        {"bitstream_color_matrix","Picture matrix"},{"mov_color_primaries","MOV primaries"},
        {"mov_color_transfer","MOV transfer"},{"mov_color_matrix","MOV matrix"},{"color_range","Color range"},
        {"icc_profile","ICC profile"},{"mastering_display","Mastering display"},{"content_light","Content light"},
        {"gamma_16_16","Gamma"}};
    std::string text;
    const auto section=[&](const char* title,json_object* fields) {
        text+=std::string(title)+"\n";
        std::string missing;
        for (const auto& [key,label]:labels) {
            auto* value=json_object_object_get(fields,key);
            if (!value) continue;
            if (json_object_is_type(value,json_type_string) && std::string_view(json_object_get_string(value))=="not present")
                missing+=(missing.empty() ? "" : ", ")+std::string(label);
            else text+="  "+std::string(label)+": "+metadata_text(key,value)+"\n";
        }
        if (!missing.empty()) text+="  Not present: "+missing+"\n";
    };
    section("Master metadata",metadata);
    section("Master color",json_object_object_get(metadata,"color"));
    return text;
}

void preview_metadata(Json& result,const Movie& master) {
    // These fields come from QuickTime atoms. Saying "not present" about an MXF would be a guess.
    if (master.mxf) return;
    set(result,"master_metadata",master_metadata(master).release());
}

void preview_plan_metadata(const Json& plan,const Callbacks& callbacks) {
    if (callbacks.editor && callbacks.editor->advisory)
        if (auto* preview=json_object_object_get(plan.get(),"master_metadata"))
            callbacks.editor->advisory(metadata_summary(preview));
}

void add_picture_contract(Json& result,const Track& picture) {
    if (picture.picture.is_prores() && picture.wrapper.empty()) return;
    set(result,"picture",render_settings(picture).release());
    str(result,"identity_policy","preserve_master");
    if (!picture.wrapper.empty()) str(result,"picture_repair_support","beta");
}

// Counts frames from midnight to a label on the given clock.
uint64_t timecode_counter(const Track& track,TimecodePosition label) {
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
    return uint64_t(counter);
}

uint64_t frame_at_timecode(const Movie& movie,TimecodePosition label,int64_t slate_offset=0) {
    if (movie.timecode_problem) throw std::runtime_error(movie.timecode_problem);
    if (!has_picture_timecode(movie))
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,
                      "The master has no matching picture timecode. Use a zero-based frame with -at.");
    const auto requested=int64_t(timecode_counter(movie.tracks[Timecode],label))-int64_t(movie.timecode);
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

[[noreturn]] void editor_error(const char* message) {
    throw Failure(HOTSPLICE_INVALID_ARGUMENT,message);
}

std::string ascii_lower(std::string_view text) {
    std::string lower(text);
    for (auto& ch:lower)
        if (ch>='A' && ch<='Z') ch=char(ch-'A'+'a');
    return lower;
}

void expect_picture(const Movie& movie,const EditorOptions& editor) {
    const auto& video=movie.tracks[Video];
    if (!editor.codec.empty()) {
        auto name=ascii_lower(editor.codec);
        const bool prores=name.starts_with("prores ");
        if (prores) name.erase(0,7);
        const std::pair<std::string_view,std::string_view> nicknames[]{
            {"pxy","apco"},{"422 proxy","apco"},{"422 lt","apcs"},{"422","apcn"},
            {"422 hq","apch"},{"4444","ap4h"},{"4444xq","ap4x"},{"4444 xq","ap4x"}
        };
        const auto profile=std::find_if(std::begin(nicknames),std::end(nicknames),
            [&](const auto& entry) { return entry.first==name; });
        const bool dnx=!prores && (name.starts_with("dnxhd ") || name.starts_with("dnxhr ")) &&
            (name.substr(6)=="lb" || name.substr(6)=="sq" || name.substr(6)=="hq" || name.substr(6)=="hqx");
        const bool cineform=!prores && name=="cineform",coded=!prores && (name=="h.264" || name=="h.265" || name=="mpeg-2" || name.starts_with("avc-intra ") || name=="jpeg 2000");
        if (profile==std::end(nicknames) && !dnx && !cineform && !coded)
            editor_error("Use a codec name from describe, such as ProRes 422 HQ, DNxHR HQ or CineForm.");
        const bool matches=profile!=std::end(nicknames) ? profile->second==video.codec :
            name==ascii_lower(picture_profile(video));
        if (!matches)
            throw Failure(HOTSPLICE_INPUT_REJECTED,("The movie uses "+picture_profile(video)+". Check the requested profile.").c_str());
    }
    if (!editor.rate.empty()) {
        auto rate=ascii_lower(editor.rate);
        const bool ndf=rate.ends_with("ndf"),df=!ndf && rate.ends_with("df");
        if (ndf || df) rate.resize(rate.size()-(ndf ? 3 : 2));
        struct Rate { std::string_view label; uint32_t numerator,denominator; };
        constexpr Rate rates[]{
            {"23.98",24000,1001},{"23.976",24000,1001},{"24",24,1},{"25",25,1},
            {"29.97",30000,1001},{"30",30,1},{"47.952",48000,1001},{"48",48,1},
            {"50",50,1},{"59.94",60000,1001},{"60",60,1},{"100",100,1},{"119.88",120000,1001},{"120",120,1}
        };
        const auto wanted=std::find_if(std::begin(rates),std::end(rates),
            [&](const auto& entry) { return entry.label==rate; });
        if (wanted==std::end(rates)) editor_error("Choose a picture rate such as 23.98, 24, 29.97DF or 59.94NDF.");
        if (df && (wanted->denominator!=1001 || wanted->numerator%30000))
            editor_error("Use DF only with 29.97, 59.94 or 119.88.");
        if (uint64_t(video.scale)*wanted->denominator!=uint64_t(video.delta)*wanted->numerator)
            throw Failure(HOTSPLICE_INPUT_REJECTED,"The movie's exact picture rate differs from the requested rate.");
        if ((ndf || df) && (!has_picture_timecode(movie) || movie.tracks[Timecode].drop_frame!=df))
            throw Failure(HOTSPLICE_INPUT_REJECTED,"The requested DF or NDF mode needs a matching linked picture clock.");
    }
    if (!editor.raster.empty()) {
        const auto raster=ascii_lower(editor.raster);
        unsigned width=0,height=0;
        if (raster=="fhd" || raster=="1920x1080") { width=1920; height=1080; }
        if (raster=="uhd") { width=3840; height=2160; }
        if (raster=="dci 2k") { width=2048; height=1080; }
        if (raster=="dci 4k") { width=4096; height=2160; }
        if (!width)
            editor_error("Choose FHD, UHD, DCI 2K or DCI 4K. Use describe without an assertion for other rasters.");
        if (video.width!=width || video.height!=height)
            throw Failure(HOTSPLICE_INPUT_REJECTED,"The movie's stored width or height differs from the requested raster.");
    }
}

uint64_t editor_number(std::string_view text) {
    uint64_t number{};
    const auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),number);
    if (error!=std::errc{} || end!=text.data()+text.size())
        editor_error("Enter a whole frame or second count within range.");
    return number;
}

uint64_t editor_count(std::string_view text,const Track& video) {
    if (text.empty()) editor_error("Enter a frame count such as 12f or a duration such as 2s.");
    if (text.ends_with('f')) return editor_number(text.substr(0,text.size()-1));
    const auto divisor=std::gcd(video.scale,video.delta);
    const auto rate=video.scale/divisor, ticks=video.delta/divisor;
    const auto nominal=(uint64_t(video.scale)+video.delta/2)/video.delta;
    if (text.ends_with('s')) {
        const auto seconds=editor_number(text.substr(0,text.size()-1));
        if (seconds%ticks)
            editor_error("That duration falls between picture frames. Enter an exact frame count such as 48f.");
        if (seconds/ticks>UINT64_MAX/rate)
            editor_error("That duration is too large. Enter a count within the movie.");
        return (seconds/ticks)*rate;
    }
    if (const auto colon=text.find(':'); colon!=text.npos) {
        const auto seconds=editor_number(text.substr(0,colon));
        const auto frames=editor_number(text.substr(colon+1));
        if (frames>=nominal || seconds>(UINT64_MAX-frames)/nominal)
            editor_error("Use seconds:frames with a frame field below the nominal picture rate.");
        return seconds*nominal+frames;
    }
    return editor_number(text);
}

uint64_t editor_anchor(const Movie& movie,std::string_view text) {
    const auto& picture=movie.tracks[Video];
    if (text=="head") return 0;
    if (text=="tail") return picture.visible_samples()-1;
    if (text.starts_with("35mm4p:")) {
        text.remove_prefix(7);
        const auto feet=text.find("ft");
        if (feet==text.npos || !text.ends_with('f'))
            editor_error("Enter 35 mm 4-perf footage as 35mm4p:12ft8f.");
        const auto whole=editor_number(text.substr(0,feet));
        const auto frames=editor_number(text.substr(feet+2,text.size()-feet-3));
        if (uint64_t(picture.scale)!=24ULL*picture.delta || frames>=16 || whole>(UINT64_MAX-frames)/16)
            editor_error("35 mm 4-perf footage requires 24 fps, 0 through 15 extra frames, and a count within range.");
        return whole*16+frames;
    }
    const bool tc=text.starts_with("tc:"), df=text.starts_with("df:"), ndf=text.starts_with("ndf:");
    if (!tc && !df && !ndf) {
        if (text.ends_with('s') || text.ends_with('f')) return editor_count(text,picture);
        const auto position=parse_position(text,false);
        return position.timecode ? frame_at_timecode(movie,*position.timecode) : position.frame;
    }
    if (movie.timecode_problem) throw std::runtime_error(movie.timecode_problem);
    if (!has_picture_timecode(movie))
        editor_error("This movie has no matching picture timecode. Use a zero-based frame.");
    text.remove_prefix(ndf ? 4 : 3);
    const auto& clock=movie.tracks[Timecode];
    if ((df && !clock.drop_frame) || (ndf && clock.drop_frame))
        editor_error("The DF or NDF prefix must match the movie's linked picture timecode.");
    if (!clock.drop_frame && text.find(';')!=text.npos)
        editor_error("A semicolon requires drop-frame timecode. Match the movie's linked picture clock.");
    const size_t frame_digits=clock.nominal_fps>=100 ? 3 : 2;
    const auto separator=text.find_first_of(":;");
    if (separator==2 && (text.size()==11 || (frame_digits==3 && text.size()==12))) {
        const auto full=parse_position(text,false);
        return frame_at_timecode(movie,*full.timecode);
    }
    const auto width=6+frame_digits;
    if (frame_digits==3 && (text.size()!=width || text.find_first_not_of("0123456789")!=text.npos))
        editor_error("At 100 fps and above, enter exactly nine keypad digits (HHMMSSFFF) or a full timecode label.");
    std::string digits;
    for (size_t i=0;i<text.size();++i) {
        const auto ch=text[i];
        if (ch=='.') digits+="00";
        else if (ch>='0' && ch<='9') digits+=ch;
        else if (ch==';' && i==separator && clock.drop_frame && text.size()-i-1==frame_digits &&
                 text.substr(i+1).find_first_not_of("0123456789")==text.npos)
            continue;
        else editor_error("Use keypad digits or periods after tc:, df: or ndf:. Quote labels with a semicolon.");
        if (digits.size()>width)
            editor_error("The keypad timecode has too many digits for this picture rate.");
    }
    if (digits.empty() || separator==0)
        editor_error("Enter a keypad timecode such as tc:1.. or a full timecode label.");
    digits.insert(0,width-digits.size(),'0');
    const auto label=TimecodePosition{unsigned(editor_number(std::string_view(digits).substr(0,2))),
        unsigned(editor_number(std::string_view(digits).substr(2,2))),
        unsigned(editor_number(std::string_view(digits).substr(4,2))),
        unsigned(editor_number(std::string_view(digits).substr(6))),clock.drop_frame};
    if (label.hours>=24 || label.minutes>=60 || label.seconds>=60)
        editor_error("Keypad timecode needs hours from 00 through 23 and minutes and seconds from 00 through 59.");
    return frame_at_timecode(movie,label);
}

uint64_t picture_position(const Movie& movie,Position position) {
    if (position.editor.empty())
        return position.timecode ? frame_at_timecode(movie,*position.timecode) : position.frame;
    const auto text=position.editor;
    const auto sign=text.find_first_of("+-");
    if (sign==0)
        editor_error("Use an unsigned decimal frame index or anchor the offset, as in head+12 or 01:00:03:00-1:00.");
    const auto length=movie.tracks[Video].visible_samples();
    if (!length) editor_error("This movie has no displayed picture frames.");
    const auto anchor=editor_anchor(movie,text.substr(0,sign));
    if (anchor>=length) editor_error("The anchor falls outside the displayed picture.");
    if (sign==text.npos) return anchor;
    const auto delta=editor_count(text.substr(sign+1),movie.tracks[Video]);
    if (text[sign]=='-' && delta<=anchor) return anchor-delta;
    if (text[sign]=='+' && delta<length-anchor) return anchor+delta;
    editor_error("The offset moves the position outside the displayed picture.");
}

std::string picture_point(const Movie& movie,uint64_t frame) {
    auto point="frame "+std::to_string(frame);
    if (clock_covers(movie,frame))
        point+=" ("+label_for(movie.timecode+frame,movie.tracks[Timecode])+")";
    return point;
}

std::vector<uint64_t> displayed_positions(const Track& video,const std::vector<uint32_t>& stored) {
    std::vector<uint64_t> shown;
    const auto hidden=video.first_visible_sample();
    for (const auto position:stored)
        if (position>=hidden) shown.push_back(position-hidden);
    return shown;
}

std::vector<uint64_t> run_starts(const Track& video) {
    auto positions=video.coded->cuts;
    for (const auto& cut:video.coded->open_cuts) positions.push_back(cut.resume);
    std::ranges::sort(positions);
    return displayed_positions(video,positions);
}

std::vector<uint64_t> run_ends(const Track& video) {
    auto positions=video.coded->ends;
    for (const auto& cut:video.coded->open_cuts) positions.push_back(cut.key);
    std::ranges::sort(positions);
    return displayed_positions(video,positions);
}

// What new pictures need beside good cuts at both edges of each fix.
void check_whole_runs(const Movie& movie,std::span<const PictureEdit> edits) {
    const auto& master=movie.tracks[Video];
    if (h26x::partial_join(master,edits)) {
        const auto samples=h26x::join_pictures(movie,edits);
        h26x::join_timing(master,edits,samples);
        return;
    }
    h26x::check_kept(master,edits);
    h26x::check_whole_hevc_order(master,edits);
    for (const auto& [donor,stored,requested]:edits) {
        const auto& fix=donor->tracks[Video];
        require(!fix.coded->ended || stored.end==master.samples || stored.donor_first+stored.end-stored.first<fix.samples,
                "The fix's last picture also ends its video stream, so it can only replace the master's last picture. "
                "Export the fix with at least one more GOP at the end, then leave that GOP out.");
    }
    if (master.picture.codec==PictureCodec::AvcIntra) h26x::check_intra_settings(master,edits);
    if (master.picture.codec!=PictureCodec::Mpeg2) return;
    mpeg2::check_edits(master,edits);
#ifdef HOTSPLICE_MXF_WRITE
    if (movie.mxf) mxf::check_section_starts(movie,edits);
#endif
}

void check_layout([[maybe_unused]] const Movie& movie,[[maybe_unused]] std::span<const PictureEdit> edits) {
#ifdef HOTSPLICE_MXF_WRITE
    if (movie.mxf) mxf::check_layout(movie,edits);
#endif
}

// Whether every picture stands alone, so that a fix can start and end anywhere.
bool cuts_anywhere(const Track& video) { return run_starts(video).size()==video.visible_samples(); }

std::string frame_span(const Movie& movie,uint64_t first,uint64_t end) {
    const auto label=[&](uint64_t frame) { return clock_covers(movie,frame) ? label_for(movie.timecode+frame,movie.tracks[Timecode]) : std::string{}; };
    auto text="frames "+std::to_string(first)+" through "+std::to_string(end-1);
    if (!label(first).empty() && !label(end-1).empty()) text+=" ("+label(first)+" through "+label(end-1)+")";
    return text;
}

// Most H.264, H.265 and MPEG-2 pictures are built from their neighbors, so only whole groups can be replaced.
// Refuses other ranges and names the closest one that works. Returns the edit with its place among the stored pictures,
// which can start before the first one shown in either file.
PictureEdit check_cuts(const Movie& master,const Movie& donor,Range shown) {
    const auto &video=master.tracks[Video],&patch=donor.tracks[Video];
    const PictureEdit edit{&donor,{shown.first+video.first_visible_sample(),shown.end+video.first_visible_sample(),
                                   shown.donor_first+patch.first_visible_sample()},shown};
    if (!video.coded) return edit;
    const auto count=shown.end-shown.first;
    // A fix takes over where the run before it ends, and hands back where a new run starts.
    const auto starts=run_ends(video);
    auto ends=run_starts(video);
    ends.push_back(video.visible_samples());
    const auto end=std::ranges::lower_bound(ends,shown.end);
    const auto after=std::ranges::upper_bound(starts,shown.first);
    if (after==starts.begin())
        throw std::runtime_error("This master can only be cut at certain keyframes, and its first one is frame "+std::to_string(starts.empty() ? ends.front() : starts.front())+".");
    const auto first=*std::prev(after);
    if (first!=shown.first || *end!=shown.end) {
        const bool whole=!first && *end==video.visible_samples();
        throw std::runtime_error("This master can only be cut at certain keyframes, because the pictures between them depend on each other. "
            "You asked for "+frame_span(master,shown.first,shown.end)+". The closest range that works is "+
            (whole ? "the whole movie, " : "")+frame_span(master,first,*end)+". Export a fix that covers all of it.");
    }
    const auto sources=run_starts(patch);
    auto source_ends=run_ends(patch);
    source_ends.push_back(patch.visible_samples());
    const auto usable=[&](uint64_t start) {
        return std::ranges::binary_search(sources,start) && std::ranges::binary_search(source_ends,start+count);
    };
    if (!usable(shown.donor_first)) {
        std::optional<uint64_t> closest;
        const auto distance=[&](uint64_t start) { return start>shown.donor_first ? start-shown.donor_first : shown.donor_first-start; };
        for (const auto start:sources)
            if (usable(start) && (!closest || distance(start)<distance(*closest))) closest=start;
        throw std::runtime_error("The fix can only be cut at certain keyframes, and "+
            frame_span(donor,shown.donor_first,shown.donor_first+count)+" of it don't start and end at them. "+
            (closest ? "The closest part of the same length that does is "+frame_span(donor,*closest,*closest+count)+". Use it only if it holds the pictures you want. Otherwise export" : "Export")+
            " the fix again so that its first frame is the first one you're replacing and it ends with the last one.");
    }
    if (!h26x::partial_join(video,{&edit,1})) {
        h26x::check_replacement(video,patch,edit.stored);
        if (!master.mxf) h26x::plan_timing(video,{&edit,1});
    }
    return edit;
}

void check_decoder(const Movie& master,Verification verification) {
    if (verification==Verification::FullDecode && master.tracks[Video].coded)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,("Hot/Splice has no "+std::string(master.tracks[Video].coded->syntax.name)+" decoder, so it can't run a full decode. "
                      "It checks every coded picture, its order and its time without one. Leave out --full-decode, and add --picture-check if "
                      "you want FFmpeg or Apple's decoder to compare every picture.").c_str());
}

struct LinkedFile {
    std::string name;
    std::unique_ptr<File> file;
    uint32_t track{};
};

#ifdef HOTSPLICE_MXF_WRITE
struct UnreadFile { std::string name; bool in_use; };

// Without reading a file, nobody can tell whether it holds the missing sound. The files of one clip usually have similar
// names, so those come first.
std::string unread_files(const std::string& master_path,std::vector<UnreadFile> files) {
    constexpr size_t most=12;
    if (files.empty()) return {};
    const auto master=platform::to_utf8(platform::from_utf8(master_path).filename());
    const auto alike=[&](const std::string& name) { return std::ranges::mismatch(name,master).in1-name.begin(); };
    std::ranges::sort(files,[&](const UnreadFile& a,const UnreadFile& b) {
        const auto first=alike(a.name),second=alike(b.name);
        return first!=second ? first>second : a.name<b.name;
    });
    std::string text=" It may be one of the files that Hot/Splice couldn't read: ";
    for (size_t i=0;i<std::min(files.size(),most);++i)
        text+=(i ? ", " : "")+files[i].name+(files[i].in_use ? " (in use by another program)" : " (couldn't be opened)");
    if (files.size()>most) text+=" and "+std::to_string(files.size()-most)+" more";
    return text+". Close them in other programs, check that you can open them, then try again.";
}

// An OP-Atom master keeps its sound in separate files. They stay as they are, so every one must be present and match.
std::vector<LinkedFile> find_linked_files(const std::string& master_path,const Movie& master,const Callbacks& callbacks) {
    std::vector<LinkedFile> result;
    if (!master.mxf || master.mxf->linked.empty()) return result;
    const auto& linked=master.mxf->linked;
    std::vector<std::optional<LinkedFile>> found(linked.size());
    unsigned candidates=0;
    std::string reason;
    std::vector<UnreadFile> unread;
    std::error_code problem;
    std::filesystem::directory_iterator entry(platform::from_utf8(master_path).parent_path(),problem);
    require(!problem,"Could not read the master's folder to find its sound files.");
    for (;entry!=std::filesystem::directory_iterator{};entry.increment(problem)) {
        require(!problem,"Could not read the master's folder to find its sound files.");
        callbacks.check();
        auto extension=platform::to_utf8(entry->path().extension());
        std::ranges::transform(extension,extension.begin(),[](char c) { return c>='A' && c<='Z' ? char(c+32) : c; });
        if (extension!=".mxf" || !entry->is_regular_file(problem) || entry->is_symlink(problem)) continue;
        require(++candidates<=5000,"The master's folder has too many MXF files. Move the master and its sound files to their own folder.");
        const auto name=platform::to_utf8(entry->path().filename());
        // Most of these files belong to other clips. Someone may be using, moving or deleting them, and that mustn't stop this repair.
        std::unique_ptr<File> file;
        Bytes head;
        try {
            file=std::make_unique<File>(platform::open_shared(entry->path()));
            head=file->read(0,size_t(std::min<uint64_t>(file->size(),1024*1024)));
        } catch (const platform::FileInUse&) { unread.push_back({name,true}); continue; }
        catch (const std::runtime_error&) { unread.push_back({name,false}); continue; }
        const auto mentions=[&](const Bytes& id) { return !std::ranges::search(head,id).empty(); };
        if (std::ranges::none_of(linked,[&](const auto& sound) { return mentions(sound.package); }) ||
            aliases(master.file,*file)) continue;
        std::optional<mxf::SoundAtom> atom;
        try { atom=mxf::read_sound_atom(*file,callbacks); }
        catch (const mxf::Unsupported& error) { reason=error.what(); continue; } // Perhaps another file of the clip, such as an older picture.
        catch (const Failure&) { throw; }
        catch (const platform::FileInUse&) { unread.push_back({name,true}); continue; }
        catch (const std::runtime_error& error) {
            throw std::runtime_error("The linked sound file "+name+" is damaged. "+error.what());
        }
        for (size_t i=0;i<linked.size();++i) {
            if (linked[i].package!=atom->sound.package) continue;
            require(!found[i],"Two files in the master's folder hold the same linked sound. Keep only one.");
            require(atom->programme==master.mxf->programme && atom->sound.track==linked[i].track &&
                    atom->sound.rate==linked[i].rate && atom->sound.duration==linked[i].duration,
                    "A linked sound file does not match the master.");
            // This one belongs to the master, so it has to stay as it is from here on.
            auto kept=std::make_unique<File>(platform::to_utf8(entry->path()));
            require(kept->initial.same_snapshot(file->initial),"The linked sound file "+name+" changed while Hot/Splice was reading it. Try again.");
            found[i]=LinkedFile{name,std::move(kept),linked[i].track};
            break;
        }
    }
    for (auto& item:found) {
        require(item.has_value(),std::string("A sound file that belongs to this OP-Atom master is missing")+(unread.empty() ? "" : " or can't be read")+
                ". Keep the picture and its sound files in one folder."+unread_files(master_path,unread)+
                (reason.empty() ? "" : " A related file could not be used. "+reason));
        result.push_back(std::move(*item));
    }
    return result;
}
#endif

std::vector<uint64_t> reset_pse_offsets(const Movie& master,bool requested,bool picture=true) {
    if (!requested) return {};
    require(picture,"Setting PSE to Not tested requires a picture repair.");
    return mxf::pse_offsets(master);
}

void add_pse_setting(Json& report,bool reset) {
    if (reset) set(report,"pse_not_tested",json_object_new_boolean(true));
}

struct Inputs {
    std::string master_path,donor_path;
    File master_fd,donor_fd;
    Movie master,donor;
    std::vector<LinkedFile> linked;
    Range range,requested;
    std::vector<uint64_t> pse;
    Inputs(std::string m,std::string d,Range r,const Callbacks& callbacks,bool reset_pse=false) : Inputs(m,d,callbacks) {
        pse=reset_pse_offsets(master,reset_pse);
        set_range(r);
    }
    Inputs(std::string m,std::string d,std::optional<Position> placement,const EditorRange* marks,const Callbacks& callbacks)
        : Inputs(m,d,callbacks) {
        pse=reset_pse_offsets(master,callbacks.request.flags&HOTSPLICE_PSE_NOT_TESTED);
        if (marks && !marks->in.empty()) {
            const auto first=picture_position(master,parse_position(marks->in,true));
            const auto donor_first=marks->source_in.empty() ? 0 :
                picture_position(donor,parse_position(marks->source_in,true));
            const auto master_frames=master.tracks[Video].visible_samples();
            if (first>=master_frames) editor_error("The record In is outside the displayed master.");
            uint64_t end;
            if (!marks->out.empty()) {
                const auto out=picture_position(master,parse_position(marks->out,true));
                if (out<first || out>=master_frames)
                    editor_error("Choose a record Out at or after In and within the displayed master.");
                end=out+1;
            } else {
                const auto count=editor_count(marks->duration,master.tracks[Video]);
                if (!count || count>master_frames-first)
                    editor_error("The duration must be positive and fit from In through the end of the master.");
                end=first+count;
            }
            const auto donor_frames=donor.tracks[Video].visible_samples();
            if (donor_first>=donor_frames || end-first>donor_frames-donor_first)
                editor_error("The selected range runs past the donor. Check Source In and the range length.");
            set_range({first,end,donor_first});
            return;
        }
        uint64_t count=donor.tracks[Video].visible_samples();
        uint64_t samples=master.tracks[Video].visible_samples();
        if (!placement && count!=samples)
            throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Enter the first frame to replace with -at FRAME or -at TIMECODE. Run hotsplice describe MASTER to check the range.");
        const auto position=placement.value_or(Position{});
        const auto first=picture_position(master,position);
        require(first<samples && count<=samples-first,"The patch runs past the end of the master. Choose an earlier -at position or export a shorter donor.");
        set_range({first,first+count,0});
    }
    Span video(uint64_t i) const {
        if (range.uses_donor(i))
            return donor.tracks[Video].frames.at(range.donor_first+i-range.first);
        return master.tracks[Video].frames.at(i);
    }
    void unchanged() const {
        master_fd.unchanged();
        donor_fd.unchanged();
        for (const auto& item:linked) item.file->unchanged();
    }

private:
    Inputs(const std::string& m,const std::string& d,const Callbacks& callbacks)
        : master_path(absolute(m)),donor_path(absolute(d)),master_fd(master_path),donor_fd(donor_path),
          master(read_master(master_fd,callbacks)),donor(donor_fd,callbacks),range{},requested{} {
        require(!aliases(master_fd,donor_fd),"master and donor alias");
#ifdef HOTSPLICE_MXF_WRITE
        linked=find_linked_files(master_path,master,callbacks);
#endif
    }
    void set_range(Range r) {
        const auto& source=master.tracks[Video];
        const auto& patch=donor.tracks[Video];
        require(r.first < r.end && r.end <= source.visible_samples() &&
                r.donor_first <= patch.visible_samples() &&
                r.end-r.first <= patch.visible_samples()-r.donor_first,"invalid half-open range");
        check_fix_matches(master,donor);
        const auto edit=check_cuts(master,donor,r);
        requested=r;
        range=edit.stored;
        if (source.coded) check_whole_runs(master,{&edit,1});
        check_layout(master,{&edit,1});
    }
};

std::string picture_selection(const Inputs& input) {
    const auto& r=input.requested;
    return "Record "+picture_point(input.master,r.first)+" through "+picture_point(input.master,r.end-1)+
        ", inclusive. Source "+picture_point(input.donor,r.donor_first)+" through "+
        picture_point(input.donor,r.donor_first+(r.end-r.first)-1)+", inclusive.";
}

void add_fs_identity(Json& result,const File& file,json_object* saved,bool always_high=false) {
    num(result,"device",saved ? get_num(saved,"device") : file.initial.device);
    num(result,"inode",saved ? get_num(saved,"inode") : file.initial.inode);
    if (always_high || (saved ? has_field(saved,"inode_high") : file.initial.inode_high!=0))
        num(result,"inode_high",saved ? get_num(saved,"inode_high") : file.initial.inode_high);
}

void add_source_content(Json& result,const std::string& path,const File& file,const Callbacks& callbacks,
                        json_object* saved=nullptr,bool always_high=false) {
    const auto sha=file.identity(callbacks);
    if (saved) require(file.size()==get_num(saved,"bytes") && sha==get_str(saved,"sha256"),
                       "Archive source size or SHA-256 differs from the saved plan: "+terminal_text(path));
    str(result,"path",saved ? get_str(saved,"path") : path);
    str(result,"sha256",sha);
    num(result,"bytes",file.size());
    add_fs_identity(result,file,saved,always_high);
}

Json describe(const std::string& path,const Movie& movie,const Callbacks& callbacks,json_object* saved=nullptr) {
    auto result=object();
    add_source_content(result,path,movie.file,callbacks,saved);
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

void add_linked_files(Json& result,const std::vector<LinkedFile>& linked,const Callbacks& callbacks) {
    if (linked.empty()) return;
    auto* files=json_object_new_array();
    set(result,"linked_files",files);
    for (const auto& item:linked) {
        auto entry=object();
        str(entry,"name",item.name);
        num(entry,"track",item.track);
        num(entry,"bytes",item.file->size());
        str(entry,"sha256",item.file->identity(callbacks));
        require(json_object_array_add(files,entry.release())==0,"JSON allocation failed");
    }
}

Json serialize(const Inputs& input,const Callbacks& callbacks,uint64_t version=0,bool include_warning=true,bool include_metadata=true,
               json_object* archived=nullptr) {
    const auto& picture=input.master.tracks[Video];
    const bool mxf=!picture.wrapper.empty();
    if (!version) version=mxf ? mxf_plan_version : picture.picture.is_prores() ? 2 : 3;
    require(mxf ? version==mxf_plan_version : version!=mxf_plan_version && (version!=3)==picture.picture.is_prores(),
            "The plan version does not match its picture format. Generate a new plan.");
    auto result=object();
    num(result,"version",version);
    if (mxf) str(result,"container","MXF");
    set(result,"master",describe(input.master_path,input.master,callbacks,archived ? field(archived,"master",json_type_object) : nullptr).release());
    set(result,"donor",describe(input.donor_path,input.donor,callbacks,archived ? field(archived,"donor",json_type_object) : nullptr).release());
    add_linked_files(result,input.linked,callbacks);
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
    add_picture_contract(result,picture);
    if (version>=2) {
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
    if (include_warning) add_master_warning(result,input.master);
    if (include_metadata) preview_metadata(result,input.master);
    add_pse_setting(result,!input.pse.empty());
    return result;
}

void trim_plan(std::string& text) {
    require(!text.empty() && text.size()<=65536 && text.find('\0')==text.npos,"invalid plan size or NUL");
    if (text.back()=='\n') {
        text.pop_back();
        if (!text.empty() && text.back()=='\r') text.pop_back();
    }
}

Json parse_json(const std::string& text,json_type type) {
    require(!text.empty() && text.size()<=65536 && text.find('\0')==text.npos,"invalid JSON input size or NUL");
    require(check_json(text,16),"invalid JSON input");
    auto parser=std::unique_ptr<json_tokener,decltype(&json_tokener_free)>(
        json_tokener_new_ex(16),json_tokener_free);
    require(bool(parser),"JSON parser allocation failed");
    json_tokener_set_flags(parser.get(),JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    Json parsed(json_tokener_parse_ex(parser.get(),text.c_str(),int(text.size()+1)),json_object_put);
    require(parsed && json_tokener_get_error(parser.get())==json_tokener_success &&
            json_object_is_type(parsed.get(),type),"invalid JSON input");
    return parsed;
}

// Windows prints a plan with its non-ASCII characters escaped. Accept exactly that form or the original.
void require_unedited(const std::string& received,const std::string& plan) {
    require(received==plan || received==platform::ascii_json(plan),"stale, edited or noncanonical plan");
}

std::string read_recipe(const File& file) {
    // UTF-16 takes two bytes for each character, plus its byte order mark.
    require(file.size() && file.size()<=2*65536+2,"invalid plan or fix list size");
    const auto bytes=file.read(0,file.size());
    file.unchanged();
    auto text=platform::decode_text({bytes.begin(),bytes.end()});
    require(!text.empty() && text.size()<=65536,"invalid plan or fix list size");
    return text;
}

// The caller brings digests from an independently saved record. An edited plan
// cannot supply its own expected digest or substitute a new recipe.
struct ArchiveVerification {
    std::string output_hash;
    Json mapping{nullptr,json_object_put};
    std::map<std::string,std::string> sources;

    ArchiveVerification(const File& plan,const Callbacks& callbacks)
        : output_hash(hash(callbacks.request.patch)) {
        require(plan.identity(callbacks)==hash(callbacks.request.master),
                "Archive plan SHA-256 differs from the saved digest.");
        if (callbacks.request.position) {
            File file(callbacks.request.position);
            mapping=parse_json(read_recipe(file),json_type_object);
        }
    }

    std::string resolve(const std::string& original) {
        const auto path=mapping && has_field(mapping.get(),original.c_str()) ? get_str(mapping.get(),original.c_str()) : original;
        require(!path.empty(),"Choose a nonempty archive source path.");
        return sources.try_emplace(original,absolute(path)).first->second;
    }

    void check_map() const {
        if (!mapping) return;
        json_object_object_foreach(mapping.get(),key,value) {
            (void)value;
            require(sources.contains(key),"An archive source map key is not a source path in the saved plan.");
        }
    }

    void check_output(const File& file,const Callbacks& callbacks) const {
        require(file.identity(callbacks)==output_hash,"Archive output SHA-256 differs from the saved digest.");
    }

    void receipt(Json& result,const File& file,const std::vector<LinkedFile>& linked) const {
        auto details=object();
        str(details,"mode","verified_copy_by_content");
        auto output=object();
        str(output,"path",absolute(platform::to_utf8(file.path)));
        num(output,"bytes",file.size());
        str(output,"sha256",output_hash);
        set(details,"output",output.release());
        auto* resolved=json_object_new_array();
        set(details,"sources",resolved);
        const auto add=[&](const std::string& original,const std::string& actual) {
            auto source=object();
            str(source,"saved_path",original);
            str(source,"path",actual);
            require(json_object_array_add(resolved,source.release())==0,"JSON allocation failed");
        };
        for (const auto& [original,actual]:sources) add(original,actual);
        for (const auto& item:linked) add(item.name,platform::to_utf8(item.file->path));
        set(result,"archive_verification",details.release());
        set(result,"extended_attributes_verified",json_object_new_boolean(false));
        set(result,"native_file_flags_verified",json_object_new_boolean(false));
    }

private:
    static std::string hash(const char* value) {
        std::string digest=value ? value : "";
        require(digest.size()==64 && std::all_of(digest.begin(),digest.end(),[](char c) {
            return (c>='0' && c<='9') || (c>='a' && c<='f') || (c>='A' && c<='F');
        }),"Archive verification needs the saved plan and output SHA-256 digests (64 hexadecimal digits each).");
        for (auto& c:digest) if (c>='A' && c<='F') c=char(c-'A'+'a');
        return digest;
    }
};

std::string source_path(json_object* saved,ArchiveVerification* archive) {
    const auto path=get_str(saved,"path");
    return archive ? archive->resolve(path) : path;
}

std::unique_ptr<Inputs> load_plan_text(const std::string& received,json_object* root,const Callbacks& callbacks,ArchiveVerification* archive=nullptr) {
    const auto version=get_num(root,"version");
    require((version>=1 && version<=3) || (mxf_enabled && version==mxf_plan_version),"Unsupported plan format. Generate a new plan with this copy of Hot/Splice.");
    auto input=std::make_unique<Inputs>(source_path(field(root,"master",json_type_object),archive),
        source_path(field(root,"donor",json_type_object),archive),
        Range{get_num(root,"first"),get_num(root,"end"),get_num(root,"donor_first")},callbacks,
        has_field(root,"pse_not_tested") && json_object_get_boolean(field(root,"pse_not_tested",json_type_boolean)));
    require_unedited(received,dump(serialize(*input,callbacks,version,has_field(root,"master_timecode_warning"),
                                             has_field(root,"master_metadata"),archive ? root : nullptr)));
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
    using Copy=mxf::Copy;
    std::vector<Copy> copies;
    Bytes metadata;
    uint64_t media_size{};

    explicit Map(const Inputs& input) {
        const PictureEdit edit{&input.donor,input.range,input.requested};
#ifdef HOTSPLICE_MXF_WRITE
        if (input.master.mxf) {
            build_mxf(input.master,{&edit,1},input.pse);
            return;
        }
#endif
        build(input.master,{&edit,1},[&](uint64_t frame) {
            return Copy{input.range.uses_donor(frame)?&input.donor_fd:&input.master_fd,input.video(frame)};
        });
    }

    template<class Source>
    Map(const Movie& master,std::span<const PictureEdit> edits,Source video,[[maybe_unused]] std::span<const uint64_t> pse) {
#ifdef HOTSPLICE_MXF_WRITE
        if (master.mxf) {
            build_mxf(master,edits,pse);
            return;
        }
#endif
        build(master,edits,video);
    }

private:
#ifdef HOTSPLICE_MXF_WRITE
    void build_mxf(const Movie& master,std::span<const PictureEdit> edits,std::span<const uint64_t> pse) {
        auto layout=mxf::plan_layout(master,edits,pse);
        copies=std::move(layout.copies);
        media_size=layout.size;
    }
#endif

    template<class Source>
    void build(const Movie& master,std::span<const PictureEdit> edits,Source video) {
        std::optional<h26x::Timing> timing;
        const auto& track=master.tracks[Video];
        std::vector<h26x::Sample> samples;
        if (h26x::partial_join(track,edits)) {
            samples=h26x::join_pictures(master,edits);
            timing=h26x::join_timing(track,edits,samples);
        } else if (track.coded) timing=h26x::plan_timing(track,edits);
        const auto* times=timing ? &*timing : nullptr;
        std::vector<std::vector<uint64_t>> offsets(master.tracks.size());
        std::vector<uint32_t> sizes(track.samples);
        struct Item { size_t track; size_t index; const Chunk* chunk; };
        std::vector<Item> items;
        for (size_t j=0;j<master.tracks.size();++j) {
            const auto& track=master.tracks[j];
            offsets[j].resize(track.chunks.size());
            for (size_t i=0;i<track.chunks.size();++i) items.push_back({j,i,&track.chunks[i]});
        }
        std::sort(items.begin(),items.end(),[](auto a,auto b) {
            return a.chunk->bytes.offset<b.chunk->bytes.offset;
        });
        uint64_t pos=master.ftyp.size()+16;
        auto advance=[&](uint64_t count) {
            require(count<=uint64_t(INT64_MAX)-pos,"output size overflow");
            pos+=count;
            media_size+=count;
        };
        auto add=[&](const File& file,Span bytes) {
            if (!copies.empty() && copies.back().file==&file &&
                copies.back().source.offset+copies.back().source.size==bytes.offset)
                copies.back().source.size+=bytes.size;
            else copies.push_back({&file,bytes});
            advance(bytes.size);
        };
        for (const auto& item:items) {
            const auto& chunk=*item.chunk;
            offsets[item.track][item.index]=pos;
            if (item.track!=Video) {
                add(master.file,chunk.bytes);
                continue;
            }
            for (uint64_t i=chunk.first;i<uint64_t(chunk.first)+chunk.count;++i) {
                if (samples.empty()) {
                    const auto source=video(i);
                    sizes[i]=uint32_t(source.source.size);
                    add(*source.file,source.source);
                    continue;
                }
                const auto& sample=samples[i];
                const auto& movie=*sample.source;
                const auto span=movie.tracks[Video].frames[sample.index];
                sizes[i]=uint32_t(span.size);
                auto from=span.offset;
                if (sample.retag) {
                    for (const auto header:h26x::hevc_splice_headers(movie.file,span,track.coded->syntax.length_bytes)) {
                        add(movie.file,{from,header-from});
                        copies.push_back({nullptr,{},Bytes{uint8_t(18<<1)}});
                        advance(1);
                        from=header+1;
                    }
                }
                add(movie.file,{from,span.offset+span.size-from});
            }
        }
        metadata=master.mapped_metadata(offsets,sizes,times).encode();
        if (master.faststart) {
            // All emitted chunk offsets have fixed 64-bit widths, so moving
            // the index ahead of the media does not change the index length.
            const auto index_size=metadata.size();
            for (auto& track:offsets) {
                for (auto& offset:track) offset+=index_size;
            }
            metadata=master.mapped_metadata(offsets,sizes,times).encode();
            require(metadata.size()==index_size,"Movie index size changed while planning faststart output.");
        }
    }
};

#ifdef HOTSPLICE_MXF_WRITE
// One forward pass into an empty file. A picture being replaced is absent from
// the layout, so its old bytes never enter the new file.
void copy_mxf(platform::Handle fd,const Map& map,const Callbacks& callbacks) {
    Bytes block(1024*1024);
    uint64_t copied=0;
    const auto advance=[&](uint64_t count) {
        copied+=count;
        callbacks.update(HOTSPLICE_WRITING,copied,map.media_size);
    };
    for (const auto& copy:map.copies) {
        write_all(fd,copy.built,copy.built.size());
        advance(copy.built.size());
        const auto length=copy.file ? copy.source.size : copy.zeros;
        for (uint64_t pos=0;pos<length;) {
            callbacks.check();
            const auto count=size_t(std::min<uint64_t>(length-pos,block.size()));
            if (copy.file) copy.file->read(copy.source.offset+pos,block.data(),count);
            else std::fill_n(block.begin(),count,uint8_t(0));
            write_all(fd,block,count);
            pos+=count;
            advance(count);
        }
    }
    require(copied==map.media_size,"MXF copy length differs from its plan");
}
#endif

// Descriptive boxes from outside the index. They go after the media.
Bytes trailing_metadata(const Movie& movie) {
    auto bytes=movie.file_meta;
    bytes.insert(bytes.end(),movie.xmp.begin(),movie.xmp.end());
    return bytes;
}

void copy_media(platform::Handle fd,const Inputs& input,const Map& map,const Callbacks& callbacks) {
#ifdef HOTSPLICE_MXF_WRITE
    if (input.master.mxf) return copy_mxf(fd,map,callbacks);
#endif
    write_all(fd,input.master.ftyp,input.master.ftyp.size());
    if (input.master.faststart) write_all(fd,map.metadata,map.metadata.size());
    Bytes header{0,0,0,1,'m','d','a','t'};
    append64(header,map.media_size+16);
    write_all(fd,header,header.size());
    Bytes block(1024*1024);
    uint64_t copied=0;
    for (const auto& copy:map.copies) {
        if (!copy.built.empty()) {
            callbacks.check();
            write_all(fd,copy.built,copy.built.size());
            copied+=copy.built.size();
            callbacks.update(HOTSPLICE_WRITING,copied,map.media_size);
        }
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
    const auto trailing=trailing_metadata(input.master);
    write_all(fd,trailing,trailing.size());
}

uint64_t output_size(const Inputs& input,const Map& map) {
    if (input.master.mxf) return map.media_size;
    const auto size=input.master.ftyp.size()+16+map.media_size+map.metadata.size()+trailing_metadata(input.master).size();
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

#ifdef HOTSPLICE_MXF_WRITE
// The full reader has accepted the output already. Its facts must equal the master's.
void check_mxf_structure(const Movie& master,const Movie& output) {
    require(bool(output.mxf),"The output is not MXF");
    const auto& a=*master.mxf;
    const auto& b=*output.mxf;
    require(a.opaque_picture==b.opaque_picture,"MXF picture verification mode differs from the master.");
    if (!a.opaque_picture) check_video_compatibility(master,output);
    require(output.timecode==master.timecode && output.timecode_frames==master.timecode_frames &&
            output.tracks.size()==master.tracks.size() && output.track_order==master.track_order &&
            a.elements==b.elements && a.partitions.size()==b.partitions.size() && a.packages.size()==b.packages.size() &&
            a.constant_index==b.constant_index && a.programme==b.programme && a.linked.size()==b.linked.size(),"MXF structure, duration or timecode differs from the master");
    for (size_t i=0;i<master.tracks.size();++i) {
        const auto& x=master.tracks[i];
        const auto& y=output.tracks[i];
        require(x.kind==y.kind && x.samples==y.samples && x.codec==y.codec && x.handler_name==y.handler_name &&
                x.chunks.size()==y.chunks.size(),"An MXF track differs from the master");
    }
}
#endif

void check_sound_repair(const Movie& master) {
    require(!master.mxf || !master.mxf->has_peak_envelope,
            "This MXF stores a peak level envelope that a sound repair would make wrong. Use a master without one.");
}

void add_requests(std::vector<SoundRequest>& sounds,const AudioSplice& splice,const AudioSelection& selection) {
    for (const auto& track:splice.resolve_request(selection))
        for (const auto& route:track.routes)
            sounds.push_back({&splice.donor,track.master_track,route.master_channel,route.donor_track,route.donor_channel,
                              track.start,track.end,track.donor_start,track.start ? selection.fade : 0,
                              track.end<track.track_end ? selection.fade : 0});
}

#ifdef HOTSPLICE_MXF_WRITE
// Every check of a finished MXF. Takes the edits as requested. MXF shows every stored picture, so no range needs translating.
void check_mxf(const Movie& master,const Movie& output,std::span<const PictureEdit> pictures,const std::vector<SoundRequest>& sounds,
               std::span<const DecodeWindow> decode,const Callbacks& callbacks,bool reset_pse=false) {
    check_mxf_structure(master,output);
    std::vector<PictureRequest> requests;
    std::vector<PictureEdit> edits;
    for (const auto& edit:pictures) {
        requests.push_back({&edit.donor->file,edit.displayed});
        edits.push_back({edit.donor,edit.displayed,edit.displayed});
    }
    std::vector<SoundChange> changes;
    for (const auto& sound:sounds) changes.push_back({sound.track,sound.first,sound.end,sound.channel});
    const bool opaque=master.mxf->opaque_picture;
    verify_mxf(master.file,output.file,requests,changes,callbacks,reset_pse,opaque);
    if (!sounds.empty()) prove_mxf_sound(master.file,output.file,sounds,callbacks);
    if (!opaque) independent_verify_mxf(master,output,edits,decode,changes,callbacks);
}
#endif

// The pictures to decode: all of them, or each fix with the picture on either side.
std::vector<DecodeWindow> decode_windows(std::span<const Range> ranges,uint64_t samples,Verification verification) {
    if (verification==Verification::FullDecode) return {{0,samples}};
    std::vector<DecodeWindow> windows;
    for (const auto& r:ranges) {
        const DecodeWindow window{r.first-(r.first>0),r.end+(r.end<samples)};
        if (!windows.empty() && windows.back().end>=window.first) windows.back().end=window.end;
        else windows.push_back(window);
    }
    return windows;
}

uint64_t decoded_pictures(std::span<const DecodeWindow> windows) {
    uint64_t decoded=0;
    for (const auto& window:windows) decoded+=window.end-window.first;
    return decoded;
}

uint64_t check(const Inputs& input,const Movie& movie,const Map& map,Verification verification,
               const Callbacks& callbacks) {
    const auto& output=movie.file;
    require(!aliases(input.master_fd,output) && !aliases(input.donor_fd,output),"output aliases input");
#ifdef HOTSPLICE_MXF_WRITE
    if (input.master.mxf) {
        require(output.size()==output_size(input,map),"output length differs from copy map");
        const PictureEdit edit{&input.donor,input.requested,input.requested};
        const auto decode=input.master.tracks[Video].coded ? DecodeWindow{0,0} :
            decode_windows({&input.requested,1},input.master.tracks[Video].samples,verification).front();
        check_mxf(input.master,movie,{&edit,1},{},{&decode,1},callbacks,!input.pse.empty());
        input.unchanged();
        output.unchanged();
        return decode.end-decode.first;
    }
#endif
    const bool coded=input.master.tracks[Video].coded!=nullptr;
    verify_mov_identity(input.master_fd,output,callbacks,coded);
    require(movie.faststart==input.master.faststart && movie.metadata.encode()==map.metadata &&
            movie.ftyp==input.master.ftyp && movie.file_meta==input.master.file_meta && movie.xmp==input.master.xmp &&
            movie.timecode==input.master.timecode,
            "output metadata, offsets or timecode differ");
    require(output.size()==output_size(input,map),"output length differs from copy map");
    const std::vector<PictureRequest> request{{&input.donor_fd,input.requested}};
    const auto range=stored_pictures(input.master_fd,request,callbacks).front();
    uint64_t samples=input.master.tracks[Video].samples;
    DecodeWindow decode{0,samples};
    if (verification==Verification::SeamDecode)
        decode={range.first-(range.first>0),range.end+(range.end<samples)};
    if (coded) decode={0,0};
    const PictureEdit edit{&input.donor,range,input.requested};
    const auto partial=h26x::partial_join(input.master.tracks[Video],{&edit,1});
    independent_verify(input.master,movie,edit,decode,callbacks);
    if (!partial && (input.master.tracks[Video].media_edit || input.donor.tracks[Video].media_edit))
        independent_verify_display(input.master,input.donor,movie,input.requested,callbacks);
    prove_output(input.master_fd,output,true,{},callbacks);
    if (partial) prove_hevc_join(input.master_fd,output,request,callbacks);
    else if (coded) prove_coded_pictures(input.master_fd,output,request,callbacks);
    input.unchanged();
    output.unchanged();
    return decode.end-decode.first;
}

const char* layout_check_name(const Movie& master) {
    return master.mxf ? "mxf_retained_bytes_verified" : "mov_metadata_verified";
}

const char* verification_name(Verification verification,const Movie& master) {
    if (master.tracks[Video].coded) return "coded-pictures";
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
    void check_folder() const {
        bool same=false;
        try { same=platform::Directory(folder).identity().same_file(dir.identity()); }
        catch (const std::runtime_error&) {} // nothing there
        if (!same) throw Failure(HOTSPLICE_IO_ERROR,"The output folder was moved or replaced while Hot/Splice was working, so nothing was saved. Check the folder, then try again.");
    }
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
    std::filesystem::path folder;
    platform::Directory dir;
    std::string name,temporary;
    platform::Handle writer=platform::invalid_handle;

    explicit Destination(const std::filesystem::path& path)
        : folder(std::filesystem::absolute(path.has_parent_path()?path.parent_path():std::filesystem::path("."))),dir(folder),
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
    num(snapshot,"flags",request.flags & ~(HOTSPLICE_DRY_RUN|HOTSPLICE_DETAILED_PROGRESS|HOTSPLICE_ACCEPT_LEVELS));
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
    std::string md5;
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
    auto md5=output_md5(candidate,callbacks);
    auto verified=Clock::now();
    callbacks.phase(HOTSPLICE_PUBLISHING);
    auto ready=destination.prepare_permissions(fd,candidate,master);
    platform::flush_file(fd);
    require(ready.same_snapshot(platform::file_info(fd)),"file changed during operation");
    callbacks.check();
    // Keep these checks immediately before giving the verified file its final name.
    destination.check_folder();
    check_inputs();
    destination.publish(candidate);
    return {identified,copied,verified,Clock::now(),decoded,candidate.read_bytes.load(std::memory_order_relaxed),std::move(md5)};
}

void add_levels(Json& data,const LevelsFinding& levels,bool accepted) {
    if (!levels.warning.empty()) {
        str(data,"levels_warning",levels.warning);
        set(data,"levels_accepted",json_object_new_boolean(accepted));
    }
    if (!levels.note.empty()) str(data,"levels_note",levels.note);
    if (!levels.note_code.empty()) str(data,"levels_note_code",levels.note_code);
    if (levels.total) {
        auto coverage=object();
        str(coverage,"coverage",!levels.checked ? "none" : levels.checked==levels.total ? "all" : "sample");
        num(coverage,"checked",levels.checked);
        num(coverage,"inserted",levels.total);
        set(data,"levels_check",coverage.release());
    }
}

// Says in every receipt whether these pictures were decoded, and by what.
void add_picture_check(Json& data,const PictureCheck& check,bool preview) {
    if (!check.applies()) return;
    auto found=object();
    str(found,"status",!check.requested() ? "not_checked" : preview ? "requested" : "checked");
    if (check.requested()) {
        str(found,"decoder",check.name());
        str(found,"version",check.version());
        if (!check.path().empty()) str(found,"program",check.path());
        if (!preview) num(found,"pictures",check.pictures());
    } else str(found,"reason","No picture check was asked for.");
    set(data,"picture_check",found.release());
}

// The one thing inside a new picture that isn't the fix's.
std::string add_picture_timecode(Json& data,const Movie& master,std::span<const PictureEdit> edits) {
    if (!master.mxf || !mpeg2::holds_clocks(master.tracks[Video],edits)) return {};
    constexpr auto note="The new pictures keep the master's timecode inside them. Everything else in them comes from the fix.";
    str(data,"picture_timecode",note);
    return std::string(note)+"\n";
}

std::string picture_check_summary(const PictureCheck& check) {
    if (!check.applies()) return {};
    if (!check.requested()) return "Picture check: off. No decoder will look at these pictures. Add --picture-check to turn it on.\n";
    return "Picture check: "+check.name()+" ("+check.version()+") will decode every picture before the new movie is saved.\n";
}

std::string levels_coverage(const LevelsFinding& levels) {
    if (!levels.total) return {};
    return "Levels check examined "+std::to_string(levels.checked)+" of "+
           std::to_string(levels.total)+" inserted pictures.";
}

std::string levels_summary(const LevelsFinding& levels) {
    const auto coverage=levels_coverage(levels);
    return (coverage.empty() ? "" : coverage+"\n")+
           (levels.warning.empty() ? "" : "Warning: "+levels.warning+"\n")+(levels.note.empty() ? "" : levels.note+"\n");
}

// A levels change can be intended, so it stops for a person's answer. Batches and agents can't give one.
std::optional<Report> unaccepted_levels(const LevelsFinding& levels,const Callbacks& callbacks) {
    if (levels.warning.empty() || callbacks.request.flags&HOTSPLICE_ACCEPT_LEVELS ||
        (callbacks.editor && callbacks.editor->accepted_levels==levels.warning)) return {};
    auto data=object();
    add_levels(data,levels,false);
    return Report{dump(data),levels_coverage(levels),HOTSPLICE_INPUT_REJECTED,levels.warning};
}

Report write_verify_publish(Destination& destination,const Inputs& input,const Map& map,const LevelsFinding& levels,
                            PictureCheck& pictures,Verification verification,Clock::time_point start,const Callbacks& callbacks) {
    const auto size=output_size(input,map);
    const auto result=publish_verified(destination,input.master_fd,size,callbacks,
        [&](platform::Handle fd) { copy_media(fd,input,map,callbacks); },
        [&](const File& candidate) {
            const Movie movie(candidate,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING);
            const auto decoded=check(input,movie,map,verification,callbacks);
            const PictureEdit edit{&input.donor,input.range,input.requested};
            pictures.compare(input.master,{&edit,1},movie,callbacks);
            return decoded;
        },
        [&] { input.unchanged(); });
    auto data=object();
    str(data,"verification",verification_name(verification,input.master));
    num(data,"decoded_frames",result.decoded);
    add_picture_check(data,pictures,false);
    const PictureEdit edit{&input.donor,input.range,input.requested};
    add_picture_timecode(data,input.master,{&edit,1});
    add_picture_contract(data,input.master.tracks[Video]);
    set(data,layout_check_name(input.master),json_object_new_boolean(true));
    if (input.master.mxf) str(data,"advice",check_advice);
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
    str(data,"output_md5",result.md5);
    num(data,"master_read_bytes",input.master_fd.read_bytes.load(std::memory_order_relaxed));
    num(data,"donor_read_bytes",input.donor_fd.read_bytes.load(std::memory_order_relaxed));
    num(data,"candidate_read_bytes",result.candidate_reads);
    str(data,"copy_mode","full-write");
    str(data,"credit","Made with Hot/Splice");
    add_levels(data,levels,true);
    add_pse_setting(data,!input.pse.empty());
    const auto notes=broadcast_edit_notes(data,input.master,{&edit,1},false);
    callbacks.phase(HOTSPLICE_COMPLETE);
    auto result_report=report(data);
    if (!notes.empty()) result_report.summary+="\n"+notes;
    return result_report;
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

struct FixDonor {
    std::string path;
    File file;
    std::optional<Movie> picture;
    Json identity{nullptr,json_object_put};
    FixDonor(std::string name) : path(std::move(name)),file(path) {}
};

Json file_identity(const std::string& path,const File& file,const Callbacks& callbacks,json_object* saved=nullptr) {
    auto data=object();
    add_source_content(data,path,file,callbacks,saved,true);
    return data;
}

uint64_t fix_position(json_object* edit,const char* key,const Movie& movie) {
    if (has_field(edit,key) && json_object_is_type(json_object_object_get(edit,key),json_type_string))
        return picture_position(movie,parse_position(get_str(edit,key),true));
    return get_num(edit,key);
}

void append_json(json_object* array,Json element) {
    require(json_object_array_add(array,element.release())==0,"JSON allocation failed");
}

struct ManyInputs {
    std::string path;
    File file;
    Movie master;
    std::vector<LinkedFile> linked;
    Json plan;
    std::string summary;
    std::map<std::string,FixDonor> donors;
    std::vector<PictureEdit> pictures;
    std::vector<std::unique_ptr<AudioSplice>> audio;
    // The request as displayed. Verification uses these and leaves the writer's lists alone.
    std::vector<PictureEdit> requested_pictures;
    std::vector<SoundRequest> requested_sounds;
    std::vector<uint64_t> pse;

    ManyInputs(const std::string& name,json_object* edits,bool saved,const Callbacks& callbacks,
               bool include_warning=true,bool include_metadata=true,bool reset_pse=false,
               ArchiveVerification* archive=nullptr,json_object* archived_master=nullptr)
        : path(absolute(name)),file(path),master(read_master(file,callbacks)),plan(object()) {
        const auto count=json_object_array_length(edits);
        require(count>=2 && count<=32,"A fix list needs 2 to 32 edits.");
#ifdef HOTSPLICE_MXF_WRITE
        linked=find_linked_files(path,master,callbacks);
#endif
        num(plan,"version",4);
        if (master.mxf) str(plan,"container","MXF");
        set(plan,"master",file_identity(path,file,callbacks,archived_master).release());
        add_linked_files(plan,linked,callbacks);
        add_picture_contract(plan,master.tracks[Video]);
        auto* resolved=json_object_new_array();
        set(plan,"edits",resolved);
        for (size_t i=0;i<count;++i) {
            callbacks.check();
            try {
                resolve(json_object_array_get_idx(edits,i),saved,resolved,callbacks,archive);
            } catch (const Failure&) {
                throw;
            } catch (const std::system_error&) {
                throw;
            } catch (const std::runtime_error& error) {
                throw std::runtime_error("Fix "+std::to_string(i+1)+": "+error.what());
            }
        }
        std::sort(pictures.begin(),pictures.end(),[](const PictureEdit& a,const PictureEdit& b) {
            return a.stored.first<b.stored.first;
        });
        std::sort(requested_pictures.begin(),requested_pictures.end(),[](const PictureEdit& a,const PictureEdit& b) {
            return a.displayed.first<b.displayed.first;
        });
        for (size_t i=1;i<pictures.size();++i)
            require(pictures[i-1].stored.end<=pictures[i].stored.first,"Picture fixes overlap.");
        if (master.tracks[Video].coded) {
            h26x::check_joins(pictures);
            check_whole_runs(master,pictures);
        }
        check_layout(master,pictures);
        check_audio_targets();
        if (include_warning) add_master_warning(plan,master);
        if (include_metadata) {
            preview_metadata(plan,master);
            // Leave the existing fix-list capacity available when clip labels
            // would push an otherwise valid native plan over the size limit.
            if (!saved && dump(plan).size()>=65536)
                json_object_object_del(plan.get(),"master_metadata");
        }
        pse=reset_pse_offsets(master,reset_pse,!pictures.empty());
        add_pse_setting(plan,!pse.empty());
        require(dump(plan).size()<65536,"The resolved fix plan exceeds 64 KiB. Use fewer fixes or shorter paths.");
        unchanged();
    }

    void unchanged() const {
        file.unchanged();
        for (const auto& [name,source]:donors) source.file.unchanged();
        for (const auto& item:linked) item.file->unchanged();
    }

private:
    void resolve(json_object* entry,bool saved,json_object* resolved,const Callbacks& callbacks,ArchiveVerification* archive) {
        require(json_object_is_type(entry,json_type_object),"Expected an edit object.");
        const auto kind=get_str(entry,"kind");
        require(kind=="picture" || kind=="audio","Use picture or audio for kind.");
        auto* saved_donor=saved ? field(entry,"donor",json_type_object) : nullptr;
        const auto name=absolute(saved ? get_str(saved_donor,"path") : get_str(entry,"donor"));
        auto& source=donors.try_emplace(name,archive ? source_path(saved_donor,archive) : name).first->second;
        require(!aliases(file,source.file),"The master and donor must be separate files.");
        auto edit=object();
        str(edit,"kind",kind);
        if (!source.identity) source.identity=file_identity(source.path,source.file,callbacks,archive ? saved_donor : nullptr);
        set(edit,"donor",json_object_get(source.identity.get()));
        summary+="Fix "+std::to_string(json_object_array_length(resolved)+1)+", "+kind+" from "+terminal_text(name)+"\n";
        if (kind=="picture") {
            require(saved || json_object_object_length(entry)==5,"Use kind, donor, first, end and donor_first.");
            if (!source.picture) source.picture.emplace(source.file,callbacks);
            const auto& donor=*source.picture;
            const Range range{fix_position(entry,"first",master),fix_position(entry,"end",master),
                              fix_position(entry,"donor_first",donor)};
            const auto& target=master.tracks[Video];
            const auto& patch=donor.tracks[Video];
            require(range.first<range.end && range.end<=target.visible_samples() &&
                    range.donor_first<=patch.visible_samples() &&
                    range.end-range.first<=patch.visible_samples()-range.donor_first,"invalid half-open range");
            check_fix_matches(master,donor);
            requested_pictures.push_back({&donor,{},range});
            pictures.push_back(check_cuts(master,donor,range));
            num(edit,"first",range.first);
            num(edit,"end",range.end);
            num(edit,"donor_first",range.donor_first);
            summary+="  Master "+picture_point(master,range.first)+" through "+picture_point(master,range.end-1)+
                     ". Donor "+picture_point(donor,range.donor_first)+" through "+
                     picture_point(donor,range.donor_first+range.end-range.first-1)+".\n";
            std::string unused;
            preview_timecode(unused,edit,master,range.first,range.end-1);
        } else {
            require(saved || json_object_object_length(entry)==6,"Use kind, donor, at_sample or at, donor_first, samples and map.");
            resolve_audio(entry,source,edit,saved,callbacks);
        }
        append_json(resolved,std::move(edit));
    }

    void resolve_audio(json_object* entry,FixDonor& source,Json& edit,bool saved,const Callbacks& callbacks) {
        const auto& picture=master.tracks[Video];
        check_sound_repair(master);
        const char* frame_key=saved ? "at_frame" : "at";
        const bool sample=has_field(entry,"at_sample");
        require(sample!=has_field(entry,frame_key) && !(has_field(entry,"at_frame") && has_field(entry,"at")),
                "Choose exactly one of at_sample and at.");
        const auto routes=get_str(entry,"map");
        AudioSelection selection;
        selection.routes=routes;
        selection.editor_routes=true;
        selection.donor_start=get_num(entry,"donor_first");
        selection.length=get_num(entry,"samples");
        require(selection.length && !routes.empty(),"Enter a positive sample count and explicit audio map.");
        if (sample) {
            selection.start_sample=get_num(entry,"at_sample");
            num(edit,"at_sample",*selection.start_sample);
        } else {
            selection.start_picture=fix_position(entry,frame_key,master);
            require(*selection.start_picture<picture.visible_samples(),"Choose a picture position within the master.");
            num(edit,"at_frame",*selection.start_picture);
        }
        num(edit,"donor_first",selection.donor_start);
        num(edit,"samples",selection.length);
        str(edit,"map",routes);
        auto change=std::make_unique<AudioSplice>(master,source.file,selection,callbacks);
        add_requests(requested_sounds,*change,selection);
        auto* tracks=json_object_new_array();
        set(edit,"tracks",tracks);
        for (const auto& channel_edit:change->edits) {
            auto track=object();
            num(track,"master_track",channel_edit.master_track+1);
            num(track,"first_sample",channel_edit.start);
            num(track,"end_sample_exclusive",channel_edit.end);
            num(track,"donor_first_sample",channel_edit.donor_start);
            summary+="  Master audio track "+std::to_string(channel_edit.master_track+1)+" samples "+
                     std::to_string(channel_edit.start)+" through "+std::to_string(channel_edit.end-1)+
                     ". Donor starts at sample "+std::to_string(channel_edit.donor_start)+".\n";
            auto* mapping=json_object_new_array();
            set(track,"routes",mapping);
            for (const auto& route:channel_edit.routes) {
                auto fields=object();
                num(fields,"master_channel",route.master_channel+1);
                num(fields,"donor_track",route.donor_track+1);
                num(fields,"donor_channel",route.donor_channel+1);
                summary+="    Channel "+std::to_string(route.master_channel+1)+" from donor track "+
                         std::to_string(route.donor_track+1)+" channel "+std::to_string(route.donor_channel+1)+".\n";
                const auto& pcm=change->master_tracks[channel_edit.master_track]->pcm;
                set(fields,"byte_order_converted",json_object_new_boolean(
                    pcm.big_endian!=change->donor_format(route.donor_track).big_endian));
                append_json(mapping,std::move(fields));
            }
            append_json(tracks,std::move(track));
        }
        audio.push_back(std::move(change));
    }

    void check_audio_targets() const {
        using Target=std::tuple<unsigned,unsigned,uint64_t,uint64_t>;
        std::vector<Target> targets;
        for (const auto& splice:audio)
            for (const auto& edit:splice->edits)
                for (const auto& route:edit.routes)
                    targets.emplace_back(edit.master_track,route.master_channel,edit.start,edit.end);
        std::sort(targets.begin(),targets.end());
        for (size_t i=1;i<targets.size();++i) {
            const auto [track,channel,first,end]=targets[i];
            const auto [prev_track,prev_channel,prev_first,prev_end]=targets[i-1];
            require(track!=prev_track || channel!=prev_channel || first>=prev_end,
                    "Audio fixes overlap on the same destination track and channel.");
        }
    }
};

struct AudioWindow {
    AudioSplice* splice;
    AudioSplice::Window window;
};

struct AudioRegion {
    Span bytes;
    std::vector<size_t> windows;
    uint32_t selected;
    const Track* track;
};

struct ManyMap {
    std::optional<Map> picture;
    std::vector<Map::Copy> original;
    std::vector<AudioWindow> windows;
    std::vector<AudioRegion> regions;
    uint64_t size;

    explicit ManyMap(const ManyInputs& input,const Callbacks& callbacks) : size(input.file.size()) {
        if (input.pictures.empty()) original.push_back({&input.file,{0,size}});
        else {
            picture.emplace(input.master,std::span<const PictureEdit>(input.pictures),[&](uint64_t frame) {
                const auto end=std::upper_bound(input.pictures.begin(),input.pictures.end(),frame,
                    [](uint64_t index,const PictureEdit& edit) { return index<edit.stored.first; });
                if (end!=input.pictures.begin()) {
                    const auto& edit=*std::prev(end);
                    if (edit.stored.uses_donor(frame))
                        return Map::Copy{&edit.donor->file,edit.donor->tracks[Video].frames.at(
                            edit.stored.donor_first+frame-edit.stored.first)};
                }
                return Map::Copy{&input.file,input.master.tracks[Video].frames.at(frame)};
            },input.pse);
            size=picture->media_size;
            if (!input.master.mxf) size+=input.master.ftyp.size()+16+picture->metadata.size()+trailing_metadata(input.master).size();
            require(size<=uint64_t(INT64_MAX),"The new movie exceeds the supported file size.");
        }
        build_regions(input,callbacks);
    }

    void build_regions(const ManyInputs& input,const Callbacks& callbacks) {
        struct Event { uint64_t position; bool begin; size_t window; };
        std::vector<Event> events;
        for (const auto& splice:input.audio) {
            for (const auto& window:splice->write_windows()) {
                events.push_back({window.bytes.offset,true,windows.size()});
                events.push_back({window.bytes.offset+window.bytes.size,false,windows.size()});
                windows.push_back({splice.get(),window});
            }
        }
        std::sort(events.begin(),events.end(),[](const Event& a,const Event& b) {
            return std::tie(a.position,a.begin)<std::tie(b.position,b.begin);
        });
        std::set<size_t> active;
        uint64_t from=0;
        for (const auto& event:events) {
            callbacks.check();
            if (!active.empty() && from<event.position) {
                AudioRegion region{{from,event.position-from},{active.begin(),active.end()},0,nullptr};
                for (const auto index:active) {
                    const auto& [splice,window]=windows[index];
                    const auto& edit=splice->edits[window.edit];
                    const auto* track=splice->master_tracks[edit.master_track];
                    const auto stride=track->stored_audio_frame_bytes();
                    require((!region.track || region.track==track) && (from-window.bytes.offset)%stride==0 &&
                            region.bytes.size%stride==0,"Audio chunk layout is ambiguous.");
                    region.track=track;
                    for (const auto& route:edit.routes)
                        region.selected|=uint32_t(1)<<route.master_channel;
                }
                regions.push_back(std::move(region));
            }
            if (event.begin) active.insert(event.window);
            else active.erase(event.window);
            from=event.position;
        }
    }

    // Verification rereads the candidate. Only the writer emits blocks, at EOF.
    void transfer(const ManyInputs& input,platform::Handle fd,const File* candidate,const Callbacks& callbacks) const {
        constexpr size_t block_size=1024*1024;
        Bytes source(block_size),result(block_size),donor(block_size);
        uint64_t written=0;
        const auto transfer_block=[&](const Bytes& data,size_t count) {
            if (candidate) {
                for (size_t offset=0;offset<count;) {
                    callbacks.check();
                    const auto n=std::min(count-offset,result.size());
                    candidate->read(written+offset,result.data(),n);
                    require(std::memcmp(data.data()+offset,result.data(),n)==0,
                            "Output bytes differ from the intended source.");
                    offset+=n;
                }
            } else write_all(fd,data,count);
            written+=count;
        };
        const bool boxes=picture && !input.master.mxf;
        if (boxes) {
            transfer_block(input.master.ftyp,input.master.ftyp.size());
            if (input.master.faststart) transfer_block(picture->metadata,picture->metadata.size());
            Bytes header{0,0,0,1,'m','d','a','t'};
            append64(header,picture->media_size+16);
            transfer_block(header,header.size());
        }
        auto region=regions.begin();
        for (const auto& copy:picture ? picture->copies : original) {
            transfer_block(copy.built,copy.built.size());
            for (auto left=copy.zeros;left;) {
                const auto count=size_t(std::min<uint64_t>(left,block_size));
                std::fill_n(source.begin(),count,uint8_t(0));
                transfer_block(source,count);
                left-=count;
            }
            for (uint64_t pos=copy.source.offset,end=pos+copy.source.size;pos<end;) {
                callbacks.check();
                const bool master_source=copy.file==&input.file;
                const bool has_region=master_source && region!=regions.end() && region->bytes.offset<end;
                require(!has_region || region->bytes.offset>=pos,"The PCM region is outside the master copy map.");
                const auto until=has_region ? region->bytes.offset : end;
                if (pos<until) {
                    const auto count=std::min<uint64_t>(until-pos,block_size);
                    copy.file->read(pos,source.data(),count);
                    transfer_block(source,count);
                    pos+=count;
                } else {
                    const auto width=region->track->stored_audio_frame_bytes();
                    const auto limit=region->bytes.offset+region->bytes.size;
                    require(limit<=end,"A PCM region crosses a copy boundary.");
                    while (pos<limit) {
                        callbacks.check();
                        const auto frames=std::min<uint64_t>((limit-pos)/width,block_size/128);
                        const auto count=frames*width;
                        copy.file->read(pos,source.data(),count);
                        if (candidate) candidate->read(written,result.data(),count);
                        else AudioSplice::copy_unselected(*region->track,region->selected,frames,source.data(),result.data());
                        for (const auto index:region->windows) {
                            const auto& [splice,window]=windows[index];
                            const auto first=window.first+(pos-window.bytes.offset)/width;
                            auto& edit=splice->edits[window.edit];
                            if (candidate) splice->check_words(edit,first,frames,source.data(),result.data(),donor);
                            else splice->compose_words(edit,first,frames,source.data(),result.data(),donor);
                        }
                        if (candidate)
                            require(std::memcmp(source.data(),result.data(),count)==0,"Unselected PCM words differ from the master.");
                        else write_all(fd,result,count);
                        written+=count;
                        pos+=count;
                        if (!candidate) callbacks.update(HOTSPLICE_WRITING,written,size);
                    }
                    ++region;
                }
                if (!candidate) callbacks.update(HOTSPLICE_WRITING,written,size);
            }
        }
        if (boxes) {
            if (!input.master.faststart) transfer_block(picture->metadata,picture->metadata.size());
            const auto trailing=trailing_metadata(input.master);
            transfer_block(trailing,trailing.size());
        }
        require(written==size && region==regions.end(),"The copy map did not cover the whole fix set.");
    }
};

uint64_t check_many(const ManyInputs& input,const ManyMap& map,const File& candidate,Verification verification,
                    const Callbacks& callbacks) {
    require(!aliases(candidate,input.file),"Output aliases the master.");
    for (const auto& [path,donor]:input.donors)
        require(!aliases(candidate,donor.file),"Output aliases a donor.");
    require(candidate.size()==map.size,"The output length differs from the fix plan.");
    Movie output(candidate,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING);
#ifdef HOTSPLICE_MXF_WRITE
    if (input.master.mxf) {
        // Packed D-10 audio is checked by the independent MXF reader below.
        if (!input.master.mxf->d10) map.transfer(input,platform::invalid_handle,&candidate,callbacks);
        std::vector<Range> ranges;
        for (const auto& edit:input.requested_pictures) ranges.push_back(edit.displayed);
        const auto decode=input.master.tracks[Video].coded ? std::vector<DecodeWindow>{{0,0}} :
            decode_windows(ranges,input.master.tracks[Video].samples,verification);
        check_mxf(input.master,output,input.requested_pictures,input.requested_sounds,decode,callbacks,!input.pse.empty());
        input.unchanged();
        candidate.unchanged();
        return decoded_pictures(decode);
    }
#endif
    const bool coded=input.master.tracks[Video].coded!=nullptr;
    verify_mov_identity(input.file,candidate,callbacks,coded && !input.pictures.empty());
    map.transfer(input,platform::invalid_handle,&candidate,callbacks);
    auto pictures=input.requested_pictures;
    std::vector<PictureRequest> shown;
    for (const auto& edit:pictures) shown.push_back({&edit.donor->file,edit.displayed});
    const auto stored=stored_pictures(input.file,shown,callbacks);
    for (size_t i=0;i<pictures.size();++i) pictures[i].stored=stored[i];
    const auto decode=coded ? std::vector<DecodeWindow>{{0,0}} : decode_windows(stored,input.master.tracks[Video].samples,verification);
    independent_verify_many(input.master,output,pictures,decode,callbacks);
    const auto partial=h26x::partial_join(input.master.tracks[Video],pictures);
    if (!partial && (input.master.tracks[Video].media_edit ||
        std::any_of(pictures.begin(),pictures.end(),[](const PictureEdit& edit) {
            return edit.donor->tracks[Video].media_edit;
        })))
        independent_verify_display_many(input.master,output,pictures,callbacks);
    prove_output(input.file,candidate,!pictures.empty(),input.requested_sounds,callbacks);
    if (partial) prove_hevc_join(input.file,candidate,shown,callbacks);
    else if (coded) prove_coded_pictures(input.file,candidate,shown,callbacks);
    input.unchanged();
    candidate.unchanged();
    return decoded_pictures(decode);
}

Report many_result(const ManyInputs& input,const ManyMap& map,uint64_t decoded,bool preview,const std::string& output,
                   const PictureCheck& pictures,Verification verification,const LevelsFinding& levels={},const std::string& md5={},
                   const ArchiveVerification* archive=nullptr,const File* archive_output=nullptr) {
    auto data=object();
    str(data,"operation","multi-fix");
    str(data,"verification",verification_name(verification,input.master));
    num(data,"output_bytes",map.size);
    set(data,"edits",json_object_get(json_object_object_get(input.plan.get(),"edits")));
    if (preview) {
        set(data,"dry_run",json_object_new_boolean(true));
        str(data,"output",output);
    } else {
        str(data,"output_md5",md5);
        num(data,"decoded_frames",decoded);
        set(data,"media_verified",json_object_new_boolean(true));
        set(data,layout_check_name(input.master),json_object_new_boolean(true));
    }
    add_picture_check(data,pictures,preview);
    add_master_warning(data,input.master);
    add_levels(data,levels,!preview);
    if (archive) archive->receipt(data,*archive_output,input.linked);
    if (preview) preview_metadata(data,input.master);
    const auto& picture=input.master.tracks[Video];
    std::string notes=add_picture_timecode(data,input.master,input.pictures);
    if (input.master.mxf) {
        str(data,"advice",check_advice);
        notes+=std::string(check_advice)+"\n";
    } else if (!picture.picture.is_prores()) {
        describe_picture_support(data,picture);
        if (const auto note=picture_label_note(picture); !note.empty()) notes+=note+"\n";
        notes+=std::string(check_advice)+"\n";
    }
    bool replaces_picture=false;
    auto* edits=json_object_object_get(input.plan.get(),"edits");
    for (size_t i=0;i<json_object_array_length(edits);++i)
        replaces_picture|=std::string_view(json_object_get_string(json_object_object_get(
            json_object_array_get_idx(edits,i),"kind")))=="picture";
    if (const auto note=light_level_note(picture); replaces_picture && !note.empty()) {
        str(data,"content_light_note",note);
        notes+=note+"\n";
    }
    const bool sound_touches_parts=std::ranges::any_of(input.requested_sounds,[&](const SoundRequest& sound) {
        return input.master.mxf && sound.track<input.master.mxf->sounds.size() &&
               audio_touches_segmentation(input.master,sound.first,sound.end,input.master.mxf->sounds[sound.track].track.pcm.rate);
    });
    add_pse_setting(data,!input.pse.empty());
    const auto broadcast=broadcast_edit_notes(data,input.master,input.requested_pictures,!input.requested_sounds.empty(),sound_touches_parts);
    return {dump(data),preview ? warning_line(input.master)+
                                metadata_summary(json_object_object_get(data.get(),"master_metadata"))+input.summary+notes+broadcast+levels_summary(levels)+picture_check_summary(pictures)+"Output "+terminal_text(output)+"\nPreview only." :
                                (archive ? "Verified the archive copy by content. " : "")+
                                std::string("Verified the complete fix plan.\n")+"Output MD5 "+md5+"\n"+broadcast+levels_summary(levels)};
}

Report apply_many(Destination& destination,const ManyInputs& input,const std::string& output,
                  Verification verification,const Callbacks& callbacks) {
    check_decoder(input.master,verification);
    PictureCheck pictures(input.master,input.requested_pictures,callbacks);
    ManyMap map(input,callbacks);
    const bool preview=callbacks.request.flags&HOTSPLICE_DRY_RUN;
    const auto levels=compare_levels(input.master,input.pictures,callbacks);
    if (auto* binding=callbacks.binding) {
        auto snapshot=object();
        set(snapshot,"plan",json_object_get(input.plan.get()));
        str(snapshot,"output",absolute(output));
        str(snapshot,"verification",verification_name(verification,input.master));
        add_picture_check(snapshot,pictures,true);
        const auto directory=destination.directory_identity();
        num(snapshot,"directory_device",directory.device);
        num(snapshot,"directory_inode",directory.inode);
        num(snapshot,"directory_inode_high",directory.inode_high);
        auto text=dump(snapshot);
        if (preview) binding->snapshot=std::move(text);
        else if (text!=binding->snapshot)
            throw Failure(HOTSPLICE_INPUT_REJECTED,"The fix plan, inputs or destination changed since the preview.");
        else binding->matched=true;
    }
    if (preview) {
        destination.check_preview(map.size);
        input.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        return many_result(input,map,0,true,output,pictures,verification,levels);
    }
    if (const auto refusal=unaccepted_levels(levels,callbacks)) return *refusal;
    echo_master_warning(input.master,callbacks);
    const auto publication=publish_verified(destination,input.file,map.size,callbacks,
        [&](platform::Handle fd) { map.transfer(input,fd,nullptr,callbacks); },
        [&](const File& candidate) {
            const auto decoded=check_many(input,map,candidate,verification,callbacks);
            if (pictures.requested())
                pictures.compare(input.master,input.requested_pictures,Movie(candidate,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING),callbacks);
            return decoded;
        },
        [&] { input.unchanged(); });
    callbacks.phase(HOTSPLICE_COMPLETE);
    return many_result(input,map,publication.decoded,false,output,pictures,verification,levels,publication.md5);
}

std::unique_ptr<ManyInputs> load_many(const std::string& received,json_object* parsed,const Callbacks& callbacks,
                                     ArchiveVerification* archive=nullptr) {
    auto* master=field(parsed,"master",json_type_object);
    auto input=std::make_unique<ManyInputs>(source_path(master,archive),
        field(parsed,"edits",json_type_array),true,callbacks,has_field(parsed,"master_timecode_warning"),
        has_field(parsed,"master_metadata"),
        has_field(parsed,"pse_not_tested") && json_object_get_boolean(field(parsed,"pse_not_tested",json_type_boolean)),
        archive,archive ? master : nullptr);
    require_unedited(received,dump(input->plan));
    return input;
}

Report apply_to(Destination& destination,const Inputs& input,const std::string& output,Verification verification,
                Clock::time_point start,const Callbacks& callbacks,bool editor_echo=false) {
    const bool preview=callbacks.request.flags&HOTSPLICE_DRY_RUN;
    check_decoder(input.master,verification);
    const PictureEdit edit{&input.donor,input.range,input.requested};
    PictureCheck pictures(input.master,{&edit,1},callbacks);
    const auto levels=compare_levels(input.master,{&edit,1},callbacks);
    if (callbacks.binding) {
        auto selection=object();
        num(selection,"first",input.requested.first);
        num(selection,"end",input.requested.end);
        num(selection,"donor_first",input.requested.donor_first);
        num(selection,"donor_frames",input.donor.tracks[Video].visible_samples());
        add_pse_setting(selection,!input.pse.empty());
        add_picture_check(selection,pictures,true);
        add_picture_contract(selection,input.master.tracks[Video]);
        const auto master_digest=input.master_fd.identity(callbacks);
        const auto donor_digest=input.donor_fd.identity(callbacks);
        confirm_preview(callbacks,destination,input.master_fd,input.donor_fd,master_digest,donor_digest,
                        std::move(selection));
    }
    if (preview) {
        const auto range=input.requested;
        const auto bytes=output_size(input,Map(input));
        destination.check_preview(bytes);
        auto details=object();
        set(details,"dry_run",json_object_new_boolean(true));
        str(details,"output",output);
        str(details,"verification",verification_name(verification,input.master));
        add_picture_check(details,pictures,true);
        num(details,"first_frame",range.first);
        num(details,"end_frame_exclusive",range.end);
        num(details,"donor_first_frame",range.donor_first);
        num(details,"output_bytes",bytes);
        const auto& picture=input.master.tracks[Video];
        add_picture_contract(details,picture);
        input.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        auto summary="Would replace master frames "+std::to_string(range.first)+" through "+
                     std::to_string(range.end-1)+" from donor frame "+std::to_string(range.donor_first)+".";
        if (editor_echo) {
            std::string labels;
            preview_timecode(labels,details,input.master,range.first,range.end-1);
            summary=picture_selection(input);
            str(details,"resolved_edit",summary);
        } else preview_timecode(summary,details,input.master,range.first,range.end-1);
        if (input.master.mxf) {
            str(details,"advice",check_advice);
            summary+="\n  "+picture_profile(picture)+" in "+std::string(picture.wrapper)+". Preserve master identity.\n  ";
            if (const auto note=add_picture_timecode(details,input.master,{&edit,1}); !note.empty()) summary+=note+"  ";
            summary+=check_advice;
        } else if (picture.picture.is_dnx()) {
            describe_picture_support(details,picture);
            summary+="\n  "+picture_profile(picture)+", "+std::to_string(picture.picture.depth)+
                     "-bit QuickTime MOV, CID "+std::to_string(picture.picture.cid)+". Preserve master identity.";
            if (const auto note=picture_label_note(picture); !note.empty()) summary+="\n  "+note;
            summary+="\n  ";
            summary+=check_advice;
        } else if (picture.picture.is_cineform()) {
            describe_picture_support(details,picture);
            summary+="\n  "+cineform_layout(picture)+" QuickTime MOV. Preserve master identity. ";
            summary+=check_advice;
        }
        else if (picture.coded) {
            describe_picture_support(details,picture);
            summary+="\n  "+picture_profile(picture)+" in "+(picture.mp4 ? "MP4" : "MOV")+". Preserve master identity.\n  "+check_advice;
        }
        if (const auto note=light_level_note(picture); !note.empty()) {
            str(details,"content_light_note",note);
            summary+="\n  "+note;
        }
        add_pse_setting(details,!input.pse.empty());
        if (input.master.mxf && input.master.mxf->facts.broadcast.pse && *input.master.mxf->facts.broadcast.pse<=2)
            set(details,"pse_reset_available",json_object_new_boolean(true));
        if (const auto notes=broadcast_edit_notes(details,input.master,{&edit,1},false); !notes.empty()) summary+="\n"+notes;
        add_master_warning(details,input.master);
        preview_metadata(details,input.master);
        add_levels(details,levels,false);
        return {dump(details),warning_line(input.master)+levels_summary(levels)+picture_check_summary(pictures)+
            metadata_summary(json_object_object_get(details.get(),"master_metadata"))+summary+"\nOutput "+terminal_text(output)+"\nPreview only."};
    }
    if (const auto refusal=unaccepted_levels(levels,callbacks)) return *refusal;
    echo_master_warning(input.master,callbacks);
    if (editor_echo) callbacks.editor->echo(picture_selection(input));
    return write_verify_publish(destination,input,Map(input),levels,pictures,verification,start,callbacks);
}

}

namespace {
void describe_mxf(Json& result,std::ostringstream& summary,const mxf::Inventory& media,bool repairable) {
    str(result,"container","MXF");
    str(result,"operational_pattern",std::string(media.pattern));
    str(result,"operational_pattern_ul",mxf::hex(media.pattern_ul));
    num(result,"partitions",media.partitions);
    num(result,"run_in_bytes",media.run_in);
    num(result,"index_segments",media.index_segments);
    set(result,"random_index_pack",json_object_new_boolean(media.rip));
    set(result,"splice_supported",json_object_new_boolean(repairable));
    set(result,"picture_layout_checked",json_object_new_boolean(media.frames!=0));
    auto* containers=json_object_new_array();
    set(result,"essence_container_uls",containers);
    for (const auto& label:media.containers)
        require(json_object_array_add(containers,json_object_new_string(mxf::hex(label).c_str()))==0,"JSON allocation failed");
    auto* elements=json_object_new_array();
    set(result,"essence_elements",elements);
    summary<<"MXF "<<media.pattern<<", "<<media.partitions<<" partitions, "<<media.index_segments
           <<" index segments"<<(media.rip ? ", RIP present" : ", RIP absent")<<".\n";
    for (const auto& element:media.elements) {
        auto entry=object();
        const auto key=mxf::hex(element.key);
        str(entry,"key",key);
        num(entry,"klv_count",element.count);
        require(json_object_array_add(elements,entry.release())==0,"JSON allocation failed");
        if (!repairable) summary<<"Essence element "<<key<<", "<<element.count<<" KLVs.\n";
    }
    describe_broadcast(result,summary,media.broadcast);
    if (!media.frames) {
        str(result,"picture_layout_refusal",media.refusal);
        summary<<media.refusal<<'\n';
        return;
    }
    num(result,"unrecognized_metadata_sets",media.unrecognized_metadata_sets);
    if (media.picture_transfer_characteristic)
        num(result,"picture_transfer_characteristic",media.picture_transfer_characteristic);
    str(result,"wrapping",media.clip_wrapped ? "clip" : "frame");
    str(result,"picture_coding_ul",mxf::hex(media.coding_ul));
    str(result,"declared_profile",std::string(media.profile));
    num(result,"width",media.width);
    num(result,"height",media.height);
    num(result,"depth",media.depth);
    if (media.cid) num(result,"cid",media.cid);
    num(result,"frames",media.frames);
    num(result,"edit_rate_numerator",media.rate);
    num(result,"edit_rate_denominator",media.rate_den);
    num(result,"picture_track_id",media.picture_track_id);
    num(result,"picture_track_number",media.picture_track_number);
    num(result,"body_sid",media.body_sid);
    num(result,"index_sid",media.index_sid);
    str(result,"index_mode",media.constant_index ? "constant" : "variable");
    num(result,"sound_tracks",media.sounds);
    num(result,"retained_data_tracks",media.retained);
    if (media.timecode_base) {
        num(result,"timecode_start_frame",media.timecode_start);
        num(result,"timecode_base",media.timecode_base);
        set(result,"drop_frame",json_object_new_boolean(media.drop_frame));
    }
    if (media.unrecognized_metadata_sets)
        summary<<media.unrecognized_metadata_sets<<" metadata sets are unknown to Hot/Splice and are kept unchanged.\n";
    if (repairable) return;
    summary<<media.profile<<", "<<media.width<<" x "<<media.height<<", "<<media.depth<<"-bit, "
           <<media.frames<<" picture edit units at "<<media.rate<<'/'<<media.rate_den
           <<", "<<(media.constant_index ? "constant" : "variable")<<" index.\n";
    if (media.timecode_base)
        summary<<"Timecode starts at frame "<<media.timecode_start<<", base "<<media.timecode_base
               <<(media.drop_frame ? ", drop frame" : ", non-drop frame")<<".\n";
    if (media.timecode_problem) {
        str(result,"master_timecode_warning",media.timecode_problem);
        summary<<"Warning: "<<media.timecode_problem<<'\n';
    }
}

void set_frames(Json& result,const char* key,const std::vector<uint64_t>& frames) {
    auto* list=json_object_new_array();
    set(result,key,list);
    for (const auto frame:frames) require(json_object_array_add(list,json_object_new_int64(int64_t(frame)))==0,"JSON allocation failed");
}

void describe_cuts(Json& result,std::ostringstream& summary,const Track& video) {
    const auto cuts=run_ends(video);
    auto ends=run_starts(video);
    const bool open=ends!=cuts;
    if (cuts_anywhere(video)) {
        set(result,"every_frame_is_a_cut_point",json_object_new_boolean(true));
        summary<<"Every picture stands alone, so you can replace any frame.\n";
        return;
    }
    set_frames(result,"cut_points",cuts);
    uint64_t longest=0;
    for (size_t i=0;i<cuts.size();++i) longest=std::max(longest,(i+1<cuts.size() ? cuts[i+1] : video.visible_samples())-cuts[i]);
    num(result,"longest_group_frames",longest);
    summary<<"Pictures depend on their neighbors, so a fix has to start and end at proven cut points. This movie has "<<cuts.size()
           <<(cuts.size()==1 ? " group" : " groups")<<" of up to "<<longest<<" frames.\n";
    if (!open) return;
    std::erase(ends,uint64_t{0});
    ends.push_back(video.visible_samples());
    set_frames(result,"range_end_points",ends);
    if (video.picture.codec==PictureCodec::H265) {
        summary<<"Some H.265 groups have different start and end points. Use the listed end points when choosing where the master resumes.\n";
        return;
    }
    summary<<"Some groups also need the one before them (open GOPs). A fix can start at any group, but the frames after it have to "
             "start with a closed one"<<(ends.size()==1 ? ". This movie has none, so a fix has to run to the end.\n" : ".\n");
}

bool hdr_transfer(uint16_t transfer) { return transfer==16 || transfer==18; }

Report inspect_movie(const std::string& path,const Movie& movie,bool include_identity,const Callbacks& callbacks) {
    auto result=include_identity ? describe(path,movie,callbacks) : object();
    add_master_warning(result,movie);
    preview_metadata(result,movie);
    const auto& video=movie.tracks[Video];
    const auto& timecode=movie.tracks[Timecode];
    const auto divisor=std::gcd(video.scale,video.delta);
    const auto numerator=video.scale/divisor,denominator=video.delta/divisor;
    const auto format=picture_profile(video);
    const auto scan=scan_name(video);
    num(result,"frames",video.visible_samples());
    set(result,"picture",render_settings(video).release());
    const bool advise=!movie.mxf && !video.picture.is_prores();
    if (advise) describe_picture_support(result,video);
    const auto clock=has_start_timecode(movie);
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
        captions|=track.codec=="anc" || track.codec=="vbi" || track.codec=="c608" || track.codec=="c708" || track.codec=="text" || track.codec=="tx3g";
    }
    const auto hdr=(movie.mxf && hdr_transfer(movie.mxf->facts.picture_transfer_characteristic)) ||
        hdr_transfer(video.prores_format[2]) ||
        std::any_of(video.video_extensions.begin(),video.video_extensions.end(),[](const Atom& atom) {
            return atom.type=="mdcv" || atom.type=="clli" ||
                   (atom.type=="colr" && is_numeric_color(atom.data) && hdr_transfer(uint16_t(atom.data[6]<<8 | atom.data[7])));
        });
    set(result,"has_captions_or_subtitles",json_object_new_boolean(captions));
    set(result,"has_hdr_signaling",json_object_new_boolean(hdr));
    if (include_identity && video.picture.is_prores()) {
        auto* flags=json_object_new_array();
        set(result,"prores_frame_header_high_nibbles",flags);
        for (unsigned value=0;value<16;++value)
            if (video.prores_flag_nibbles&(1u<<value))
                require(json_object_array_add(flags,json_object_new_int(value))==0,"JSON allocation failed");
    }
    std::ostringstream summary;
    summary<<format<<" in "<<(movie.mxf ? video.wrapper : video.mp4 ? "MP4" : "MOV")<<'\n';
    if (movie.mxf) {
        auto layout=object();
        describe_mxf(layout,summary,movie.mxf->facts,true);
        if (movie.mxf->scan_label_differs) {
            const std::string note="The MXF labels the pictures as full frames. The pictures are marked interlaced. The new file keeps both labels.";
            str(result,"scan_label_note",note);
            summary<<note<<'\n';
        }
        if (const auto count=movie.mxf->linked.size()) {
            num(layout,"linked_sound_files",count);
            summary<<"The sound is in "<<count<<" separate file"<<(count==1 ? "" : "s")<<". Keep them with this picture file.\n";
        }
        if (movie.mxf->source_clock) summary<<"The timecode comes from the source tape reference.\n";
        auto* reasons=json_object_new_array();
        set(layout,"retained_sound",reasons);
        unsigned number=0;
        for (const auto& sound:movie.mxf->sounds) {
            ++number;
            if (sound.retained_because.empty()) continue;
            auto entry=object();
            num(entry,"audio_track",number);
            str(entry,"reason",sound.retained_because);
            require(json_object_array_add(reasons,entry.release())==0,"JSON allocation failed");
        }
        set(result,"mxf",layout.release());
        str(result,"advice",check_advice);
        summary<<check_advice<<'\n';
    }
    if (advise) summary<<check_advice<<'\n';
    if (const auto note=picture_label_note(video); !note.empty()) summary<<note<<'\n';
    summary<<video.width<<" × "<<video.height<<" pixels, ";
    if (denominator==1) summary<<numerator;
    else summary<<std::fixed<<std::setprecision(3)<<double(numerator)/denominator;
    const auto frames=video.visible_samples();
    summary<<" fps, "<<scan<<'\n'<<frames<<(frames==1 ? " picture frame\n" : " picture frames\n");
    if (video.coded) describe_cuts(result,summary,video);
    if (clock) summary<<"Picture timecode starts at "<<start<<'\n';
    else summary<<"Use a zero-based frame to place a patch.\n";
    summary<<warning_line(movie)<<add_color_warnings(result,movie)<<metadata_summary(json_object_object_get(result.get(),"master_metadata"));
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
    if (captions) summary<<(movie.mxf ? "Ancillary data track present. It may carry captions.\n" : "Caption or subtitle track present.\n");
    if (hdr) summary<<"HDR signaling is present. Use a donor with matching color settings.\n";
    movie.file.unchanged();
    callbacks.phase(HOTSPLICE_COMPLETE);
    return {dump(result),summary.str()};
}
}

Report inspect(const std::string& path,bool include_identity,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    auto p=absolute(path);
    File file(p);
    if (mxf::detects(file)) {
        std::optional<Movie> movie;
        std::string unsupported;
#ifdef HOTSPLICE_MXF_WRITE
        try {
            movie.emplace(file,callbacks,MovieUse::Inspect);
        } catch (const mxf::Unsupported& error) { unsupported=error.what(); }
#endif
        if (movie) {
            if (callbacks.editor && callbacks.editor->expects_picture()) expect_picture(*movie,*callbacks.editor);
            return inspect_movie(p,*movie,include_identity,callbacks);
        }
        const auto media=[&] {
            try {
                return mxf::read(file,callbacks);
            } catch (const Failure&) {
                throw;
            } catch (const std::system_error&) {
                throw;
            } catch (const std::runtime_error&) { // a codec that isn't supported says more than its layout
                if (unsupported.empty()) throw;
                throw mxf::Unsupported(unsupported);
            }
        }();
        auto result=object();
        std::ostringstream summary;
        describe_mxf(result,summary,media,false);
        if (media.frames) {
            const bool hdr=hdr_transfer(media.picture_transfer_characteristic);
            set(result,"has_hdr_signaling",json_object_new_boolean(hdr));
            if (hdr) summary<<"HDR signaling is present. Use a donor with matching color settings.\n";
        }
        if (include_identity) str(result,"sha256",file.identity(callbacks));
        file.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),summary.str()+(mxf_enabled ? "MXF picture repair is unavailable.\n" : "MXF is read-only.\n")};
    }
    if (is_wave(file)) {
        if (callbacks.editor && callbacks.editor->expects_picture())
            editor_error("Picture settings require a movie with a picture track.");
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
                summary<<"Channel "<<channel+1<<" ("<<terminal_text(wave.channel_names[channel])<<")\n";
        file.unchanged();
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),summary.str()};
    }
    Movie movie(file,callbacks,MovieUse::Inspect);
    if (callbacks.editor && callbacks.editor->expects_picture()) {
        if (!movie.tracks[Video].id) editor_error("Picture settings require a movie with a picture track.");
        expect_picture(movie,*callbacks.editor);
    }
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
    return inspect_movie(p,movie,include_identity,callbacks);
}

Report export_command(const std::string& path,const Callbacks& callbacks) {
    const File file(absolute(path));
    const Movie movie(file,callbacks);
    const auto& video=movie.tracks[Video];
    constexpr std::array<std::string_view,4> profiles{"apco","apcs","apcn","apch"};
    const auto profile=std::ranges::find(profiles,video.codec);
    const auto tag=std::ranges::find(video.video_extensions,"colr",&Atom::type);
    const Bytes rec709{'n','c','l','c',0,1,0,1,0,1};
    require(!movie.mxf && !video.mp4 && video.picture.is_prores() && profile!=profiles.end() &&
            video.picture.scan==PictureScan::Progressive && !video.alpha_mode &&
            video.prores_format[1]==1 && video.prores_format[2]==1 && video.prores_format[3]==1 &&
            tag!=video.video_extensions.end() && tag->data==rec709 &&
            std::ranges::all_of(video.video_extensions,[](const Atom& atom) {
                return atom.type=="colr" || atom.type=="fiel" || (atom.type=="pasp" && u32(atom.data,0)==u32(atom.data,4));
            }),
            "An FFmpeg command is available for progressive Rec. 709 ProRes 422 MOV masters with square pixels. "
            "Use describe to see this master's settings and match them in your editor.");
    const auto divisor=std::gcd(video.scale,video.delta);
    const auto rate=std::to_string(video.scale/divisor)+"/"+std::to_string(video.delta/divisor);
    const auto size=std::to_string(video.width)+":"+std::to_string(video.height);
    const auto command="ffmpeg -n -i source.mov -map 0:v:0 -an -map_metadata -1 -map_chapters -1 -write_tmcd 0 "
        "-c:v prores_ks -profile:v "+std::to_string(profile-profiles.begin())+" -pix_fmt yuv422p10le "
        "-vf scale="+size+",setsar=1,setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709 "
        "-r "+rate+" -color_range tv -color_primaries bt709 -color_trc bt709 "
        "-colorspace bt709 -movflags +write_colr hotsplice-fix.mov";
    auto result=object();
    str(result,"command",command);
    set(result,"render_settings",render_settings(video).release());
    file.unchanged();
    return {dump(result),command+"\n"};
}

Report check_donor(const std::string& master_path,const std::string& donor_path,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    auto result=object();
    const char* input_role="master";
    std::string warnings;
    auto refuse=[&](std::string_view code,const std::string& detail,int status,std::string summary) {
        set(result,"compatible",json_object_new_boolean(false));
        str(result,"reason_code",std::string(code));
        str(result,"reason",detail);
        return Report{dump(result),warnings+summary,status,detail};
    };
    try {
        File master_file(absolute(master_path));
        Movie master(master_file,callbacks);
        const auto& picture=master.tracks[Video];
        warnings=add_color_warnings(result,master,"Master ");
        set(result,"render_settings",render_settings(picture).release());
        num(result,"master_frames",picture.visible_samples());
        input_role="donor";
        File donor_file(absolute(donor_path));
        if (aliases(master_file,donor_file))
            return refuse("same_input","The master and donor refer to the same file.",HOTSPLICE_INPUT_REJECTED,
                          "Choose a separate movie for the replacement.");
        Movie donor(donor_file,callbacks);
        warnings+=add_color_warnings(result,donor,"Donor ");
        const auto donor_frames=donor.tracks[Video].visible_samples();
        num(result,"donor_frames",donor_frames);
        check_fix_matches(master,donor);
        if (donor_frames>picture.visible_samples())
            return refuse("donor_exceeds_master","The replacement is longer than the master.",HOTSPLICE_INPUT_REJECTED,
                          "The replacement is longer than the master. Export only the pictures you want to replace.");
        uint64_t earliest=0,latest=picture.visible_samples()-donor_frames;
        const auto places=latest+1;
        auto place=" The patch fits from frame 0 through frame "+std::to_string(latest)+".";
        if (picture.coded) {
            std::vector<uint64_t> starts;
            std::string reason;
            for (const auto start:run_ends(picture)) {
                callbacks.check();
                if (start>latest) break;
                try {
                    const auto edit=check_cuts(master,donor,{start,start+donor_frames,0});
                    check_whole_runs(master,{&edit,1});
                    check_layout(master,{&edit,1});
                    starts.push_back(start);
                } catch (const std::runtime_error& error) { reason=error.what(); }
            }
            if (starts.empty())
                return refuse("no_matching_cut_points",reason,HOTSPLICE_INPUT_REJECTED,(cuts_anywhere(picture) ? "The settings match, but this fix can't go into this master. " :
                                                                                      "The settings match, but the whole fix doesn't fit between two cut points. ")+reason);
            earliest=starts.front();
            latest=starts.back();
            place=" The whole fix fits at "+std::to_string(starts.size())+(starts.size()==1 ? " place, " : " places, the first at ")+
                  picture_point(master,earliest)+(starts.size()==1 ? "." : " and the last at "+picture_point(master,latest)+".");
            if (cuts_anywhere(picture) && starts.size()==places) set(result,"every_frame_is_a_cut_point",json_object_new_boolean(true));
            else set_frames(result,"usable_start_frames",starts);
        }
        master_file.unchanged();
        donor_file.unchanged();
        set(result,"compatible",json_object_new_boolean(true));
        num(result,"earliest_start_frame",earliest);
        num(result,"latest_start_frame",latest);
        num(result,"earliest_end_frame",earliest+donor_frames);
        num(result,"latest_end_frame",latest+donor_frames);
        const auto note=light_level_note(picture);
        if (!note.empty()) str(result,"content_light_note",note);
        callbacks.phase(HOTSPLICE_COMPLETE);
        return {dump(result),warnings+"The picture settings match."+place+(note.empty() ? "" : "\n"+note)};
    } catch (const Failure&) {
        throw;
    } catch (const CompatibilityFailure& error) {
        return refuse(error.code,error.what(),HOTSPLICE_INPUT_REJECTED,error.what());
    } catch (const platform::FileInUse& error) {
        return refuse(std::string(input_role)+"_unavailable",error.what(),HOTSPLICE_IO_ERROR,error.what());
    } catch (const std::system_error& error) {
        return refuse(std::string(input_role)+"_unavailable",error.what(),HOTSPLICE_IO_ERROR,
                      "Couldn't open the "+std::string(input_role)+". Check the file path and permissions.");
    } catch (const std::runtime_error& error) {
        const std::string_view detail=error.what();
        return refuse(std::string(input_role)+"_rejected",error.what(),HOTSPLICE_INPUT_REJECTED,
                      detail.starts_with("DNx") || detail.starts_with("Unsupported DNx") ||
                      detail.find("CineForm")!=detail.npos || detail.find("MXF")!=detail.npos ? error.what() :
                      "Couldn't read the "+std::string(input_role)+" as a compatible movie. Reason: "+terminal_text(error.what())+
                      (detail.ends_with('.') ? "" : "."));
    }
}

Report resolve_timecode(const std::string& path,Position position,int64_t slate_offset,
                        const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    File file(absolute(path));
    Movie movie(file,callbacks);
    uint64_t frame;
    if (position.editor.empty()) frame=frame_at_timecode(movie,*position.timecode,slate_offset);
    else {
        const auto base=picture_position(movie,position);
        if (movie.timecode_problem) throw std::runtime_error(movie.timecode_problem);
        if (!clock_covers(movie,base))
            editor_error("The linked picture timecode does not cover this position.");
        const auto adjusted=int64_t(base)+slate_offset;
        if (adjusted<0 || !clock_covers(movie,uint64_t(adjusted)))
            editor_error("The slate offset moves this position outside the linked timecode.");
        frame=uint64_t(adjusted);
    }
    const auto label=label_for(movie.timecode+frame,movie.tracks[Timecode]);
    auto result=object();
    num(result,"frame",frame);
    str(result,"timecode",label);
    set(result,"slate_offset_frames",json_object_new_int64(slate_offset));
    file.unchanged();
    callbacks.phase(HOTSPLICE_COMPLETE);
    return {dump(result),"Frame "+std::to_string(frame)+" at "+label+"."};
}
// Keep findings outside the canonical plan so a check option can't change its identity.
Report plan_result(const Json& plan,const LevelsFinding& levels,const Callbacks& callbacks) {
    if (callbacks.editor && callbacks.editor->plan_findings) {
        auto findings=object();
        add_levels(findings,levels,false);
        callbacks.editor->plan_findings(dump(findings));
    }
    return {dump(plan),levels_coverage(levels),HOTSPLICE_OK,levels.warning};
}
Report plan(const std::string& m,const std::string& d,uint64_t first,uint64_t end,uint64_t donor_first,
            const Callbacks& callbacks) {
    const bool marked=callbacks.editor && !callbacks.editor->range.in.empty();
    const auto input=marked ? Inputs(m,d,std::nullopt,&callbacks.editor->range,callbacks) :
                              Inputs(m,d,Range{first,end,donor_first},callbacks,callbacks.request.flags&HOTSPLICE_PSE_NOT_TESTED);
    const auto data=serialize(input,callbacks);
    echo_master_warning(input.master,callbacks);
    preview_plan_metadata(data,callbacks);
    if (!input.pse.empty() && callbacks.editor && callbacks.editor->advisory)
        callbacks.editor->advisory("The plan marks the output PSE result Not tested. Run PSE on the repaired programme.");
    if (marked) callbacks.editor->echo(picture_selection(input));
    const PictureEdit edit{&input.donor,input.range,input.requested};
    return plan_result(data,compare_levels(input.master,{&edit,1},callbacks),callbacks);
}
Report plan_many(const std::string& master,const std::string& fixes,bool fixes_are_text,
                 const char* output,Verification verification,const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    std::optional<File> recipe;
    if (!fixes_are_text) recipe.emplace(fixes);
    const auto text=recipe ? read_recipe(*recipe) : fixes;
    auto list=parse_json(text,json_type_array);
    ManyInputs input(master,list.get(),false,callbacks,true,true,callbacks.request.flags&HOTSPLICE_PSE_NOT_TESTED);
    if (recipe) recipe->unchanged();
    if (output) {
        Destination destination{std::string(output)};
        return apply_many(destination,input,output,verification,callbacks);
    }
    const auto levels=compare_levels(input.master,input.pictures,callbacks);
    callbacks.phase(HOTSPLICE_COMPLETE);
    echo_master_warning(input.master,callbacks);
    preview_plan_metadata(input.plan,callbacks);
    if (!input.pse.empty() && callbacks.editor && callbacks.editor->advisory)
        callbacks.editor->advisory("The plan marks the output PSE result Not tested. Run PSE on the repaired programme.");
    return plan_result(input.plan,levels,callbacks);
}

Report apply(const std::string& path,const std::string& output,Verification verification,
             const Callbacks& callbacks,bool plan_is_text) {
    const auto start=Clock::now();
    callbacks.phase(HOTSPLICE_PREPARING);
    Destination destination(output);
    std::optional<File> recipe;
    if (!plan_is_text) recipe.emplace(path);
    auto text=recipe ? read_recipe(*recipe) : path;
    trim_plan(text);
    auto parsed=parse_json(text,json_type_object);
    if (get_num(parsed.get(),"version")==4) {
        auto input=load_many(text,parsed.get(),callbacks);
        if (recipe) recipe->unchanged();
        return apply_many(destination,*input,output,verification,callbacks);
    }
    auto input=load_plan_text(text,parsed.get(),callbacks);
    if (recipe) recipe->unchanged();
    return apply_to(destination,*input,output,verification,start,callbacks);
}
Report splice(const std::string& master,const std::string& donor,std::optional<Position> position,
              const std::string& output,Verification verification,const Callbacks& callbacks) {
    const auto start=Clock::now();
    callbacks.phase(HOTSPLICE_PREPARING);
    Destination destination(output);
    const auto* editor=callbacks.editor;
    const Inputs input(master,donor,position,editor ? &editor->range : nullptr,callbacks);
    return apply_to(destination,input,output,verification,start,callbacks,
        editor && (editor->alias || editor->picture_track || !editor->range.in.empty() || (position && !position->editor.empty())));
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
    const auto master=read_master(master_file,callbacks,MovieUse::AudioMaster);
    const bool opaque_picture=master.mxf && master.mxf->opaque_picture;
    if (opaque_picture && verification==Verification::FullDecode)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Full decode is unavailable for this picture codec. Omit --full-decode to check byte identity.");
    if (master.tracks[Video].coded) h26x::check_kept(master.tracks[Video],{});
    check_decoder(master,verification);
    check_sound_repair(master);
    AudioSelection selection;
    selection.length=request.end;
    selection.donor_start=request.patch_first;
    if (request.flags&HOTSPLICE_AUDIO_FADE) selection.fade=request.audio_fade_samples;
    if (request.input) selection.routes=request.input;
    selection.editor_routes=callbacks.editor!=nullptr;
    if (request.flags&HOTSPLICE_AUDIO_SAMPLE_START) selection.start_sample=request.first;
    if (request.position && std::string_view(request.position)=="bext") selection.start_at_bext=true;
    if (position)
        selection.start_picture=picture_position(master,*position);
    if (selection.start_picture)
        require(*selection.start_picture<master.tracks[Video].visible_samples(),"Choose a picture position within the master.");
    AudioSplice edit(master,donor_file,selection,callbacks);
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
    const bool show_editor_selection=callbacks.editor &&
        (callbacks.editor->alias || (position && !position->editor.empty()) ||
         selection.routes.find_first_not_of("0123456789.,=-")!=selection.routes.npos);
    const auto picture_range=[&](const AudioEdit& track) {
        const auto& video=master.tracks[Video];
        const auto rate=edit.master_tracks[track.master_track]->pcm.rate;
        const auto frame_for=[&](uint64_t sample) {
            return audio_sample_frame(sample,video.delta,video.scale,rate);
        };
        return std::pair{frame_for(track.start),frame_for(track.end-1)};
    };
    if (!preview && show_editor_selection) {
        std::string resolved;
        for (const auto& track:edit.edits) {
            const auto [first,last]=picture_range(track);
            if (!resolved.empty()) resolved+='\n';
            resolved+="Master audio track "+std::to_string(track.master_track+1)+", samples "+
                std::to_string(track.start)+" through "+std::to_string(track.end-1)+
                ", inclusive. Donor samples "+std::to_string(track.donor_start)+" through "+
                std::to_string(track.donor_start+(track.end-track.start)-1)+
                ", inclusive. Picture "+picture_point(master,first)+" through "+picture_point(master,last)+".";
            for (const auto& route:track.routes)
                resolved+="\n  Master channel "+std::to_string(route.master_channel+1)+" from donor track "+
                    std::to_string(route.donor_track+1)+" channel "+std::to_string(route.donor_channel+1)+".";
        }
        callbacks.editor->echo(resolved);
    }
    if (!preview) echo_master_warning(master,callbacks);
    const auto result=preview ? Publication{} : publish_verified(destination,master_file,master_file.size(),callbacks,
        [&](platform::Handle fd) {
            edit.write([&](const Bytes& bytes,size_t count) { write_all(fd,bytes,count); },callbacks);
        },
        [&](const File& candidate) {
#ifdef HOTSPLICE_MXF_WRITE
            if (!master.mxf || !master.mxf->d10)
#endif
                edit.verify(candidate,selection,callbacks);
            std::vector<SoundRequest> sounds;
            add_requests(sounds,edit,selection);
#ifdef HOTSPLICE_MXF_WRITE
            if (master.mxf) {
                const DecodeWindow decode{0,full_decode ? master.tracks[Video].samples : 0};
                check_mxf(master,Movie(candidate,callbacks,MovieUse::AudioMaster,HOTSPLICE_VERIFYING),{},sounds,{&decode,1},callbacks);
                if (selection.fade) metrics=edit.measure_fades(&candidate,callbacks);
                return decode.end;
            }
#endif
            verify_mov_identity(master_file,candidate,callbacks);
            prove_output(master_file,candidate,false,sounds,callbacks);
            if (master.tracks[Video].coded) prove_coded_pictures(master_file,candidate,{},callbacks);
            independent_verify_picture(master,Movie(candidate,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING),full_decode,callbacks);
            if (selection.fade) metrics=edit.measure_fades(&candidate,callbacks);
            return uint64_t(full_decode ? master.tracks[Video].samples : 0);
        },
        [&] { master_file.unchanged(); donor_file.unchanged(); });
    auto receipt=object();
    if (preview) {
        set(receipt,"dry_run",json_object_new_boolean(true));
        str(receipt,"output",request.output);
        if (!opaque_picture) str(receipt,"verification",verification_name(verification,master));
        preview_metadata(receipt,master);
    }
    str(receipt,"operation","audio");
    constexpr auto picture_note="Picture copied unchanged, not checked.";
    if (opaque_picture) {
        str(receipt,"verification","retained-bytes");
        str(receipt,"picture_note",picture_note);
    }
    add_master_warning(receipt,master);
    const auto& codec=master.tracks[Video].picture;
    const bool advise=!master.mxf && (codec.is_dnx() || codec.is_cineform());
    if (advise) describe_picture_support(receipt,master.tracks[Video]);
    if (master.mxf) {
        str(receipt,"container",std::string(master.tracks[Video].wrapper));
        str(receipt,"advice",check_advice);
    }
    str(receipt,"cut",selection.fade ? "linear-fade" : "hard");
    if (selection.fade) {
        set(receipt,"processed_audio",json_object_new_boolean(true));
        str(receipt,"fade_algorithm","linear-integer-nearest-even-v1");
        str(receipt,"fade_caution","Overlapping sounds can cancel each other during a fade. Listen to both joins.");
        str(receipt,"meter","libebur128 1.2.6");
        str(receipt,"meter_scope","selected presented PCM track, per-track advisory");
    }
    if (position && position->timecode) str(receipt,"start_timecode",request.position);
    if (position && !position->editor.empty()) {
        num(receipt,"start_picture_frame",*selection.start_picture);
        if (clock_covers(master,*selection.start_picture))
            str(receipt,"start_timecode",label_for(master.timecode+*selection.start_picture,master.tracks[Timecode]));
    }
    if (!preview) {
        str(receipt,"master_sha256",master_digest);
        str(receipt,"donor_sha256",donor_digest);
    }
    if (edit.wave && edit.wave->time_reference) num(receipt,"donor_bext_time_reference",*edit.wave->time_reference);
    if (!preview) {
        str(receipt,"output_md5",result.md5);
        num(receipt,"decoded_frames",result.decoded);
        set(receipt,layout_check_name(master),json_object_new_boolean(true));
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
        const auto [first,last]=picture_range(track);
        if (preview && show_editor_selection)
            summary+="\n  Picture "+picture_point(master,first)+" through "+picture_point(master,last)+".";
        std::string timecode_summary;
        preview_timecode(timecode_summary,fields,master,first,last);
        if (!preview || !show_editor_selection) summary+=timecode_summary;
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
    const bool sound_touches_parts=std::ranges::any_of(edit.edits,[&](const AudioEdit& track) {
        return audio_touches_segmentation(master,track.start,track.end,edit.master_tracks[track.master_track]->pcm.rate);
    });
    const auto broadcast=broadcast_edit_notes(receipt,master,{},true,sound_touches_parts);
    str(receipt,"credit","Made with Hot/Splice");
    if (preview) { master_file.unchanged(); donor_file.unchanged(); }
    callbacks.phase(HOTSPLICE_COMPLETE);
    if (preview) {
        if (selection.fade) summary+="\nOverlapping sounds can cancel each other during a fade. Listen to both joins.";
        if (advise) summary+="\n"+std::string(check_advice);
        if (master.mxf) summary+="\n"+std::string(check_advice);
        if (opaque_picture) summary+="\n"+std::string(picture_note);
        return {dump(receipt),warning_line(master)+
            metadata_summary(json_object_object_get(receipt.get(),"master_metadata"))+summary+"\n"+broadcast+"Output "+terminal_text(request.output)+"\nPreview only."};
    }
    return {dump(receipt),std::string(selection.fade ? "Wrote and verified the new master with the requested audio fades. Use --json for the processed ranges.\n" :
                                         "Wrote and verified the new master with an exact audio patch.\n")+
                          (opaque_picture ? std::string(picture_note)+"\n" : std::string{})+
                          "Output MD5 "+result.md5+"\n"+broadcast};
}

Report verify(const std::string& path,const std::string& output,Verification verification,
              const Callbacks& callbacks) {
    callbacks.phase(HOTSPLICE_PREPARING);
    File recipe(path);
    auto text=read_recipe(recipe);
    std::optional<ArchiveVerification> archive;
    if (callbacks.request.flags&HOTSPLICE_ARCHIVE_VERIFY) archive.emplace(recipe,callbacks);
    auto* archived=archive ? &*archive : nullptr;
    trim_plan(text);
    auto parsed=parse_json(text,json_type_object);
    if (get_num(parsed.get(),"version")==4) {
        auto input=load_many(text,parsed.get(),callbacks,archived);
        if (archive) archive->check_map();
        recipe.unchanged();
        check_decoder(input->master,verification);
        PictureCheck pictures(input->master,input->requested_pictures,callbacks);
        File file(output);
        callbacks.phase(HOTSPLICE_VERIFYING);
        ManyMap map(*input,callbacks);
        const auto decoded=verification_gate([&] {
            if (archive) archive->check_output(file,callbacks);
            const auto frames=check_many(*input,map,file,verification,callbacks);
            if (pictures.requested())
                pictures.compare(input->master,input->requested_pictures,Movie(file,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING),callbacks);
            if (!archive) check_attributes(input->file,file,false);
            file.unchanged();
            return frames;
        });
        const auto md5=output_md5(file,callbacks);
        callbacks.phase(HOTSPLICE_COMPLETE);
        return many_result(*input,map,decoded,false,output,pictures,verification,{},md5,archived,&file);
    }
    auto input=load_plan_text(text,parsed.get(),callbacks,archived);
    if (archive) archive->check_map();
    recipe.unchanged();
    check_decoder(input->master,verification);
    const PictureEdit edit{&input->donor,input->range,input->requested};
    PictureCheck pictures(input->master,{&edit,1},callbacks);
    File file(output);
    callbacks.phase(HOTSPLICE_VERIFYING);
    std::string mismatch;
    auto decoded=verification_gate([&] {
        if (archive) archive->check_output(file,callbacks);
        Movie movie(file,callbacks,MovieUse::Picture,HOTSPLICE_VERIFYING);
        const auto frames=check(*input,movie,Map(*input),verification,callbacks);
        pictures.compare(input->master,{&edit,1},movie,callbacks);
        try {
            if (!archive) check_attributes(input->master_fd,file,false);
        } catch (const AttributeMismatch& error) {
            mismatch=error.what();
        }
        input->unchanged();
        file.unchanged();
        return frames;
    });
    auto data=object();
    str(data,"verification",verification_name(verification,input->master));
    num(data,"decoded_frames",decoded);
    add_picture_check(data,pictures,false);
    add_picture_timecode(data,input->master,{&edit,1});
    add_picture_contract(data,input->master.tracks[Video]);
    set(data,"media_verified",json_object_new_boolean(true));
    set(data,layout_check_name(input->master),json_object_new_boolean(true));
    set(data,"extended_attributes_verified",json_object_new_boolean(mismatch.empty()));
    set(data,"native_file_flags_verified",json_object_new_boolean(false));
    add_pse_setting(data,!input->pse.empty());
    const auto broadcast=broadcast_edit_notes(data,input->master,{&edit,1},false);
    if (mismatch.empty()) str(data,"output_md5",output_md5(file,callbacks));
    if (archive) archive->receipt(data,file,input->linked);
    callbacks.phase(HOTSPLICE_COMPLETE);
    if (!mismatch.empty()) {
        str(data,"file_attribute_difference",mismatch);
        return {dump(data),"The media matched. A file attribute differs from the master. Use --json for details.",
                HOTSPLICE_VERIFICATION_FAILED,std::move(mismatch)};
    }
    auto result=report(data);
    if (archive) result.summary="Verified the archive copy by content. "+result.summary;
    if (!broadcast.empty()) result.summary+="\n"+broadcast;
    return result;
}
}
