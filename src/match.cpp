// SPDX-License-Identifier: GPL-3.0-only
#include "internal.hpp"
#include "engine.hpp"
#include "codecs/h26x.hpp"
#include "codecs/vc3.hpp"
#include <numeric>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace patch {
std::string container_name(const Track& video) {
    return !video.wrapper.empty() ? std::string(video.wrapper) : video.mp4 ? "MP4" : "QuickTime MOV";
}

std::string picture_profile(const Track& video) {
    if (video.coded) return std::string(video.coded->syntax.name);
    if (video.picture.is_dnx()) return std::string(vc3::profile(video.picture));
    if (video.picture.is_cineform()) return "CineForm";
    const std::pair<std::string_view,std::string_view> profiles[]{
        {"apco","ProRes 422 Proxy"},{"apcs","ProRes 422 LT"},{"apcn","ProRes 422"},
        {"apch","ProRes 422 HQ"},{"ap4h","ProRes 4444"},{"ap4x","ProRes 4444 XQ"}};
    const auto profile=std::find_if(std::begin(profiles),std::end(profiles),[&](const auto& type) {
        return type.first==video.codec;
    });
    return profile==std::end(profiles) ? "ProRes" : std::string(profile->second);
}

namespace {
// One export setting, as a person would name it. The step says how to get this value.
struct Setting {
    std::string id,value,step;
};
using Settings=std::vector<Setting>;

std::string size(uint32_t width,uint32_t height) {
    return std::to_string(width)+"x"+std::to_string(height);
}

std::string decimal(double value) {
    std::ostringstream text;
    text<<std::fixed<<std::setprecision(3)<<value;
    auto result=text.str();
    result.erase(result.find_last_not_of('0')+1);
    if (result.back()=='.') result.pop_back();
    return result;
}

const Atom* extension(const Track& track,std::string_view type) {
    const auto found=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                                  [&](const Atom& atom) { return atom.type==type; });
    return found==track.video_extensions.end() ? nullptr : &*found;
}

uint16_t u16(const Bytes& data,size_t at) { return uint16_t(data.at(at)<<8|data.at(at+1)); }

constexpr const char* color_names[]{"color primaries","transfer function","color matrix"};

void add_color(Settings& all,const Track& video) {
    const auto* tag=extension(video,"colr");
    if (!tag) {
        if (video.wrapper.empty())
            all.push_back({"color tag","no color tag","Turn off color tags."});
    } else if (tag->data.size()>=10 && std::equal(tag->data.begin(),tag->data.begin()+3,"ncl")) {
        all.push_back({"color tag","color tags on","Turn on color tags."});
        for (size_t i=0;i<3;++i) {
            const auto value=color_code_name(i,u16(tag->data,4+2*i));
            all.push_back({color_names[i],std::string(color_names[i])+" "+value,"Set the "+std::string(color_names[i])+" to "+value+"."});
        }
        const bool full=tag->data.size()==11 && tag->data[10]&128;
        const std::string range=tag->data.size()!=11 ? "no data range tag" : full ? "full data range" : "video data range";
        all.push_back({"range",range,tag->data.size()!=11 ? "Turn off the data range tag." :
                       "Set the data range to "+std::string(full ? "full" : "video")+"."});
    } else {
        all.push_back({"color tag","an embedded ICC color profile","Embed the master's ICC color profile."});
    }
    if (video.picture.is_prores())
        for (size_t i=0;i<3;++i) {
            const auto value=color_code_name(i,video.prores_format[i+1]);
            all.push_back({std::string("inner ")+color_names[i],std::string(color_names[i])+" "+value+" inside the pictures",
                           "Set the "+std::string(color_names[i])+" to "+value+"."});
        }
    if (video.picture.is_dnx()) {
        const std::string volume=video.picture.color_volume ? "Rec.2020" : "Rec.709",
                          range=video.dnx_range==2 ? "full" : "video";
        all.push_back({"inner color",volume+" color inside the pictures","Set the color space to "+volume+"."});
        all.push_back({"inner range",range+" data range inside the pictures","Set the data range to "+range+"."});
    }
    const auto hdr=[&](const char* type,const std::string& name,const std::string& value) {
        all.push_back({type,extension(video,type) ? name+" ("+value+")" : "no "+name,
                       extension(video,type) ? "Set the "+name+" to "+value+"." : "Turn off the "+name+"."});
    };
    hdr("mdcv","HDR mastering display setting",extension(video,"mdcv") ? mastering_display_name(*extension(video,"mdcv")) : "");
    hdr("clli","HDR content light level setting",extension(video,"clli") ? light_level_name(*extension(video,"clli")) : "");
    hdr("gama","gamma setting",extension(video,"gama") ? decimal(u32(extension(video,"gama")->data,0)/65536.0) : "");
}

std::string h264_profile(unsigned profile) {
    switch (profile) {
    case 66: return "Baseline";
    case 77: return "Main";
    case 88: return "Extended";
    case 100: return "High";
    case 110: return "High 10";
    case 122: return "High 4:2:2";
    case 244: return "High 4:4:4";
    default: return "CAVLC 4:4:4 Intra";
    }
}

std::string hevc_profile(unsigned profile) {
    switch (profile) {
    case 1: return "Main";
    case 2: return "Main 10";
    case 3: return "Main Still Picture";
    case 4: return "Range Extensions";
    default: return "H.265 profile "+std::to_string(profile);
    }
}

Settings settings(const Movie& movie) {
    const auto& video=movie.tracks[Video];
    const auto& picture=video.picture;
    Settings all;
    const auto add=[&](std::string id,std::string value,std::string step) {
        all.push_back({std::move(id),std::move(value),std::move(step)});
    };
    const auto container=container_name(video);
    add("container",container,"Set the file format to "+container+".");
    const auto codec=picture_profile(video);
    add("codec",codec,"Set the codec to "+codec+".");
    add("size",size(video.width,video.height),"Set the resolution to "+size(video.width,video.height)+".");
    // The display size is 16.16 fixed point.
    const auto shown=size(video.display_width>>16,video.display_height>>16);
    if (video.display_width)
        add("display size",shown==size(video.width,video.height) ? "square pixels" : "shown at "+shown,"Match the master's pixel aspect ratio.");
    // Two H:V numbers, or four fractions for the clean aperture.
    const auto* aspect=extension(video,"pasp");
    if (video.wrapper.empty()) {
        // Adobe writes square pixels as WIDTH:WIDTH.
        const auto ratio=[&] {
            const auto across=u32(aspect->data,0),down=u32(aspect->data,4),common=std::max(std::gcd(across,down),uint32_t(1));
            return "pixel aspect "+std::to_string(across/common)+":"+std::to_string(down/common);
        };
        const auto value=aspect && aspect->data.size()>=8 ? ratio() : std::string("no pixel aspect tag");
        add("pixel aspect",value,"Match the master's pixel aspect ratio.");
        const auto* clean=extension(video,"clap");
        const auto fraction=[&](size_t at) { return decimal(double(u32(clean->data,at))/std::max(u32(clean->data,at+4),uint32_t(1))); };
        add("clean aperture",clean && clean->data.size()>=16 ? "clean aperture "+fraction(0)+"x"+fraction(8) : "no clean aperture tag",
            "Match the master's clean aperture.");
    }
    const auto rate=decimal(double(video.scale)/video.delta);
    add("rate",rate+" fps","Set the frame rate to "+rate+".");
    const std::string scan=picture.scan==PictureScan::Progressive ? "progressive" :
                           picture.scan==PictureScan::TopFieldFirst ? "interlaced, top field first" : "interlaced, bottom field first";
    add("scan",scan,"Set the scan to "+scan+".");
    if (picture.depth) add("depth",std::to_string(picture.depth)+"-bit","Set the bit depth to "+std::to_string(picture.depth)+"-bit.");
    // Both DNx models say 4:4:4, so name the one to export.
    const std::string sampling=picture.is_rgb() ? "RGB 4:4:4" : picture.chroma==PictureChroma::Yuv420 ? "4:2:0" : !picture.is_444() ? "4:2:2" : picture.is_dnx() ? "YCbCr 4:4:4" : "4:4:4";
    add("sampling",sampling,"Export "+sampling+" pictures.");
    const bool alpha=picture.alpha_mode!=0 || video.alpha_mode!=0;
    add("alpha",alpha ? "an alpha channel" : "no alpha channel",alpha ? "Turn on Export Alpha." : "Turn off Export Alpha.");
    add_color(all,video);
    if (video.coded) {
        const auto& syntax=video.coded->syntax;
        if (picture.codec==PictureCodec::Mpeg2) {
            const auto profile=picture.chroma==PictureChroma::Yuv422 ? "4:2:2" : syntax.profile==4 ? "Main" : "MPEG-2 profile "+std::to_string(syntax.profile);
            const auto level=syntax.level==4 ? "High" : syntax.level==6 ? "High 1440" : std::to_string(syntax.level);
            const auto speed=decimal(double(video.coded->bits_per_second)/1000000)+" Mb/s";
            add("profile",profile+" profile","Set the profile to "+profile+".");
            add("level",level+" level","Set the level to "+level+".");
            add("bit rate",speed,"Set the bit rate to "+speed+".");
            const auto buffer=std::to_string(video.coded->buffer_bits/8192)+" KB buffer";
            add("buffer",buffer,"Match the master's buffer size (VBV), "+buffer+".");
            return all;
        }
        if (picture.codec==PictureCodec::Jpeg2000) {
            add("wavelet",syntax.reversible ? "lossless coding (5/3 wavelet)" : "lossy coding (9/7 wavelet)",
                syntax.reversible ? "Set the JPEG 2000 compression to lossless." : "Set the JPEG 2000 compression to lossy.");
            return all;
        }
        const bool h264=video.picture.codec!=PictureCodec::H265;
        const auto profile=h264 ? h264_profile(syntax.profile) : hevc_profile(syntax.profile);
        const auto level=h264 ? decimal(syntax.level/10.0) : decimal(syntax.level/30.0)+(syntax.high_tier ? " High tier" : "");
        add("profile",profile+" profile","Set the profile to "+profile+".");
        add("level","level "+level,"Match the master's level, "+level+".");
        add("references",std::to_string(syntax.references)+(syntax.references==1 ? " reference frame" : " reference frames"),
            "Match the master's reference frame count, "+std::to_string(syntax.references)+".");
        if (!h264) {
            add("reordering",std::to_string(syntax.reordered)+(syntax.reordered==1 ? " reordered picture" : " reordered pictures"),
                "Match the master's B-frame setting.");
            return all;
        }
        const std::string entropy=syntax.cabac ? "CABAC" : "CAVLC";
        add("entropy",entropy+" entropy coding","Set the entropy mode to "+entropy+".");
    }
    return all;
}

// The strict check decides. This says what a person can see and change.
std::string explain(const Movie& master,const Movie& fix,const std::string& detail) {
    const auto wanted=settings(master),found=settings(fix);
    std::string yours,theirs,steps,technical;
    std::vector<std::string> seen;
    const auto once=[&](const std::string& step) {
        if (std::find(seen.begin(),seen.end(),step)!=seen.end()) return;
        seen.push_back(step);
        steps+=step+" ";
    };
    const auto get=[](const Settings& all,const std::string& id) {
        const auto match=std::find_if(all.begin(),all.end(),[&](const Setting& setting) { return setting.id==id; });
        return match==all.end() ? nullptr : &*match;
    };
    const auto list=[](std::string& text,const std::string& value) { text+=(text.empty() ? "" : ", ")+value; };
    // The pictures usually repeat the movie's color tags. Name each setting once.
    const auto named=[&](const std::string& id) {
        const auto same=[&](const std::string& name) {
            const auto *mine=get(wanted,name),*other=get(found,name);
            return mine && (!other || other->value!=mine->value);
        };
        return same(id=="color" ? color_names[0] : id) || same("color tag");
    };
    const bool other_writer=master.tracks[Video].picture.codec!=fix.tracks[Video].picture.codec || bool(master.mxf)!=bool(fix.mxf);
    for (const auto& setting:wanted) {
        const auto* other=get(found,setting.id);
        if (other && other->value==setting.value) continue;
        // Another codec or file format writes other headers. Naming it is enough.
        if (!other && (other_writer || setting.id.starts_with("inner ") || setting.value=="no data range tag")) continue;
        if (setting.id.starts_with("inner ") && named(setting.id.substr(6))) continue;
        list(yours,setting.value);
        if (other) list(theirs,other->value);
        once(setting.step);
    }
    for (const auto& setting:found)
        if (!get(wanted,setting.id) && !other_writer && !setting.id.starts_with("inner ") && setting.id!="color tag") list(theirs,setting.value);
    if (yours.empty()) {
        yours="the same visible settings, stored the way its export application writes them";
        theirs="stored in a different way, often by another application, version or quality setting";
        steps="Export the fix from the application and version that made the master, with the same codec, quality, format and color settings. ";
        technical="\nTechnical detail: "+detail;
    }
    return "The fix doesn't match the master.\nYour master: "+yours+".\nYour fix: "+theirs+
           ".\nTo fix it: "+steps+"Then export the fix again.\nExport settings: "+match_guide+technical;
}
}

void check_fix_matches(const Movie& master,const Movie& fix) {
    try {
        check_video_compatibility(master,fix);
    } catch (const CompatibilityFailure& error) {
        throw CompatibilityFailure(error.code,explain(master,fix,error.what()));
    }
}
}
