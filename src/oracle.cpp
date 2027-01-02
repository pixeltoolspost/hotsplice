// SPDX-License-Identifier: GPL-3.0-only
#include "codecs/h26x.hpp"
#include "internal.hpp"
#include "engine.hpp"
#ifdef HOTSPLICE_MXF_WRITE
#include "mxf.hpp"
#include "mxf_verify.hpp"
#endif
#include "levels.hpp"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <future>
#include <memory>
#include <optional>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixdesc.h>
}

namespace patch {
void quiet_cli_diagnostics() {
    // Only the standalone process owns FFmpeg's process-wide log level.
    // The C ABI leaves its host application's log configuration alone.
    av_log_set_level(AV_LOG_QUIET);
}

namespace {

void av_ok(int result, std::string_view action) {
    char error[AV_ERROR_MAX_STRING_SIZE]{};
    if (result >= 0) return;
    av_strerror(result,error,sizeof error);
    throw std::runtime_error(std::string(action)+": "+error);
}

bool adjacent_duration(int64_t stored,uint32_t media_scale,int64_t displayed,uint32_t movie_scale) {
    if (media_scale<movie_scale) {
        std::swap(stored,displayed);
        std::swap(media_scale,movie_scale);
    }
    return displayed==av_rescale_rnd(stored,movie_scale,media_scale,AV_ROUND_DOWN) ||
           displayed==av_rescale_rnd(stored,movie_scale,media_scale,AV_ROUND_UP);
}
struct Input {
    const File& file;
    uint64_t pos{};
    static int read(void* opaque,uint8_t* data,int n) {
        auto& in=*static_cast<Input*>(opaque);
        auto count=std::min<uint64_t>(uint64_t(n),in.file.size()-in.pos);
        if (!count) return AVERROR_EOF;
        try {
            in.file.read(in.pos,data,count);
            in.pos+=count;
            return int(count);
        } catch (...) { return AVERROR(EIO); }
    }
    static int64_t seek(void* opaque,int64_t offset,int whence) {
        auto& in=*static_cast<Input*>(opaque);
        if (whence==AVSEEK_SIZE) return int64_t(in.file.size());
        whence &= ~AVSEEK_FORCE;
        if (whence!=SEEK_SET && whence!=SEEK_CUR && whence!=SEEK_END) return AVERROR(EINVAL);
        uint64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?in.pos:in.file.size();
        if (offset < -int64_t(base) || offset > int64_t(in.file.size()-base)) return AVERROR(EINVAL);
        in.pos=uint64_t(int64_t(base)+offset);
        return int64_t(in.pos);
    }
};

AVCodecID pcm_codec_id(const PcmFormat& pcm) {
    if (pcm.floating) return pcm.big_endian ? AV_CODEC_ID_PCM_F32BE : AV_CODEC_ID_PCM_F32LE;
    if (pcm.bits==16) return pcm.big_endian ? AV_CODEC_ID_PCM_S16BE : AV_CODEC_ID_PCM_S16LE;
    if (pcm.bits==24) return pcm.big_endian ? AV_CODEC_ID_PCM_S24BE : AV_CODEC_ID_PCM_S24LE;
    return pcm.big_endian ? AV_CODEC_ID_PCM_S32BE : AV_CODEC_ID_PCM_S32LE;
}

AVCodecID picture_decoder(const Track& track) {
    if (track.picture.is_h26x()) return track.picture.codec==PictureCodec::H264 ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC;
    if (track.picture.codec==PictureCodec::Jpeg2000) return AV_CODEC_ID_JPEG2000;
    if (track.picture.codec==PictureCodec::AvcIntra) return AV_CODEC_ID_H264;
    if (track.picture.codec==PictureCodec::Mpeg2) return AV_CODEC_ID_MPEG2VIDEO;
    if (track.picture.is_cineform()) return AV_CODEC_ID_CFHD;
    return track.picture.is_dnx() ? AV_CODEC_ID_DNXHD : AV_CODEC_ID_PRORES;
}

struct Demux {
    Input input;
    AVIOContext* io{};
    AVFormatContext* format{};
    AVPacket* packet{};
    AVStream* stream{};
    const Track& track;
    Demux(const Movie& movie,size_t index,bool displayed=false) : input{movie.file},track(movie.tracks.at(index)) {
        try {
            auto kind=track.kind;
            // PCM packets are small and separated by video data in interleaved MOVs.
            int buffer_size=kind==Audio?8*1024:128*1024;
            auto* buffer=static_cast<uint8_t*>(av_malloc(buffer_size));
            require(buffer,"allocate FFmpeg I/O buffer");
            io=avio_alloc_context(buffer,buffer_size,0,&input,Input::read,nullptr,Input::seek);
            if (!io) av_free(buffer);
            require(io,"allocate FFmpeg I/O");
            format=avformat_alloc_context();
            require(format,"allocate FFmpeg demuxer");
            format->pb=io;
            format->flags|=AVFMT_FLAG_CUSTOM_IO;
            format->io_open=[](AVFormatContext*,AVIOContext**,const char*,int,AVDictionary**) {
                return AVERROR(EACCES);
            };
            format->error_recognition=AV_EF_EXPLODE;
            auto* mov=av_find_input_format("mov");
            require(mov,"FFmpeg MOV demuxer unavailable");
            AVDictionary* options=nullptr;
            if (!displayed && track.media_edit) {
                const auto status=av_dict_set(&options,"ignore_editlist","1",0);
                if (status<0) av_dict_free(&options);
                av_ok(status,"FFmpeg raw track timing option");
            }
            // Supply the protocol hint while keeping the existing custom read-only I/O.
            const auto opened=avformat_open_input(&format,"file:hotsplice.mov",mov,&options);
            av_dict_free(&options);
            av_ok(opened,"FFmpeg open MOV");
            unsigned media_tracks=0;
            for (unsigned i=0;i<format->nb_streams;++i) {
                auto* candidate=format->streams[i];
                if ((candidate->disposition & AV_DISPOSITION_ATTACHED_PIC) &&
                    candidate->codecpar->codec_type==AVMEDIA_TYPE_VIDEO && candidate->attached_pic.size>0 &&
                    std::none_of(movie.tracks.begin(),movie.tracks.end(),[&](const Track& media) {
                        return candidate->id==int(media.id);
                    })) {
                    candidate->discard=AVDISCARD_ALL;
                    continue;
                }
                ++media_tracks;
                if (candidate->id==int(track.id)) stream=candidate;
                else candidate->discard=AVDISCARD_ALL;
            }
            auto expected_tracks=std::count_if(movie.tracks.begin(),movie.tracks.end(),
                                               [](const Track& media) { return media.id!=0; });
            require(media_tracks==expected_tracks,"FFmpeg track count differs");
            require(stream,"FFmpeg could not open every track for verification.");
            require(kind==Opaque || (stream->time_base.num==1 && stream->time_base.den==int(track.scale) &&
                    (displayed || stream->duration==int64_t(track.duration)) &&
                    // Reordered pictures start at the first display time, which coded_video() checks.
                    (track.coded || stream->start_time==0 || stream->start_time==AV_NOPTS_VALUE)),
                    "FFmpeg stream timing differs");
            if (kind!=Opaque && !displayed)
                require(adjacent_duration(stream->duration-int64_t(track.media_start),track.scale,
                                          int64_t(track.display_duration),movie.movie_scale),
                        "Stored and displayed track durations disagree.");
            auto* p=stream->codecpar;
            if (kind==Video) {
                const auto* desc=track.description.data();
                const bool dnx_fields_without_fiel=track.picture.is_dnx() && track.field_type &&
                    std::none_of(track.video_extensions.begin(),track.video_extensions.end(),
                                 [](const Atom& atom){ return atom.type=="fiel"; });
                // The MOV demuxer reports the sample-entry width. The decoder below
                // still has to produce the narrower raster from the actual VC-3 data.
                const auto demux_width=track.dnx_ares_width ? int(track.display_width>>16) : track.width;
                require(p->codec_id==picture_decoder(track) && p->codec_tag==MKTAG(desc[4],desc[5],desc[6],desc[7]) &&
                        p->width==demux_width && p->height==track.height &&
                        (track.field_type==1 ? p->field_order==AV_FIELD_TT ||
                         (!track.picture.is_dnx() && p->field_order==AV_FIELD_TB) ||
                         (dnx_fields_without_fiel && p->field_order==AV_FIELD_UNKNOWN) :
                         track.field_type==2 ? p->field_order==AV_FIELD_BT || p->field_order==AV_FIELD_BB :
                         p->field_order==AV_FIELD_PROGRESSIVE || p->field_order==AV_FIELD_UNKNOWN),
                        "FFmpeg video description differs");
                if (track.picture.is_dnx()) {
                    const auto aspect=stream->sample_aspect_ratio;
                    const auto range=track.dnx_range==2 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
                    const auto [horizontal,vertical]=track.dnx_pixel_aspect;
                    const auto colr=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                                                 [](const Atom& atom) { return atom.type=="colr"; });
                    const bool declared=colr!=track.video_extensions.end();
                    const auto code=[&](size_t at) { return declared ? int(colr->data[at]<<8 | colr->data[at+1]) : int(AVCOL_SPC_UNSPECIFIED); };
                    require((!aspect.num || uint64_t(aspect.num)*vertical==uint64_t(aspect.den)*horizontal) &&
                            (p->color_range==AVCOL_RANGE_UNSPECIFIED || p->color_range==range) &&
                            p->color_primaries==code(4) && p->color_trc==code(6) &&
                            (p->color_space==code(8) || (!declared && p->color_space==AVCOL_SPC_BT709)),
                            "FFmpeg DNx pixel aspect, range or colour declaration differs.");
                }
                if (track.picture.is_cineform()) {
                    const auto aspect=stream->sample_aspect_ratio;
                    const auto color=std::find_if(track.video_extensions.begin(),track.video_extensions.end(),
                        [](const Atom& atom) { return atom.type=="colr"; });
                    // nclc IDs and FFmpeg's H.273 enums agree.
                    const auto value=[&](unsigned offset,int unspecified) {
                        if (color==track.video_extensions.end()) return unspecified;
                        return int(color->data[offset])<<8 | color->data[offset+1];
                    };
                    require((!aspect.num || aspect.num==aspect.den) &&
                            p->color_range==AVCOL_RANGE_UNSPECIFIED &&
                            p->color_space==value(8,AVCOL_SPC_UNSPECIFIED) &&
                            p->color_primaries==value(4,AVCOL_PRI_UNSPECIFIED) &&
                            p->color_trc==value(6,AVCOL_TRC_UNSPECIFIED),
                            "FFmpeg CineForm pixel aspect or colour declaration differs.");
                }
            }
            if (kind==Audio)
                require(p->codec_id==pcm_codec_id(track.pcm) && p->sample_rate==int(track.pcm.rate) &&
                        p->bits_per_coded_sample==int(track.pcm.bits) &&
                        p->ch_layout.nb_channels==int(track.pcm.channels),"FFmpeg PCM description differs");
            if (kind==Timecode)
                require(p->codec_tag==MKTAG('t','m','c','d'),"FFmpeg timecode description differs");
            packet=av_packet_alloc();
            require(packet,"allocate FFmpeg packet");
        } catch (...) { close(); throw; }
    }
    ~Demux() { close(); }
    void close() {
        av_packet_free(&packet);
        avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }
    bool next() {
        av_packet_unref(packet);
        for (;;) {
            int status=av_read_frame(format,packet);
            if(status==AVERROR_EOF) return false;
            av_ok(status,"FFmpeg read packet");
            if(packet->stream_index==stream->index) break;
            av_packet_unref(packet);
        }
        require(!(packet->flags & AV_PKT_FLAG_CORRUPT) && packet->size>0,
                "FFmpeg reported corrupt or empty packet");
        return true;
    }
    void timing(uint64_t first,uint64_t count) const {
        require(packet->pts==int64_t(first)*track.delta && packet->dts==packet->pts &&
                packet->duration==int64_t(count)*track.delta,
                "FFmpeg packet timing differs");
    }
    void picture(uint64_t index) {
        require(next(),"missing video packet");
        timing(index,1);
        auto expected=track.frames.at(index);
        require(packet->pos==int64_t(expected.offset) && packet->size==int(expected.size) &&
                (packet->flags & AV_PKT_FLAG_KEY),"FFmpeg video sample extent or sync flag differs");
    }
    void seek_picture(uint64_t index) {
        if (!index) return;
        av_ok(av_seek_frame(format,stream->index,int64_t(index)*track.delta,AVSEEK_FLAG_BACKWARD),
              "FFmpeg seek video range");
        // picture() checks that seeking landed on the exact sample before using it.
    }
};

struct NativeDecoder {
    AVCodecContext* ctx{};
    AVFrame* frame{};
    const Track& track;
    NativeDecoder(const Demux& in,int slice_threads) : NativeDecoder(in.track,*in.stream->codecpar,slice_threads) {}
    NativeDecoder(const Track& description,const AVCodecParameters& parameters,int slice_threads) : track(description) {
        try {
            auto* codec=avcodec_find_decoder(picture_decoder(track));
            require(codec,"FFmpeg picture decoder unavailable");
            ctx=avcodec_alloc_context3(codec);
            frame=av_frame_alloc();
            require(ctx && frame,"allocate FFmpeg decoder");
            av_ok(avcodec_parameters_to_context(ctx,&parameters),"FFmpeg codec parameters");
            ctx->err_recognition=AV_EF_CRCCHECK|AV_EF_BITSTREAM|AV_EF_BUFFER|AV_EF_EXPLODE;
            ctx->thread_count=slice_threads;
            ctx->thread_type=FF_THREAD_SLICE;
            av_ok(avcodec_open2(ctx,codec,nullptr),"FFmpeg open picture decoder");
        } catch (...) { close(); throw; }
    }
    ~NativeDecoder() { close(); }
    void close() {
        av_frame_free(&frame);
        avcodec_free_context(&ctx);
    }
    void decode(const AVPacket* packet) {
        av_frame_unref(frame);
        av_ok(avcodec_send_packet(ctx,packet),"FFmpeg send picture packet");
        av_ok(avcodec_receive_frame(ctx,frame),"FFmpeg decode picture frame");
        const auto pixel=static_cast<AVPixelFormat>(frame->format);
        auto* desc=av_pix_fmt_desc_get(pixel);
        const bool is444=track.picture.is_444();
        const bool rgb=track.picture.is_rgb();
        require(desc && !desc->log2_chroma_h && desc->log2_chroma_w==(is444?0:1),
                "unsupported decoded picture chroma");
        const bool has_alpha=track.picture.alpha_mode!=0;
        if (track.picture.is_dnx()) {
            const auto expected=track.picture.chroma==PictureChroma::Rgb444 ? (track.picture.depth==12 ? AV_PIX_FMT_GBRP12 : AV_PIX_FMT_GBRP10) :
                                // FFmpeg names Resolve's RGB planes YCbCr. check_color_model() tells them apart.
                                is444 ? (track.picture.depth==12 ? AV_PIX_FMT_YUV444P12 : AV_PIX_FMT_YUV444P10) :
                                track.picture.depth==8 ? AV_PIX_FMT_YUV422P :
                                track.picture.depth==10 ? AV_PIX_FMT_YUV422P10 : AV_PIX_FMT_YUV422P12;
            const auto range=track.dnx_range==2 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
            const auto matrix=track.picture.color_volume ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
            require(pixel==expected && frame->colorspace==matrix &&
                    (frame->color_range==AVCOL_RANGE_UNSPECIFIED || frame->color_range==range),
                    "Decoded DNx depth, format, matrix or range differs from the validated picture.");
        }
        if (track.picture.is_cineform()) {
            const auto expected=rgb ? (has_alpha ? AV_PIX_FMT_GBRAP12 : AV_PIX_FMT_GBRP12) : AV_PIX_FMT_YUV422P10;
            require(pixel==expected,"Decoded CineForm picture format differs from the validated packet format.");
        }
        const bool depth_ok=!track.picture.is_prores() ? desc->comp[0].depth==track.picture.depth :
                            desc->comp[0].depth==10 || (is444 && desc->comp[0].depth==12);
        require(desc->flags&AV_PIX_FMT_FLAG_PLANAR && bool(desc->flags&AV_PIX_FMT_FLAG_RGB)==(track.picture.chroma==PictureChroma::Rgb444) &&
                desc->nb_components==(has_alpha?4:3) &&
                bool(desc->flags&AV_PIX_FMT_FLAG_ALPHA)==has_alpha &&
                depth_ok &&
                frame->width==track.width && frame->height==track.height &&
                !frame->crop_top && !frame->crop_bottom &&
                !frame->crop_left && !frame->crop_right && frame->pts==packet->pts &&
                !(frame->flags & AV_FRAME_FLAG_CORRUPT) &&
                bool(frame->flags&AV_FRAME_FLAG_INTERLACED)==(track.field_type && !track.picture.mbaff) &&
                (!track.field_type || track.picture.mbaff || bool(frame->flags&AV_FRAME_FLAG_TOP_FIELD_FIRST)==(track.field_type==1)) &&
                !frame->decode_error_flags,"unsupported or damaged decoded picture frame");
        auto* extra=av_frame_alloc();
        require(extra,"allocate FFmpeg frame");
        int status=avcodec_receive_frame(ctx,extra);
        av_frame_free(&extra);
        require(status==AVERROR(EAGAIN),"unexpected extra decoded frame");
    }
    void end() {
        av_ok(avcodec_send_packet(ctx,nullptr),"flush FFmpeg decoder");
        require(avcodec_receive_frame(ctx,frame)==AVERROR_EOF,"unexpected delayed decoded frame");
    }
};

void same_color(const AVCodecParameters& a,const AVCodecParameters& b) {
    require(a.color_range==b.color_range && a.color_space==b.color_space &&
            a.color_primaries==b.color_primaries && a.color_trc==b.color_trc &&
            a.chroma_location==b.chroma_location,"FFmpeg declared color differs");
}

void compare_frames(const AVFrame& a,const AVFrame& b,uint64_t index) {
    require(a.format==b.format && a.width==b.width && a.height==b.height &&
            a.color_range==b.color_range && a.colorspace==b.colorspace &&
            a.color_primaries==b.color_primaries && a.color_trc==b.color_trc &&
            a.chroma_location==b.chroma_location,"decoded frame color differs");
    const auto pixel=static_cast<AVPixelFormat>(a.format);
    int lines[4]{};
    av_ok(av_image_fill_linesizes(lines,pixel,a.width),"measure active picture planes");
    int planes=av_pix_fmt_count_planes(pixel);
    require(planes==3 || planes==4,"unsupported decoded plane count");
    for (int plane=0;plane<planes;++plane) {
        int width=lines[plane];
        require(a.data[plane] && b.data[plane] && a.linesize[plane]>=width &&
                b.linesize[plane]>=width,"invalid native plane stride");
        for (int row=0;row<a.height;++row)
            if (std::memcmp(a.data[plane]+size_t(row)*a.linesize[plane],
                            b.data[plane]+size_t(row)*b.linesize[plane],size_t(width))!=0)
                throw std::runtime_error("native decoded plane differs at frame "+
                    std::to_string(index)+", plane "+std::to_string(plane)+", row "+std::to_string(row));
    }
}

// The decoder can't tell RGB from YCbCr when the VC-3 header permits the colour transform. Read the transform
// flag from the first macroblock in every row and require the master's colour model throughout.
void check_color_model(const AVPacket& packet,const PictureFacts& master,uint64_t index) {
    if (!master.is_dnx() || !master.is_444()) return;
    const auto word=[&](size_t at) {
        require(at+4<=size_t(packet.size),"DNx row lies outside its packet.");
        const auto* b=packet.data+at;
        return uint32_t(b[0])<<24 | uint32_t(b[1])<<16 | uint32_t(b[2])<<8 | b[3];
    };
    const size_t header=word(0);
    const auto rows=(uint32_t(master.height)+15)/16;
    for (uint32_t row=0;row<rows;++row) {
        // An 11-bit quantiser scale comes before the flag.
        const bool transformed=word(header+word(0x170+4*row))&0x00100000;
        if (transformed==master.is_rgb())
            throw std::runtime_error("DNx 4:4:4 color model differs at frame "+std::to_string(index)+", row "+
                                     std::to_string(row)+". The pictures must all be RGB or all be YCbCr.");
    }
}

void video_range(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
                 std::span<const DecodeWindow> decode,uint64_t first,uint64_t end,int slice_threads,
                 const std::atomic<bool>& stopped,std::atomic<uint64_t>* checked=nullptr) {
    Demux m(master,Video),o(output,Video);
    same_color(*m.stream->codecpar,*o.stream->codecpar);
    m.seek_picture(first);
    o.seek_picture(first);
    std::optional<Demux> donor_input;
    std::optional<NativeDecoder> out_decoder,master_decoder,donor_decoder;
    auto edit=edits.begin();
    auto window=decode.begin();
    for (uint64_t i=first;i<end;++i) {
        if (stopped.load(std::memory_order_relaxed)) return;
        m.picture(i);
        o.picture(i);
        Demux* reference=&m;
        while (edit!=edits.end() && edit->stored.end<=i) {
            if (donor_decoder) donor_decoder->end();
            donor_decoder.reset();
            donor_input.reset();
            ++edit;
        }
        if (edit!=edits.end() && edit->stored.uses_donor(i)) {
            const auto source=edit->stored.donor_first+i-edit->stored.first;
            if (!donor_input) {
                auto& donor=donor_input.emplace(*edit->donor,Video);
                same_color(*m.stream->codecpar,*donor.stream->codecpar);
                if (i==edit->stored.first) {
                    for (uint64_t j=0;j<source;++j) {
                        if (stopped.load(std::memory_order_relaxed)) return;
                        donor.picture(j);
                    }
                } else donor.seek_picture(source);
            }
            donor_input->picture(source);
            reference=&*donor_input;
        }
        if (!m.track.picture.is_prores())
            require(o.packet->flags==reference->packet->flags,m.track.picture.is_dnx() ?
                    "DNx packet flags differ from the intended source." : "CineForm packet flags differ from the intended source.");
        if (o.packet->size!=reference->packet->size ||
            std::memcmp(o.packet->data,reference->packet->data,size_t(o.packet->size))!=0)
            throw std::runtime_error(std::string(m.track.picture.is_dnx() ? "compressed DNx" :
                                     m.track.picture.is_cineform() ? "compressed CineForm" : "compressed ProRes")+
                                     " bytes differ at frame "+std::to_string(i));
        check_color_model(*o.packet,m.track.picture,i);
        while (window!=decode.end() && window->end<=i) ++window;
        if (window!=decode.end() && i>=window->first) {
            auto& decoder=reference==&m?master_decoder:donor_decoder;
            if (!decoder) decoder.emplace(*reference,slice_threads);
            if (!out_decoder) out_decoder.emplace(o,slice_threads);
            decoder->decode(reference->packet);
            out_decoder->decode(o.packet);
            compare_frames(*decoder->frame,*out_decoder->frame,i);
        }
        if (checked) checked->fetch_add(1,std::memory_order_relaxed);
    }
    if (end==m.track.samples)
        require(!m.next() && !o.next(),"extra video frames");
    else {
        // Check sequential continuity at the handoff as well as the next worker's seek.
        m.picture(end);
        o.picture(end);
        if (donor_input && edit->stored.uses_donor(end))
            donor_input->picture(edit->stored.donor_first+end-edit->stored.first);
    }
    if (master_decoder) master_decoder->end();
    if (donor_decoder) donor_decoder->end();
    if (out_decoder) out_decoder->end();
}

// Packets in stored order, for pictures that can depend on each other. FFmpeg's own reading of the time and
// sync tables is compared here. Nothing is decoded, because this build has no decoder for them.
struct CodedPackets {
    Demux input;
    uint64_t next_index{};
    int64_t first_decode{};
    explicit CodedPackets(const Movie& movie) : input(movie,Video) {}
    void read() {
        const auto& packet=*input.packet;
        const auto delta=int64_t(input.track.delta);
        require(input.next(),"missing video packet");
        const auto expected=input.track.frames.at(next_index);
        require(packet.pos==int64_t(expected.offset) && packet.size==int(expected.size) && packet.pts!=AV_NOPTS_VALUE &&
                packet.pts%delta==0,"FFmpeg video sample extent or display time differs");
        if (!next_index) first_decode=packet.dts;
        require(packet.dts==first_decode+int64_t(next_index)*delta,"FFmpeg decode times are uneven");
        ++next_index;
    }
    int64_t shown() const { return input.packet->pts/int64_t(input.track.delta); }
};

// Display positions of one run, counted from the first one shown.
void check_run_order(std::vector<int64_t> made,std::vector<int64_t> wanted,std::vector<int64_t> replaced) {
    const auto first=[](const std::vector<int64_t>& all) { return *std::ranges::min_element(all); };
    require(made.size()==wanted.size() && first(made)==first(replaced),"New pictures are shown at the wrong time.");
    for (size_t i=0;i<made.size();++i)
        require(made[i]-first(replaced)==wanted[i]-first(wanted),"New pictures are shown in the wrong order.");
    std::ranges::sort(made);
    std::ranges::sort(replaced);
    require(made==replaced,"New pictures leave a gap or overlap their neighbors.");
}

void coded_video(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,const Callbacks& callbacks) {
    CodedPackets m(master),o(output);
    const auto same_headers=[&](const CodedPackets& other) {
        const auto &a=*m.input.stream->codecpar,&b=*other.input.stream->codecpar;
        same_color(a,b);
        const bool same=a.extradata_size>0 && a.extradata_size==b.extradata_size &&
            std::memcmp(a.extradata,b.extradata,size_t(a.extradata_size))==0;
        // A fix may carry other encoder notes in its header. The new file keeps the master's.
        require(same || (&other!=&o && m.input.track.coded->syntax.decoder_settings==other.input.track.coded->syntax.decoder_settings),
                "FFmpeg found different picture settings");
    };
    same_headers(o);
    if (h26x::partial_join(m.input.track,edits)) {
        const auto samples=o.input.track.samples;
        for (uint64_t i=0;i<samples;++i) {
            if (i%64==0) callbacks.check();
            m.read();
            o.read();
            const auto& packet=*o.input.packet;
            require(packet.duration==m.input.packet->duration &&
                    bool(packet.flags&AV_PKT_FLAG_KEY)==o.input.track.coded->sync[i],
                    "FFmpeg found a different H.265 keyframe flag or packet duration.");
        }
        require(!m.input.next() && !o.input.next(),"FFmpeg found extra H.265 pictures.");
        return;
    }
    std::optional<CodedPackets> donor;
    std::vector<int64_t> made,wanted,replaced;
    auto edit=edits.begin();
    const auto samples=m.input.track.samples;
    for (uint64_t i=0;i<samples;++i) {
        if (i%64==0) {
            callbacks.check();
            callbacks.update(HOTSPLICE_VERIFYING,i,samples);
        }
        m.read();
        o.read();
        const bool replaces=edit!=edits.end() && edit->stored.uses_donor(i);
        const auto* reference=&m;
        if (replaces) {
            if (!donor) {
                donor.emplace(*edit->donor);
                same_headers(*donor);
                while (donor->next_index<edit->stored.donor_first) donor->read();
            }
            donor->read();
            reference=&*donor;
            made.push_back(o.shown());
            wanted.push_back(donor->shown());
            replaced.push_back(m.shown());
        } else require(o.shown()==m.shown(),"An untouched picture is shown at another time.");
        const auto &actual=*o.input.packet,&expected=*reference->input.packet;
        auto flags=expected.flags;
        // Without a dependency table, the new file can't say that nothing needs a picture. Players only use that to skip work.
        if (replaces && m.input.track.coded->dependencies.empty()) flags&=~AV_PKT_FLAG_DISPOSABLE;
        require(actual.flags==flags && actual.duration==m.input.packet->duration,"FFmpeg packet flags or duration differ");
        if (actual.size!=expected.size || std::memcmp(actual.data,expected.data,size_t(actual.size))!=0)
            throw std::runtime_error("compressed "+picture_profile(m.input.track)+" bytes differ at frame "+std::to_string(i));
        if (replaces && i+1==edit->stored.end) {
            check_run_order(std::move(made),std::move(wanted),std::move(replaced));
            made={};
            wanted={};
            replaced={};
            donor.reset();
            ++edit;
        }
    }
    require(edit==edits.end() && !m.input.next() && !o.input.next(),"extra video frames");
    callbacks.update(HOTSPLICE_VERIFYING,samples,samples);
}

// What a player shows, in display order and with the edit list applied.
std::vector<size_t> displayed_pictures(const Movie& movie,const Callbacks& callbacks) {
    Demux input(movie,Video,true);
    std::vector<std::pair<int64_t,size_t>> shown;
    while (input.next()) {
        callbacks.check();
        const auto& packet=*input.packet;
        if ((packet.flags & AV_PKT_FLAG_DISCARD) || packet.pts<0) continue;
        shown.emplace_back(packet.pts,std::hash<std::string_view>{}({reinterpret_cast<const char*>(packet.data),size_t(packet.size)}));
    }
    std::ranges::sort(shown);
    std::vector<size_t> pictures;
    for (const auto& [time,picture]:shown) {
        require(time==int64_t(pictures.size())*input.track.delta,"The displayed picture timing is ambiguous.");
        pictures.push_back(picture);
    }
    require(pictures.size()==movie.tracks[Video].visible_samples(),"The displayed picture count disagrees with the edit list.");
    return pictures;
}

void coded_display(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,const Callbacks& callbacks) {
    auto expected=displayed_pictures(master,callbacks);
    for (const auto& edit:edits) {
        const auto source=displayed_pictures(*edit.donor,callbacks);
        const auto& range=edit.displayed;
        require(range.end<=expected.size() && range.donor_first+range.end-range.first<=source.size(),
                "The requested range is outside the displayed pictures.");
        std::copy_n(source.begin()+long(range.donor_first),range.end-range.first,expected.begin()+long(range.first));
    }
    require(displayed_pictures(output,callbacks)==expected,"A displayed picture differs from the requested edit.");
}

void video(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
           std::span<const DecodeWindow> decode,
           const Callbacks& callbacks) {
    if (master.tracks[Video].coded) return coded_video(master,output,edits,callbacks);
    constexpr unsigned max_workers=10;
    constexpr unsigned min_frames_per_worker=120;
    constexpr unsigned slice_threads=2;
    const auto& track=master.tracks[Video];
    uint64_t samples=track.samples;
    const bool chroma_444=track.picture.is_444();
    const unsigned bytes_per_component=track.picture.is_dnx() && track.picture.depth==8 ? 1 : 2;
    const unsigned components=chroma_444 ? 4 : 2; // budget a fourth plane for ProRes 4:4:4
    const auto picture_cost=unsigned(track.width)*track.height*components*bytes_per_component;
    auto memory_workers=std::max(1u,(1920u*1080u*4*max_workers)/picture_cost);
    auto workers=std::min({max_workers,memory_workers,
                           std::max(1u,std::thread::hardware_concurrency()/slice_threads),
                           std::max(1u,unsigned(samples/min_frames_per_worker))});
    std::atomic<bool> stopped{false};
    const auto details=callbacks.has_details();
    std::atomic<uint64_t> checked{0};
    if (workers==1 && !callbacks.request.should_cancel && !details) {
        video_range(master,output,edits,decode,0,samples,4,stopped);
        return;
    }
    // Each worker compares both native intraframe pictures before
    // advancing. Cap both workers and slice threads to bound memory and CPU use.
    std::vector<std::future<void>> results;
    results.reserve(workers);
    for (unsigned i=0;i<workers;++i) {
        results.push_back(std::async(std::launch::async,[&,i] {
            video_range(master,output,edits,decode,samples*i/workers,samples*(i+1)/workers,
                        workers==1?4:slice_threads,stopped,details ? &checked : nullptr);
        }));
    }
    try {
        for (auto& result:results) {
            if (callbacks.request.should_cancel || details)
                while (result.wait_for(std::chrono::milliseconds(25))!=std::future_status::ready) {
                    callbacks.check();
                    if (details) callbacks.update(HOTSPLICE_VERIFYING,checked.load(std::memory_order_relaxed),samples);
                }
            result.get();
        }
        if (details) callbacks.update(HOTSPLICE_VERIFYING,samples,samples);
    } catch (...) {
        stopped.store(true,std::memory_order_relaxed);
        throw;
    }
}

struct PCM {
    Demux demux;
    uint64_t first{},next_index{};
    size_t cursor{};
    const size_t frame_bytes;
    PCM(const Movie& movie,size_t track) : demux(movie,track),frame_bytes(demux.track.pcm.frame_bytes()) {}
    void refill() {
        if (cursor<size_t(demux.packet->size)) return;
        require(demux.next() && size_t(demux.packet->size)%frame_bytes==0,
                "missing or misaligned PCM packet");
        first=next_index;
        uint64_t count=size_t(demux.packet->size)/frame_bytes;
        demux.timing(first,count);
        next_index+=count;
        require(next_index<=demux.track.samples,"extra PCM frames");
        cursor=0;
    }
    size_t available() const { return size_t(demux.packet->size)-cursor; }
};

void pcm(const Movie& master,const Movie& output,size_t track,const Callbacks& callbacks) {
    PCM in(master,track),out(output,track);
    auto width=in.frame_bytes;
    require(width==out.frame_bytes &&
            av_channel_layout_compare(&in.demux.stream->codecpar->ch_layout,
                                      &out.demux.stream->codecpar->ch_layout)==0,
            "PCM channel layout differs");
    uint64_t frames=in.demux.track.samples;
    for (uint64_t index=0;index<frames;) {
        callbacks.check();
        in.refill();
        out.refill();
        require(in.first+in.cursor/width==index && out.first+out.cursor/width==index,
                "PCM sample indices differ");
        size_t bytes=std::min(in.available(),out.available());
        auto* expected=in.demux.packet->data+in.cursor;
        auto* actual=out.demux.packet->data+out.cursor;
        if (std::memcmp(expected,actual,bytes)!=0) {
            auto offset=std::mismatch(expected,expected+bytes,actual).first-expected;
            throw std::runtime_error("PCM differs at sample "+std::to_string(index+uint64_t(offset)/width)+
                                     ", channel "+std::to_string((offset%width)/in.demux.track.pcm.sample_bytes())+
                                     ", track ID "+std::to_string(in.demux.track.id));
        }
        in.cursor+=bytes;
        out.cursor+=bytes;
        index+=bytes/width;
    }
    require(!in.available() && !out.available() && !in.demux.next() && !out.demux.next(),
            "extra PCM payload");
}

void timecode(const Movie& master,const Movie& output) {
    Demux in(master,Timecode),out(output,Timecode);
    const auto check_coverage=[](const Movie& movie,const Demux& clock) {
        const auto& track=clock.track;
        const auto starts=av_rescale_rnd(int64_t(track.display_duration),track.scale,
                                         int64_t(movie.movie_scale)*track.timecode_delta,AV_ROUND_UP);
        const auto stored=clock.stream->duration/track.timecode_delta;
        require(starts>=0 && std::min(uint64_t(std::min(starts,stored)),
                                     uint64_t(movie.tracks[Video].visible_samples()))==
                    movie.timecode_frames,"Timecode display coverage differs.");
    };
    check_coverage(master,in);
    check_coverage(output,out);
    require(in.next() && out.next(),"missing timecode packet");
    in.timing(0,1);
    out.timing(0,1);
    require(in.packet->size==4 && out.packet->size==4 &&
            std::memcmp(in.packet->data,out.packet->data,4)==0,"timecode sample differs");
    auto* expected=av_dict_get(in.stream->metadata,"timecode",nullptr,0);
    auto* actual=av_dict_get(out.stream->metadata,"timecode",nullptr,0);
    require(expected && actual && std::strcmp(expected->value,actual->value)==0,
            "FFmpeg timecode metadata differs");
    require(!in.next() && !out.next(),"extra timecode packets");
}

void opaque(const Movie& master,const Movie& output,size_t index,const Callbacks& callbacks) {
    Demux in(master,index),out(output,index);
    require(in.stream->time_base.num==out.stream->time_base.num &&
            in.stream->time_base.den==out.stream->time_base.den &&
            in.stream->duration==out.stream->duration && in.stream->start_time==out.stream->start_time,
            "The untouched track timing differs from the master.");
    const auto& original=in.track.chunks;
    const auto& delivered=out.track.chunks;
    require(original.size()==delivered.size(),"The untouched track chunk count differs from the master.");
    Bytes source(64*1024),candidate(source.size());
    for (size_t i=0;i<original.size();++i) {
        const auto a=original[i].bytes,b=delivered[i].bytes;
        require(a.size==b.size,"The untouched track chunk size differs from the master.");
        for (uint64_t pos=0;pos<a.size;) {
            callbacks.check();
            const auto count=std::min<uint64_t>(source.size(),a.size-pos);
            master.file.read(a.offset+pos,source.data(),count);
            output.file.read(b.offset+pos,candidate.data(),count);
            require(std::memcmp(source.data(),candidate.data(),count)==0,
                    "The untouched track data differs from the master.");
            pos+=count;
        }
    }
    while (in.next()) {
        callbacks.check();
        require(out.next() && in.packet->pts==out.packet->pts && in.packet->dts==out.packet->dts &&
                in.packet->duration==out.packet->duration && in.packet->flags==out.packet->flags &&
                in.packet->size==out.packet->size &&
                std::memcmp(in.packet->data,out.packet->data,in.packet->size)==0,
                "The untouched track packets differ from the master.");
    }
    require(!out.next(),"The untouched track has extra packets.");
}
}

namespace {
template<class Word>
PictureSample summarize(const AVFrame& frame,const AVPixFmtDescriptor& format) {
    constexpr int columns=48,rows=27;
    PictureSample result;
    const auto scale=1024.0/double(1u<<format.comp[0].depth);
    std::vector<uint64_t> histogram(size_t(1)<<format.comp[0].depth);
    for (int c=0;c<3;++c) {
        const auto& component=format.comp[c];
        const bool narrow=c && !(format.flags&AV_PIX_FMT_FLAG_RGB);
        const int width=narrow ? AV_CEIL_RSHIFT(frame.width,format.log2_chroma_w) : frame.width;
        const int across=std::min(columns,width),down=std::min(rows,frame.height);
        std::vector<double> sum(size_t(across)*down),count(sum.size());
        std::vector<int> column(static_cast<size_t>(width));
        for (int x=0;x<width;++x) column[size_t(x)]=int(int64_t(x)*across/width);
        for (int y=0;y<frame.height;++y) {
            const auto* line=reinterpret_cast<const Word*>(frame.data[component.plane]+ptrdiff_t(y)*frame.linesize[component.plane]);
            const auto row=size_t(int64_t(y)*down/frame.height)*across;
            for (int x=0;x<width;++x) {
                const auto value=std::min<size_t>(line[x],histogram.size()-1);
                sum[row+column[size_t(x)]]+=double(value);
                ++count[row+column[size_t(x)]];
                if (!c) ++histogram[value];
            }
        }
        for (size_t i=0;i<sum.size();++i) sum[i]=sum[i]/count[i]*scale;
        result.grid[size_t(c)]=std::move(sum);
    }
    const auto pixels=uint64_t(frame.width)*frame.height;
    uint64_t seen=0,outside=0;
    bool dark=false,bright=false;
    for (size_t value=0;value<histogram.size();++value) {
        seen+=histogram[value];
        const auto code=double(value)*scale;
        if (code<48 || code>972) outside+=histogram[value];
        if (!dark && seen*200>=pixels) { result.black=code; dark=true; }
        if (!bright && (pixels-seen)*200<=pixels) { result.white=code; bright=true; }
    }
    result.outside=double(outside)/double(pixels);
    return result;
}
}

void independent_verify(const Movie& master,const Movie& output,const PictureEdit& edit,
                        DecodeWindow decode,const Callbacks& callbacks) {
    if (master.tracks[Timecode].id) timecode(master,output);
    for (size_t i=0;i<master.tracks.size();++i) {
        if (master.tracks[i].kind==Audio) pcm(master,output,i,callbacks);
        if (master.tracks[i].kind==Opaque) opaque(master,output,i,callbacks);
    }
    video(master,output,{&edit,1},{&decode,1},callbacks);
}

void independent_verify_many(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
                             std::span<const DecodeWindow> decode,const Callbacks& callbacks) {
    if (master.tracks[Timecode].id) timecode(master,output);
    for (size_t i=0;i<master.tracks.size();++i)
        if (master.tracks[i].kind==Opaque) opaque(master,output,i,callbacks);
    video(master,output,edits,decode,callbacks);
}

void independent_verify_display_many(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,
                                     const Callbacks& callbacks) {
    if (master.tracks[Video].coded) return coded_display(master,output,edits,callbacks);
    struct Display {
        Demux input;
        uint64_t count=0;

        explicit Display(const Movie& movie) : input(movie,Video,true) {}

        bool next(const Callbacks& callbacks) {
            while (input.next()) {
                callbacks.check();
                const auto* packet=input.packet;
                if ((packet->flags & AV_PKT_FLAG_DISCARD) || packet->pts<0) continue;
                require(packet->pts==int64_t(count)*input.track.delta && packet->dts==packet->pts &&
                        packet->duration>0 && packet->duration<=input.track.delta,
                        "The displayed picture timing is ambiguous.");
                ++count;
                return true;
            }
            return false;
        }
    } original(master),candidate(output);
    std::optional<Display> donor;
    auto edit=edits.begin();
    const auto finish_donor=[&] {
        if (!donor) return;
        while (donor->next(callbacks)) {}
        require(donor->count==edit->donor->tracks[Video].visible_samples(),
                "The displayed donor count disagrees with its edit list.");
        donor.reset();
    };
    while (original.next(callbacks)) {
        require(candidate.next(callbacks),"The output omits a displayed master picture.");
        const auto index=original.count-1;
        while (edit!=edits.end() && edit->displayed.end<=index) {
            finish_donor();
            ++edit;
        }
        const AVPacket* expected=original.input.packet;
        if (edit!=edits.end() && edit->displayed.uses_donor(index)) {
            if (!donor) {
                donor.emplace(*edit->donor);
                for (uint64_t i=0;i<edit->displayed.donor_first;++i)
                    require(donor->next(callbacks),"The donor in-point is outside its displayed pictures.");
            }
            require(donor->next(callbacks),"The donor out-point is outside its displayed pictures.");
            expected=donor->input.packet;
        }
        const auto* actual=candidate.input.packet;
        require(original.input.packet->duration==actual->duration && expected->size==actual->size &&
                std::memcmp(expected->data,actual->data,size_t(actual->size))==0,
                "A displayed picture or its timing differs from the requested edit.");
    }
    finish_donor();
    require((edits.empty() || edits.back().displayed.end<=original.count) && !candidate.next(callbacks),
            "The displayed master or output range differs from the requested edit.");
    require(original.count==master.tracks[Video].visible_samples() && candidate.count==original.count,
            "The displayed picture counts disagree with the movie edit lists.");
}

void independent_verify_display(const Movie& master,const Movie& donor,const Movie& output,
                                Range requested,const Callbacks& callbacks) {
    const PictureEdit edit{&donor,requested,requested};
    independent_verify_display_many(master,output,{&edit,1},callbacks);
}

void independent_verify_picture(const Movie& master,const Movie& output,bool full_decode,const Callbacks& callbacks) {
    const DecodeWindow decode{0,full_decode ? master.tracks[Video].samples : 0};
    video(master,output,{}, {&decode,1},callbacks);
}

#ifdef HOTSPLICE_MXF_WRITE
namespace {
struct MxfDemux {
    Input input;
    const Track& picture;
    AVIOContext* io{};
    AVFormatContext* format{};
    AVPacket* packet{};
    AVStream* video{};
    std::vector<int> sounds; // stream indices in programme order
    uint64_t next_picture{},padding{};

    explicit MxfDemux(const Movie& movie) : input{movie.file},picture(movie.tracks[Video]),padding(movie.mxf->clip_padding) {
        try {
            constexpr int buffer_size=128*1024;
            auto* buffer=static_cast<uint8_t*>(av_malloc(buffer_size));
            require(buffer,"allocate FFmpeg I/O buffer");
            io=avio_alloc_context(buffer,buffer_size,0,&input,Input::read,nullptr,Input::seek);
            if (!io) av_free(buffer);
            require(io,"allocate FFmpeg I/O");
            format=avformat_alloc_context();
            require(format,"allocate FFmpeg demuxer");
            format->pb=io;
            format->flags|=AVFMT_FLAG_CUSTOM_IO;
            format->io_open=[](AVFormatContext*,AVIOContext**,const char*,int,AVDictionary**) { return AVERROR(EACCES); };
            format->error_recognition=AV_EF_EXPLODE;
            auto* mxf=av_find_input_format("mxf");
            require(mxf,"FFmpeg MXF demuxer unavailable");
            av_ok(avformat_open_input(&format,"file:hotsplice.mxf",mxf,nullptr),"FFmpeg open MXF");
            for (unsigned i=0;i<format->nb_streams;++i) {
                auto* stream=format->streams[i];
                if (stream->codecpar->codec_type==AVMEDIA_TYPE_VIDEO) {
                    require(!video,"FFmpeg found two MXF picture streams.");
                    video=stream;
                }
                if (stream->codecpar->codec_type==AVMEDIA_TYPE_AUDIO) sounds.push_back(int(i));
            }
            require(video,"FFmpeg found no MXF picture stream.");
            const auto* p=video->codecpar;
            const bool tiled=picture.picture.codec==PictureCodec::Jpeg2000; // the stored size can be whole tiles
            require(p->codec_id==picture_decoder(picture) &&
                    // The MXF demuxer reports the stored size, which may include padding.
                    // NativeDecoder checks the exact size of each decoded picture. bmx gives narrow AVC-Intra its display width.
                    p->width>=picture.width && (p->width<picture.width+16 ||
                        (picture.picture.codec==PictureCodec::AvcIntra && p->width==picture.width/3*4) || tiled) &&
                    p->height>=picture.height && (p->height<picture.height+32 || tiled) &&
                    (movie.mxf->scan_label_differs || bool(picture.field_type)==(p->field_order!=AV_FIELD_PROGRESSIVE && p->field_order!=AV_FIELD_UNKNOWN)),
                    "FFmpeg MXF picture description differs");
            require(uint64_t(video->time_base.num)*picture.scale==uint64_t(video->time_base.den)*picture.delta &&
                    video->duration==int64_t(picture.samples) &&
                    (video->start_time==0 || video->start_time==AV_NOPTS_VALUE),"FFmpeg MXF picture timing differs");
            std::vector<const Track*> pcm;
            for (const auto index:movie.track_order)
                if (movie.tracks[index].audio_handler) pcm.push_back(&movie.tracks[index]);
            require(pcm.size()==sounds.size(),"FFmpeg MXF sound track count differs");
            for (size_t i=0;i<pcm.size();++i) {
                const auto& a=*format->streams[sounds[i]]->codecpar;
                require(pcm[i]->kind!=Audio || (a.codec_id==pcm_codec_id(pcm[i]->pcm) && a.sample_rate==int(pcm[i]->pcm.rate) &&
                        a.ch_layout.nb_channels==int(pcm[i]->pcm.channels)),"FFmpeg MXF PCM description differs");
            }
            packet=av_packet_alloc();
            require(packet,"allocate FFmpeg packet");
        } catch (...) { close(); throw; }
    }
    ~MxfDemux() { close(); }
    MxfDemux(const MxfDemux&)=delete;
    MxfDemux& operator=(const MxfDemux&)=delete;
    void close() {
        av_packet_free(&packet);
        avformat_close_input(&format);
        if (io) {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
    }
    bool is_picture() const { return packet->stream_index==video->index; }
    // FFmpeg returns the zeros that Media Composer leaves after the last picture as one more packet.
    bool is_padding() const {
        return padding && is_picture() && next_picture==picture.samples && uint64_t(packet->size)==padding &&
               std::all_of(packet->data,packet->data+packet->size,[](uint8_t byte) { return !byte; });
    }
    bool next() {
        do {
            av_packet_unref(packet);
            const auto status=av_read_frame(format,packet);
            if (status==AVERROR_EOF) return false;
            av_ok(status,"FFmpeg read MXF packet");
        } while (is_padding());
        require(!(packet->flags & AV_PKT_FLAG_CORRUPT) && packet->size>0,"FFmpeg reported a damaged MXF packet");
        if (is_picture()) {
            // Dependent pictures are shown in another order. independent_verify_mxf() compares each one's time.
            require(picture.coded || ((packet->flags & AV_PKT_FLAG_KEY) && packet->pts==int64_t(next_picture) && packet->dts==packet->pts),
                    "FFmpeg MXF picture flags or timing differ");
            ++next_picture;
        }
        return true;
    }
    bool next_picture_packet() {
        while (next()) if (is_picture()) return true;
        return false;
    }
    std::string timecode() const {
        const auto* tag=av_dict_get(format->metadata,"timecode",nullptr,0);
        if (!tag) tag=av_dict_get(video->metadata,"timecode",nullptr,0);
        return tag ? tag->value : "";
    }
};

// Every PCM byte outside the approved samples must match. The byte layers check the approved ones.
struct SoundCheck {
    std::vector<std::pair<uint64_t,uint64_t>> changed; // sample ranges in order, none touching another
    size_t width{};
    uint64_t position{};
    void add(uint64_t first,uint64_t end) {
        changed.emplace_back(first,end);
        std::ranges::sort(changed);
        std::vector<std::pair<uint64_t,uint64_t>> joined;
        for (const auto& range:changed) {
            if (joined.empty() || range.first>joined.back().second) joined.push_back(range);
            else joined.back().second=std::max(joined.back().second,range.second);
        }
        changed=std::move(joined);
    }
    void compare(const AVPacket& expected,const AVPacket& actual) {
        const auto end=position+size_t(expected.size)/width;
        const auto same=[&](uint64_t from,uint64_t to) {
            if (from<to) require(std::memcmp(expected.data+(from-position)*width,actual.data+(from-position)*width,size_t(to-from)*width)==0,
                                 "FFmpeg found changed sound outside the replaced samples.");
        };
        auto from=position;
        for (const auto& [first,last]:changed) {
            same(from,std::min(first,end));
            from=std::max(from,std::min(last,end));
        }
        same(from,end);
        position=end;
    }
};
}

void independent_verify_mxf(const Movie& master,const Movie& output,std::span<const PictureEdit> edits,std::span<const DecodeWindow> decode,
                            const std::vector<SoundChange>& changes,const Callbacks& callbacks) {
    const auto& picture=master.tracks[Video];
    MxfDemux m(master),o(output);
    require(m.format->nb_streams==o.format->nb_streams,"FFmpeg MXF stream count differs");
    same_color(*m.video->codecpar,*o.video->codecpar);
    require(m.timecode()==o.timecode(),"FFmpeg MXF timecode differs");
    std::vector<SoundCheck> sounds(m.format->nb_streams);
    for (const auto& change:changes) {
        const auto stream=size_t(m.sounds.at(change.track));
        const auto& p=*m.format->streams[stream]->codecpar;
        sounds[stream].width=size_t(p.ch_layout.nb_channels)*size_t(av_get_bits_per_sample(p.codec_id)/8);
        require(sounds[stream].width!=0,"FFmpeg MXF PCM description differs");
        sounds[stream].add(change.start,change.end);
    }
    // Two files of one size can still hold pictures of other lengths.
    const bool same_place=std::ranges::equal(picture.frames,output.tracks[Video].frames,[](Span a,Span b) {
        return a.offset==b.offset && a.size==b.size;
    });
    struct Fix {
        MxfDemux input;
        std::optional<NativeDecoder> decoder{};
        explicit Fix(const Movie& movie) : input(movie) {}
    };
    std::optional<Fix> fix;
    std::vector<mpeg2::StoredClock> clocks; // for the fix in hand
    std::optional<NativeDecoder> master_decoder,out_decoder;
    auto edit=edits.begin();
    auto window=decode.begin();
    uint64_t pictures=0;
    while (m.next()) {
        callbacks.check();
        constexpr auto misplaced="FFmpeg MXF packet order, timing or position differs";
        const auto timed=[&](const AVPacket& expected,int64_t later) {
            const auto shift=[&](int64_t time) { return time==AV_NOPTS_VALUE ? time : time+later; };
            require(o.packet->pts==shift(expected.pts) && o.packet->dts==shift(expected.dts) && o.packet->flags==expected.flags,misplaced);
        };
        require(o.next() && m.packet->stream_index==o.packet->stream_index && m.packet->duration==o.packet->duration &&
                (!same_place || m.packet->pos==o.packet->pos),misplaced);
        if (!m.is_picture()) timed(*m.packet,0);
        const auto same=[](const AVPacket& a,const AVPacket& b) {
            return a.size==b.size && std::memcmp(a.data,b.data,size_t(a.size))==0;
        };
        if (!m.is_picture()) {
            auto& sound=sounds[size_t(m.packet->stream_index)];
            if (sound.width) {
                require(m.packet->size==o.packet->size && size_t(m.packet->size)%sound.width==0,"FFmpeg MXF sound packet size differs");
                sound.compare(*m.packet,*o.packet);
            } else require(same(*m.packet,*o.packet),"An untouched MXF track differs from the master.");
            continue;
        }
        const auto i=pictures++;
        const bool replaces=edit!=edits.end() && edit->stored.uses_donor(i);
        if (replaces && !fix) {
            fix.emplace(*edit->donor);
            clocks=picture.picture.codec==PictureCodec::Mpeg2 ? mpeg2::new_clocks(picture,*edit) : std::vector<mpeg2::StoredClock>{};
            same_color(*m.video->codecpar,*fix->input.video->codecpar);
            for (uint64_t skipped=0;skipped<edit->stored.donor_first;++skipped) {
                callbacks.check();
                require(fix->input.next_picture_packet(),"FFmpeg found too few pictures in the fix");
            }
        }
        if (replaces) require(fix->input.next_picture_packet(),"FFmpeg found too few pictures in the fix");
        const auto& reference=replaces ? fix->input : m;
        timed(*reference.packet,replaces ? int64_t(edit->stored.first)-int64_t(edit->stored.donor_first) : 0);
        if (replaces && !clocks.empty()) {
            const auto& clock=clocks.at(size_t(i-edit->stored.first));
            require(clock.at+clock.value.size()<=size_t(reference.packet->size),"FFmpeg found another picture length in the fix");
            av_ok(av_packet_make_writable(reference.packet),"copy FFmpeg packet");
            std::ranges::copy(clock.value,reference.packet->data+clock.at);
        }
        if (!same(*reference.packet,*o.packet))
            throw std::runtime_error("compressed MXF picture bytes differ at frame "+std::to_string(i));
        check_color_model(*o.packet,picture.picture,i);
        callbacks.update(HOTSPLICE_VERIFYING,pictures,picture.samples);
        while (window!=decode.end() && window->end<=i) ++window;
        if (window!=decode.end() && i>=window->first) {
            auto& decoder=replaces ? fix->decoder : master_decoder;
            if (!decoder) decoder.emplace(picture,*reference.video->codecpar,4);
            if (!out_decoder) out_decoder.emplace(picture,*o.video->codecpar,4);
            decoder->decode(reference.packet);
            out_decoder->decode(o.packet);
            compare_frames(*decoder->frame,*out_decoder->frame,i);
        }
        if (replaces && i+1==edit->stored.end) {
            if (fix->decoder) fix->decoder->end();
            fix.reset();
            ++edit;
        }
    }
    require(!o.next() && pictures==picture.samples && edit==edits.end(),"FFmpeg found a different number of MXF pictures");
    for (const auto& sound:sounds)
        require(sound.changed.empty() || sound.position>=sound.changed.back().second,"FFmpeg found too few samples in an edited MXF track");
    if (master_decoder) master_decoder->end();
    if (out_decoder) out_decoder->end();
}
#endif

// Read each picture by its place in the file. The checked decoder refuses a picture that doesn't match its track.
struct PictureSampler::Reader {
    const Movie& movie;
    const Track& track;
    std::optional<Demux> mov;
#ifdef HOTSPLICE_MXF_WRITE
    std::optional<MxfDemux> mxf;
#endif
    const AVCodecParameters* parameters=nullptr;
    std::optional<NativeDecoder> decoder;
    std::unique_ptr<AVPacket,void(*)(AVPacket*)> packet{av_packet_alloc(),[](AVPacket* p) { av_packet_free(&p); }};

    explicit Reader(const Movie& source) : movie(source),track(source.tracks[Video]) {
        require(packet!=nullptr,"allocate FFmpeg packet");
#ifdef HOTSPLICE_MXF_WRITE
        if (movie.mxf) parameters=mxf.emplace(movie).video->codecpar;
#endif
        if (!parameters) parameters=mov.emplace(movie,Video).stream->codecpar;
    }
};

PictureSampler::PictureSampler(const Movie& movie) : reader(std::make_unique<Reader>(movie)) {}
PictureSampler::~PictureSampler()=default;

PictureSample PictureSampler::sample(uint64_t frame,const Callbacks& callbacks) {
    callbacks.check();
    auto& packet=reader->packet;
    auto& decoder=reader->decoder;
    const auto bytes=reader->track.frames.at(frame);
    av_packet_unref(packet.get());
    av_ok(av_new_packet(packet.get(),int(bytes.size)),"allocate FFmpeg packet");
    reader->movie.file.read(bytes.offset,packet->data,bytes.size);
    packet->pts=packet->dts=int64_t(frame);
    packet->flags|=AV_PKT_FLAG_KEY;
    if (!decoder) decoder.emplace(reader->track,*reader->parameters,4);
    try {
        decoder->decode(packet.get());
    } catch (const std::runtime_error&) {
        decoder.reset(); // An error can leave the decoder unusable.
        return {};
    }
    const auto& picture=*decoder->frame;
    const auto* format=av_pix_fmt_desc_get(static_cast<AVPixelFormat>(picture.format));
    return format->comp[0].depth==8 ? summarize<uint8_t>(picture,*format) : summarize<uint16_t>(picture,*format);
}
}
