// SPDX-License-Identifier: GPL-3.0-only
#include "audio.hpp"
#include "engine.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <mutex>
#include <ebur128.h>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

extern "C" {
#include <libavutil/mathematics.h>
}

namespace patch {
namespace {
constexpr size_t block_bytes=1024*1024;

int64_t pcm_integer(const uint8_t* bytes,const PcmFormat& format) {
    uint32_t value=0;
    const auto width=format.sample_bytes();
    for (unsigned i=0;i<width;++i)
        value=(value<<8)|bytes[format.big_endian ? i : width-1-i];
    const auto sign=uint64_t{1}<<(format.bits-1);
    return value&sign ? int64_t(value)-int64_t(sign*2) : int64_t(value);
}

void put_pcm_integer(uint8_t* bytes,int64_t value,const PcmFormat& format) {
    const auto width=format.sample_bytes();
    for (unsigned i=0;i<width;++i)
        bytes[format.big_endian ? width-1-i : i]=uint8_t(uint64_t(value)>>(i*8));
}

int64_t fade_word(int64_t master,int64_t donor,int64_t weight,int64_t divisor) {
    const auto numerator=master*(divisor-weight)+donor*weight;
    auto rounded=numerator/divisor;
    const auto remainder=std::abs(numerator%divisor);
    if (2*remainder>divisor || (2*remainder==divisor && rounded%2)) rounded+=numerator<0 ? -1 : 1;
    return rounded;
}

int64_t oracle_fade_word(int64_t master,int64_t donor,uint64_t weight,uint64_t divisor) {
    const auto direction=donor<master ? -1 : 1;
    const auto product=uint64_t(std::abs(donor-master))*weight;
    auto value=master+direction*int64_t(product/divisor);
    const auto twice_remainder=2*(product%divisor);
    if (twice_remainder>divisor || (twice_remainder==divisor && value%2)) value+=direction;
    return value;
}

// libebur128 1.2.6 initializes process-wide tables when creating a meter.
std::mutex meter_library;

int loudness_channel(std::string_view label) {
    constexpr std::pair<std::string_view,int> channels[]{
        {"L",EBUR128_LEFT},{"R",EBUR128_RIGHT},{"C",EBUR128_CENTER},{"LFE",EBUR128_UNUSED},
        {"Ls",EBUR128_LEFT_SURROUND},{"Rs",EBUR128_RIGHT_SURROUND},
        {"Lrs",EBUR128_Mp135},{"Rrs",EBUR128_Mm135},{"Lc",EBUR128_MpSC},{"Rc",EBUR128_MmSC},
        {"Cs",EBUR128_Mp180},
    };
    for (const auto& [name,channel]:channels) {
        if (label==name) return channel;
    }
    return -1;
}

class ProgrammeMeter {
public:
    explicit ProgrammeMeter(const PcmFormat& format) : pcm(format) {
        if (pcm.rate<8000 || pcm.rate>384000) {
            rate_supported=false;
            return;
        }
        std::lock_guard lock(meter_library);
        state=ebur128_init(pcm.channels,pcm.rate,EBUR128_MODE_I|EBUR128_MODE_TRUE_PEAK);
        if (!state) return;
        layout=pcm.labels.size()==pcm.channels;
        std::set<int> used;
        for (unsigned i=0;i<pcm.channels;++i) {
            const auto label=i<pcm.labels.size() ? loudness_channel(pcm.labels[i]) : -1;
            if (label<0 || !used.insert(label).second) layout=false;
            if (ebur128_set_channel(state,i,std::max(label,0))!=EBUR128_SUCCESS) failed=true;
        }
    }
    ~ProgrammeMeter() { if (state) ebur128_destroy(&state); }
    ProgrammeMeter(const ProgrammeMeter&)=delete;
    ProgrammeMeter& operator=(const ProgrammeMeter&)=delete;

    void add(const Bytes& block,size_t frames) {
        if (!state || failed) return;
        const auto word=pcm.sample_bytes();
        const double scale=double(uint64_t{1}<<(pcm.bits-1));
        normalized.resize(frames*pcm.channels);
        for (size_t i=0;i<normalized.size();++i) normalized[i]=double(pcm_integer(block.data()+i*word,pcm))/scale;
        std::lock_guard lock(meter_library);
        failed=ebur128_add_frames_double(state,normalized.data(),frames)!=EBUR128_SUCCESS;
    }

    PcmLevels results(uint64_t frames) const {
        PcmLevels out;
        if (!state || failed) {
            out.loudness_status=rate_supported ? "meter_unavailable" : "unsupported_rate";
            return out;
        }
        std::lock_guard lock(meter_library);
        for (unsigned i=0;i<pcm.channels;++i) {
            double peak{};
            if (ebur128_true_peak(state,i,&peak)!=EBUR128_SUCCESS || !std::isfinite(peak)) {
                out.loudness_status="meter_unavailable";
                out.peak_dbtp.clear();
                return out;
            }
            std::optional<double> db;
            if (peak>0) db=20*std::log10(peak);
            out.peak_dbtp.push_back(db);
        }
        double lufs{};
        if (!layout) out.loudness_status="layout_unknown";
        else if (frames*5<2ull*pcm.rate) out.loudness_status="under_400_ms";
        else if (ebur128_loudness_global(state,&lufs)!=EBUR128_SUCCESS) out.loudness_status="meter_unavailable";
        else if (!std::isfinite(lufs)) out.loudness_status="below_gate";
        else {
            out.loudness_status="measured";
            out.loudness_lufs=lufs;
        }
        return out;
    }

private:
    const PcmFormat& pcm;
    ebur128_state* state{};
    bool failed{},layout{},rate_supported{true};
    std::vector<double> normalized;
};

std::vector<const Track*> audio_tracks(const Movie& movie) {
    std::vector<const Track*> tracks;
    for (const auto index:movie.track_order) {
        const auto& track=movie.tracks[index];
        if (track.audio_handler) tracks.push_back(&track);
    }
    return tracks;
}

uint64_t presented_samples(const Movie& movie,const Track& track) {
    if (!track.media_edit) return track.samples;
    const auto whole=track.display_duration/movie.movie_scale*track.scale;
    const auto partial=(track.display_duration%movie.movie_scale)*track.scale/movie.movie_scale;
    return std::min<uint64_t>(track.visible_samples(),whole+partial);
}

uint64_t checked_presentation(const Movie& movie,const Track& track) {
    const auto stored=track.samples-track.media_start;
    if (!track.media_edit) return stored;
    const auto display=av_rescale_rnd(int64_t(track.display_duration),track.scale,movie.movie_scale,AV_ROUND_DOWN);
    require(display>=0,"The displayed PCM duration exceeds the verification range.");
    return std::min(stored,uint64_t(display));
}

std::string describe_layout(const PcmFormat& format) {
    std::string labels;
    for (const auto label:format.labels) {
        if (!labels.empty()) labels+='/';
        labels+=label;
    }
    return labels.empty() ? std::to_string(format.channels)+" unlabelled channels" : labels;
}

std::string layout_guidance(const PcmFormat& target,const PcmFormat& source,unsigned target_track,unsigned source_track) {
    auto message="Master layout "+describe_layout(target)+". Donor layout "+describe_layout(source)+".";
    const auto generic=message+" Use -map-a to select the matching channel slots explicitly.";
    if (target.labels.empty() || target.labels.size()!=source.labels.size()) return generic;
    std::vector<size_t> source_slots;
    for (const auto label:target.labels) {
        const auto slot=std::find(source.labels.begin(),source.labels.end(),label);
        if (slot==source.labels.end()) return generic;
        const auto index=size_t(slot-source.labels.begin());
        if (std::find(source_slots.begin(),source_slots.end(),index)!=source_slots.end()) return generic;
        source_slots.push_back(index);
    }
    const auto channels=[](unsigned track,size_t first,size_t end) {
        auto endpoint=std::to_string(track+1)+"."+std::to_string(first+1);
        if (first!=end) endpoint+="-"+std::to_string(end+1);
        return endpoint;
    };
    message+=" Use";
    for (size_t i=0;i<source_slots.size();) {
        auto end=i;
        while (end+1<source_slots.size() && source_slots[end+1]==source_slots[end]+1) ++end;
        message+=" -map-a "+channels(target_track,i,end)+"="+channels(source_track,source_slots[i],source_slots[end]);
        i=end+1;
    }
    return message+".";
}

unsigned parse_ordinal(std::string_view text) {
    unsigned ordinal{};
    const auto result=std::from_chars(text.data(),text.data()+text.size(),ordinal);
    if (result.ec!=std::errc{} || result.ptr!=text.data()+text.size() || !ordinal)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Track and channel numbers start at 1. Use a map such as 1.2=1.1.");
    return ordinal-1;
}

struct Endpoint {
    unsigned track{};
    std::optional<unsigned> first,last;
};

Endpoint endpoint(std::string_view text) {
    const auto dot=text.find('.');
    Endpoint result{parse_ordinal(text.substr(0,dot)),{}, {}};
    if (dot==text.npos) return result;
    text.remove_prefix(dot+1);
    const auto dash=text.find('-');
    result.first=parse_ordinal(text.substr(0,dash));
    result.last=dash==text.npos ? result.first : parse_ordinal(text.substr(dash+1));
    if (*result.first>*result.last)
        throw Failure(HOTSPLICE_INVALID_ARGUMENT,"List channel ranges from lowest to highest.");
    return result;
}

std::vector<std::pair<Endpoint,Endpoint>> parse_map(std::string_view mapping) {
    require(!mapping.ends_with(','),"Every -map-a entry must name a source and destination.");
    std::vector<std::pair<Endpoint,Endpoint>> result;
    while (!mapping.empty()) {
        const auto separator=mapping.find(',');
        const auto spec=mapping.substr(0,separator);
        const auto equals=spec.find('=');
        if (equals==spec.npos) throw Failure(HOTSPLICE_INVALID_ARGUMENT,"Use destination=source for every -map-a route.");
        result.emplace_back(endpoint(spec.substr(0,equals)),endpoint(spec.substr(equals+1)));
        if (separator==mapping.npos) break;
        mapping.remove_prefix(separator+1);
    }
    return result;
}

void read_movie_samples(const File& file,const Track& track,uint64_t first,uint64_t count,Bytes& buffer) {
    const auto bytes=track.pcm.frame_bytes();
    auto chunk=std::upper_bound(track.chunks.begin(),track.chunks.end(),first,
                                [](uint64_t sample,const Chunk& item) { return sample<item.first; });
    require(chunk!=track.chunks.begin(),"The source audio chunk is missing.");
    --chunk;
    size_t offset=0;
    while (count) {
        require(chunk!=track.chunks.end() && first>=chunk->first && first-chunk->first<chunk->count,
                "The source audio track does not cover the selected samples.");
        const auto skip=first-chunk->first;
        const auto take=std::min<uint64_t>(count,chunk->count-skip);
        file.read(chunk->bytes.offset+skip*bytes,buffer.data()+offset,take*bytes);
        offset+=take*bytes;
        first+=take;
        count-=take;
        ++chunk;
    }
}
}

const PcmFormat& AudioSplice::donor_format(unsigned track) const {
    return wave ? wave->pcm : donor_tracks.at(track)->pcm;
}

AudioSplice::AudioSplice(const Movie& input,const File& source,const AudioSelection& selection)
    : master(input),donor(source),master_tracks(audio_tracks(master)) {
    require(!master.file.initial.same_file(donor.initial),"Choose a separate audio donor file.");
    if (is_wave(donor)) wave.emplace(donor);
    else {
        donor_movie.emplace(donor,MovieUse::AudioDonor);
        donor_tracks=audio_tracks(*donor_movie);
    }
    const auto donor_count=wave ? 1u : donor_tracks.size();
    require(!master_tracks.empty(),"The master has no audio tracks to patch.");
    auto mapping=selection.routes;
    if (mapping.empty()) {
        if (master_tracks.size()!=1 || donor_count!=1) {
            std::string message="Choose which audio tracks to replace.";
            const auto add_layout=[&](std::string_view role,size_t i,const PcmFormat& format) {
                message+=" "+std::string(role)+" track "+std::to_string(i+1)+": ";
                message+=format.channels ? describe_layout(format) : "not supported PCM";
                message+='.';
            };
            for (size_t i=0;i<master_tracks.size();++i) add_layout("Master",i,master_tracks[i]->pcm);
            for (size_t i=0;i<donor_count;++i) add_layout("Donor",i,donor_format(unsigned(i)));
            throw std::runtime_error(message+" Use -map-a to choose a destination and source.");
        }
        mapping="1=1";
    }
    std::map<unsigned,std::vector<AudioRoute>> selected;
    std::set<std::pair<unsigned,unsigned>> outputs,inputs;
    for (const auto& [destination,source_endpoint]:parse_map(mapping)) {
        require(destination.track<master_tracks.size() && source_endpoint.track<donor_count,
                "An audio map names a track that is absent. Run describe to check the track numbers.");
        const auto& source_pcm=donor_format(source_endpoint.track);
        const auto& destination_pcm=master_tracks[destination.track]->pcm;
        require(source_pcm.channels && destination_pcm.channels,"Use linear PCM for both tracks in an audio map.");
        require(destination_pcm.rate==source_pcm.rate && destination_pcm.bits==source_pcm.bits &&
                destination_pcm.floating==source_pcm.floating,
                "The audio sample formats differ. Export the donor at the master's sample rate and bit depth.");
        if (!destination.first && !source_endpoint.first &&
            (source_pcm.labels.empty() || source_pcm.labels!=destination_pcm.labels))
            throw std::runtime_error(layout_guidance(destination_pcm,source_pcm,destination.track,source_endpoint.track));
        const auto out_first=destination.first.value_or(0),out_last=destination.last.value_or(destination_pcm.channels-1);
        const auto in_first=source_endpoint.first.value_or(0),in_last=source_endpoint.last.value_or(source_pcm.channels-1);
        require(out_last<destination_pcm.channels && in_last<source_pcm.channels && out_last-out_first==in_last-in_first,
                "An audio map has unequal ranges or names a missing channel. Check the physical channel slots.");
        auto& routes=selected[destination.track];
        for (unsigned channel=0;channel<=out_last-out_first;++channel) {
            require(outputs.emplace(destination.track,out_first+channel).second &&
                    inputs.emplace(source_endpoint.track,in_first+channel).second,
                    "An audio map uses a channel twice. Choose one source and destination for each route.");
            routes.push_back({out_first+channel,source_endpoint.track,in_first+channel});
        }
    }

    const auto& picture=master.tracks[Video];
    for (auto& [index,routes]:selected) {
        const auto& track=*master_tracks[index];
        const auto available_master=presented_samples(master,track);
        require(!track.media_start,"The selected master audio track has a leading edit. Export the aligned PCM track first.");
        auto start=selection.start_sample.value_or(0);
        if (selection.start_picture)
            start=audio_sample_boundary(*selection.start_picture,picture.delta,picture.scale,track.pcm.rate);
        if (selection.start_at_bext) {
            const auto& timecode=master.tracks[Timecode];
            require(wave && wave->time_reference && master.linked_timecode && master.timecode_frames &&
                    matches_picture_clock(picture,timecode),
                    "BWF placement requires a time reference and matching master picture timecode.");
            const auto origin=audio_sample_boundary(master.timecode,picture.delta,picture.scale,track.pcm.rate);
            require(*wave->time_reference>=origin,"The Broadcast WAVE starts before the master.");
            start=*wave->time_reference-origin;
            const AVRational samples{1,int(track.pcm.rate)};
            require(start<available_master &&
                    av_compare_ts(int64_t(start),samples,int64_t(timecode.duration),{1,int(timecode.scale)})<0 &&
                    start<audio_sample_boundary(master.timecode_frames,picture.delta,picture.scale,track.pcm.rate),
                    "The Broadcast WAVE starts outside the linked clock. Specify a zero-based sample with -at-sample.");
        }
        uint64_t length=selection.length;
        for (const auto& route:routes) {
            if (!wave) require(!donor_tracks[route.donor_track]->media_start,
                               "A selected donor track has a leading edit. Export clean PCM starting at the patch.");
            const uint64_t samples=wave ? wave->samples : presented_samples(*donor_movie,*donor_tracks[route.donor_track]);
            require(selection.donor_start<samples,"The donor start falls beyond its displayed audio. Choose an earlier -from-sample.");
            const auto available=samples-selection.donor_start;
            if (!selection.length) {
                require(!length || length==available,"The mapped donor tracks have different lengths. Set -samples explicitly.");
                length=available;
            }
            require(length<=available,"The patch runs beyond the donor's displayed audio. Reduce the sample count or export a longer donor.");
        }
        require(start<available_master && length<=available_master-start,
                "The patch runs beyond the master's displayed audio. Choose an earlier start or use fewer samples.");
        if (!selection.start_sample && !selection.start_picture && !selection.start_at_bext)
            require(start==0 && length==available_master && !selection.donor_start,
                    "Whole-track replacement requires equal durations. Use -at-sample for a shorter patch.");
        std::sort(routes.begin(),routes.end(),[](const AudioRoute& a,const AudioRoute& b) {
            return a.donor_track<b.donor_track;
        });
        const auto edit_index=edits.size();
        const auto fade_in=start ? selection.fade : 0;
        const auto fade_out=start+length<available_master ? selection.fade : 0;
        if (selection.fade) {
            require(!track.pcm.floating,"Fades require integer PCM. Use a hard cut for float PCM.");
            require(fade_in || fade_out,"This replacement has no internal cut to fade.");
            const auto ramps=unsigned(fade_in!=0)+unsigned(fade_out!=0);
            require(selection.fade<=length/ramps,"The fade is too long for this patch. Use fewer fade samples.");
        }
        edits.push_back({index,start,start+length,selection.donor_start,std::move(routes),fade_in,fade_out});
        for (const auto& chunk:track.chunks) {
            const auto first=std::max<uint64_t>(start,chunk.first);
            const auto end=std::min(start+length,uint64_t(chunk.first)+chunk.count);
            const auto width=track.pcm.frame_bytes();
            if (first<end) windows.push_back({{chunk.bytes.offset+(first-chunk.first)*width,(end-first)*width},first,edit_index});
        }
    }
    std::sort(windows.begin(),windows.end(),[](const Window& a,const Window& b) { return a.bytes.offset<b.bytes.offset; });
}

void AudioSplice::read_donor(unsigned track,uint64_t first,uint64_t count,Bytes& buffer) const {
    const auto width=donor_format(track).frame_bytes();
    if (wave) donor.read(wave->data.offset+first*width,buffer.data(),count*width);
    else read_movie_samples(donor,*donor_tracks[track],first,count,buffer);
}

void AudioSplice::mix_block(AudioEdit& edit,uint64_t sample_index,uint64_t count,
                            uint8_t* block,Bytes& donor_data) const {
    const auto& pcm=master_tracks[edit.master_track]->pcm;
    const auto dst_width=pcm.frame_bytes(),word=pcm.sample_bytes();
    const auto donor_first=edit.donor_start+sample_index-edit.start;
    std::optional<unsigned> current_donor;
    for (const auto& route:edit.routes) {
        const auto& input=donor_format(route.donor_track);
        if (current_donor!=route.donor_track) {
            read_donor(route.donor_track,donor_first,count,donor_data);
            current_donor=route.donor_track;
        }
        const auto width=input.frame_bytes();
        const bool swap=input.big_endian!=pcm.big_endian;
        for (uint64_t i=0;i<count;++i) {
            const auto* source=donor_data.data()+i*width+route.donor_channel*word;
            auto* destination=block+i*dst_width+route.master_channel*word;
            const auto sample=sample_index+i;
            const auto from_start=sample-edit.start,from_end=edit.end-1-sample;
            if (from_start<edit.fade_in || from_end<edit.fade_out) {
                const bool entry=from_start<edit.fade_in;
                const auto master_word=pcm_integer(destination,pcm),donor_word=pcm_integer(source,input);
                const auto mixed=fade_word(master_word,donor_word,int64_t(entry ? from_start : from_end),
                                           int64_t((entry ? edit.fade_in : edit.fade_out)-1));
                edit.changed_from_master+=mixed!=master_word;
                edit.changed_from_donor+=mixed!=donor_word;
                put_pcm_integer(destination,mixed,pcm);
            } else if (swap) std::reverse_copy(source,source+word,destination);
            else std::copy_n(source,word,destination);
        }
    }
}

void AudioSplice::write(const std::function<void(const Bytes&,size_t)>& emit,const Callbacks& callbacks) {
    Bytes block(block_bytes),donor_data(block_bytes);
    uint64_t position=0;
    auto unchanged=[&](uint64_t end) {
        while (position<end) {
            callbacks.check();
            const auto count=std::min<uint64_t>(end-position,block.size());
            master.file.read(position,block.data(),count);
            emit(block,count);
            position+=count;
            callbacks.update(HOTSPLICE_WRITING,position,master.file.size());
        }
    };
    for (const auto& window:windows) {
        unchanged(window.bytes.offset);
        auto& edit=edits[window.edit];
        const auto& pcm=master_tracks[edit.master_track]->pcm;
        const auto dst_width=pcm.frame_bytes();
        uint64_t frames=window.bytes.size/dst_width;
        auto sample_index=window.first;
        while (frames) {
            callbacks.check();
            const auto count=std::min<uint64_t>(frames,block_bytes/128);
            const auto used=count*dst_width;
            master.file.read(position,block.data(),used);
            mix_block(edit,sample_index,count,block.data(),donor_data);
            emit(block,used);
            position+=used;
            frames-=count;
            sample_index+=count;
            callbacks.update(HOTSPLICE_WRITING,position,master.file.size());
        }
    }
    unchanged(master.file.size());
}

std::vector<FadeLevels> AudioSplice::measure_fades(const File* candidate,const Callbacks& callbacks) {
    std::vector<FadeLevels> levels;
    for (auto& edit:edits) {
        const auto& track=*master_tracks[edit.master_track];
        const auto width=track.pcm.frame_bytes();
        const auto frames=presented_samples(master,track);
        ProgrammeMeter original(track.pcm),corrected(track.pcm);
        constexpr uint64_t block_frames=4096;
        Bytes before(block_frames*width),after(before.size());
        Bytes donor_data(candidate ? 0 : block_frames*128);
        for (uint64_t pos=0;pos<frames;) {
            callbacks.check();
            const auto count=std::min(block_frames,frames-pos);
            read_movie_samples(master.file,track,pos,count,before);
            original.add(before,size_t(count));
            if (candidate) {
                // Audio writes preserve the metadata and every original chunk location.
                read_movie_samples(*candidate,track,pos,count,after);
            } else {
                std::copy_n(before.data(),count*width,after.data());
                const auto start=std::max(pos,edit.start);
                const auto end=std::min(pos+count,edit.end);
                if (start<end) mix_block(edit,start,end-start,after.data()+(start-pos)*width,donor_data);
            }
            corrected.add(after,size_t(count));
            pos+=count;
        }
        levels.push_back({frames,original.results(frames),corrected.results(frames)});
    }
    return levels;
}

void AudioSplice::verify(const File& output,const AudioSelection& requested,const Callbacks& callbacks) const {
    require(output.size()==master.file.size(),"The audio patch changed the movie size.");
    require(!output.initial.same_file(master.file.initial) && !output.initial.same_file(donor.initial),
            "The audio output aliases an input file.");
    Bytes original(block_bytes),candidate(block_bytes);
    uint64_t position=0;
    auto compare_unchanged=[&](uint64_t end) {
        while (position<end) {
            callbacks.check();
            const auto count=std::min<uint64_t>(end-position,block_bytes);
            master.file.read(position,original.data(),count);
            output.read(position,candidate.data(),count);
            require(std::memcmp(original.data(),candidate.data(),count)==0,
                    "Bytes outside the mapped audio range differ from the master.");
            position+=count;
            callbacks.update(HOTSPLICE_VERIFYING,position,output.size());
        }
    };
    struct Expected {
        unsigned master_track;
        const std::vector<AudioRoute>* routes;
        uint64_t offset,first,end,donor_first,edit_start,edit_end,track_end;
    };
    std::map<unsigned,std::vector<AudioRoute>> routes;
    for (const auto& [target,source]:parse_map(requested.routes.empty() ? "1=1" : requested.routes)) {
        const auto channels=master_tracks.at(target.track)->pcm.channels;
        for (unsigned channel=0;channel<channels;++channel) {
            const auto first=target.first.value_or(0);
            if (channel>=first && channel<=target.last.value_or(channels-1))
                routes[target.track].push_back({channel,source.track,source.first.value_or(0)+channel-first});
        }
    }
    std::vector<Expected> expected;
    const auto& picture=master.tracks[Video];
    for (const auto& [index,channels]:routes) {
        const auto& track=*master_tracks[index];
        const auto sample_at=[&](uint64_t frame) {
            const auto sample=av_rescale_rnd(int64_t(frame),int64_t(picture.delta)*track.pcm.rate,
                                             picture.scale,AV_ROUND_NEAR_INF);
            require(sample>=0,"The requested audio position exceeds the verification range.");
            return uint64_t(sample);
        };
        auto start=requested.start_sample.value_or(0);
        if (requested.start_picture) start=sample_at(*requested.start_picture);
        if (requested.start_at_bext) {
            const auto origin=sample_at(master.timecode);
            require(*wave->time_reference>=origin,"The expected Broadcast WAVE position starts before the master.");
            start=*wave->time_reference-origin;
        }
        const auto donor_track=channels.front().donor_track;
        const auto samples=wave ? wave->data.size/wave->pcm.frame_bytes() :
                                  checked_presentation(*donor_movie,*donor_tracks[donor_track]);
        require(requested.donor_start<samples,"The expected donor start is outside its displayed audio.");
        const auto length=requested.length ? requested.length : samples-requested.donor_start;
        for (const auto& route:channels) {
            const auto available=wave ? samples : checked_presentation(*donor_movie,*donor_tracks[route.donor_track]);
            require(requested.donor_start<available && length<=available-requested.donor_start,
                    "The expected donor range exceeds its displayed audio.");
        }
        const auto available_master=checked_presentation(master,track);
        require(start<available_master && length<=available_master-start,
                "The expected audio range exceeds the master's displayed audio.");
        const auto stop=start+length;
        for (const auto& chunk:track.chunks) {
            const auto chunk_end=uint64_t(chunk.first)+chunk.count;
            if (chunk_end<=start || chunk.first>=stop) continue;
            const auto first=std::max<uint64_t>(chunk.first,start);
            expected.push_back({index,&channels,chunk.bytes.offset+(first-chunk.first)*track.pcm.frame_bytes(),
                                first,std::min(chunk_end,stop),requested.donor_start+first-start,start,stop,available_master});
        }
    }
    std::sort(expected.begin(),expected.end(),[](const Expected& a,const Expected& b) { return a.offset<b.offset; });
    for (const auto& region:expected) {
        require(position<=region.offset,"The expected audio regions overlap.");
        compare_unchanged(region.offset);
        const auto& pcm=master_tracks[region.master_track]->pcm;
        const auto width=pcm.frame_bytes(),word=pcm.sample_bytes();
        std::array<const AudioRoute*,32> channels{};
        for (const auto& route:*region.routes) channels[route.master_channel]=&route;
        std::map<unsigned,Bytes> input_blocks;
        auto first=region.first;
        while (first<region.end) {
            callbacks.check();
            const auto donor_first=region.donor_first+(first-region.first);
            const auto frames=std::min<uint64_t>(region.end-first,4096);
            for (const auto& route:*region.routes) {
                auto [entry,new_track]=input_blocks.try_emplace(route.donor_track);
                if (new_track) entry->second.resize(4096*donor_format(route.donor_track).frame_bytes());
            }
            for (auto& [track,buffer]:input_blocks) read_donor(track,donor_first,frames,buffer);
            const auto count=frames*width;
            master.file.read(position,original.data(),count);
            output.read(position,candidate.data(),count);
            for (uint64_t i=0;i<frames;++i) {
                for (unsigned channel=0;channel<pcm.channels;++channel) {
                    const auto at=i*width+channel*word;
                    const auto* route=channels[channel];
                    const uint8_t* value=original.data()+at;
                    bool reverse=false;
                    if (route) {
                        const auto& source=donor_format(route->donor_track);
                        value=input_blocks.at(route->donor_track).data()+i*source.frame_bytes()+route->donor_channel*word;
                        const auto sample=first+i;
                        const auto entry=sample-region.edit_start;
                        const auto exit=region.edit_end-1-sample;
                        const auto weight=std::min(region.edit_start ? entry : requested.fade,
                                                   region.edit_end<region.track_end ? exit : requested.fade);
                        if (weight<requested.fade) {
                            const auto blended=oracle_fade_word(pcm_integer(original.data()+at,pcm),
                                                                pcm_integer(value,source),weight,requested.fade-1);
                            require(pcm_integer(candidate.data()+at,pcm)==blended,"A processed fade sample differs from the requested blend.");
                            continue;
                        }
                        reverse=source.big_endian!=pcm.big_endian;
                    }
                    for (unsigned byte=0;byte<word;++byte) {
                        if (candidate[at+byte]!=value[reverse ? word-byte-1 : byte])
                            throw std::runtime_error("Audio differs at track "+std::to_string(region.master_track+1)+
                                ", channel "+std::to_string(channel+1)+", sample "+std::to_string(first+i)+".");
                    }
                }
            }
            first+=frames;
            position+=count;
            callbacks.update(HOTSPLICE_VERIFYING,position,output.size());
        }
    }
    compare_unchanged(master.file.size());
    master.file.unchanged();
    donor.unchanged();
    output.unchanged();
}
}
