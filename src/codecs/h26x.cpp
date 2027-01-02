// SPDX-License-Identifier: GPL-3.0-only
#include "h26x.hpp"
#include "../engine.hpp"
#include <algorithm>
#include <limits>
#include <numeric>

namespace patch::h26x {
namespace {
const Atom* find(const std::vector<Atom>& list,std::string_view type) {
    const auto found=std::find_if(list.begin(),list.end(),[&](const Atom& atom) { return atom.type==type; });
    return found==list.end() ? nullptr : &*found;
}

uint32_t rows(const Bytes& data,size_t width,const char* table) {
    const auto count=u32(data,4);
    require(count && data.size()==8+uint64_t(count)*width,std::string("The picture ")+table+" table is invalid.");
    return count;
}

void read_offsets(const Atom& atom,Track& track,Stream& stream,bool quicktime) {
    const auto& data=atom.data;
    const auto version=u32(data,0);
    require(version==0 || version==0x01000000,"The picture display time table is unsupported.");
    const auto count=rows(data,8,"display time");
    // QuickTime has always stored signed values here, whatever the version says.
    stream.signed_offsets=quicktime || version;
    stream.offsets.clear();
    stream.offsets.reserve(track.samples);
    for (uint32_t i=0;i<count;++i) {
        const auto run=u32(data,8+size_t(i)*8),stored=u32(data,12+size_t(i)*8);
        const int64_t offset=stream.signed_offsets ? int64_t(int32_t(stored)) : int64_t(stored);
        require(run && run<=track.samples-stream.offsets.size() && offset<=INT32_MAX,"The picture display time table is invalid.");
        stream.offsets.insert(stream.offsets.end(),run,offset);
    }
    require(stream.offsets.size()==track.samples,"The picture display time table does not cover every picture.");
}

void read_sync(const Atom& atom,const Track& track,Stream& stream) {
    require(!u32(atom.data,0),"The keyframe table is unsupported.");
    const auto count=rows(atom.data,4,"keyframe");
    stream.has_sync=true;
    stream.sync.assign(track.samples,false);
    uint32_t previous=0;
    for (uint32_t i=0;i<count;++i) {
        const auto number=u32(atom.data,8+size_t(i)*4);
        require(number>previous && number<=track.samples,"The keyframe table is invalid.");
        stream.sync[number-1]=true;
        previous=number;
    }
}

void read_sync_groups(const Atom& descriptions,const Atom& membership,const Track& track,Stream& stream) {
    const auto& d=descriptions.data;
    const auto& m=membership.data;
    constexpr uint32_t sync=0x73796e63;
    require(stream.syntax.name=="H.265" && u32(d,0)==0x01000000 && u32(d,4)==sync &&
            u32(d,8)==1 && u32(m,0)==0 && u32(m,4)==sync,
            "The picture sample groups use an unsupported format.");
    const auto count=u32(d,12);
    require(count && count<=6 && d.size()==16+count,"The H.265 sync group is invalid.");
    std::array<bool,22> seen{};
    for (auto type:std::span(d).subspan(16)) {
        require(type>=16 && type<=21 && !seen[type],"The H.265 sync group has an invalid keyframe type.");
        seen[type]=true;
    }
    const auto runs=u32(m,8);
    require(runs && m.size()==12+uint64_t(runs)*8,"The H.265 sync group has an invalid sample table.");
    stream.sync_types.reserve(track.samples);
    for (uint32_t i=0;i<runs;++i) {
        const auto run=u32(m,12+size_t(i)*8), group=u32(m,16+size_t(i)*8);
        require(run && run<=track.samples-stream.sync_types.size() && group<=count,
                "The H.265 sync group has an invalid sample table.");
        stream.sync_types.insert(stream.sync_types.end(),run,group ? d[15+group] : 0);
    }
    require(stream.sync_types.size()==track.samples,"The H.265 sync group does not cover every picture.");
}

void read_offset_limits(const Atom& atom,Stream& stream) {
    require(atom.data.size()==24 && !u32(atom.data,0),"The picture display limits are unsupported.");
    stream.offset_limits=std::pair<int64_t,int64_t>(int32_t(u32(atom.data,8)),int32_t(u32(atom.data,12)));
}

// Display positions from the container's times. Even spacing means every position is used exactly once.
void read_display_positions(const Track& track,Stream& stream) {
    const auto delta=int64_t(track.delta);
    const auto time=[&](uint64_t i) { return int64_t(i)*delta+stream.offsets[i]; };
    stream.first_time=time(0);
    for (uint64_t i=1;i<track.samples;++i) stream.first_time=std::min(stream.first_time,time(i));
    stream.shown.resize(track.samples);
    std::vector<bool> used(track.samples,false);
    for (uint64_t i=0;i<track.samples;++i) {
        const auto since=time(i)-stream.first_time;
        require(since%delta==0 && uint64_t(since/delta)<track.samples && !used[size_t(since/delta)],
                "The pictures aren't evenly spaced. Export at a constant frame rate.");
        used[size_t(since/delta)]=true;
        stream.shown[i]=uint32_t(since/delta);
    }
}

int64_t order_msb(int64_t high,int64_t low,int64_t current,int64_t span) {
    if (current<low && low-current>=span/2) return high+span;
    if (current>low && current-low>span/2) return high-span;
    return high;
}

// Resolves the wrapped counters of one group. H.264 8.2.1 and H.265 8.3.1.
std::vector<int64_t> display_order(const Stream& stream,size_t first,size_t end) {
    const auto& syntax=stream.syntax;
    std::vector<int64_t> order;
    int64_t high=0,low=0,frames=0,previous=0;
    for (size_t i=first;i<end;++i) {
        const auto& picture=stream.pictures[i];
        if (syntax.order_type==2) {
            if (picture.frame_number<previous) frames+=int64_t(1)<<syntax.frame_number_bits;
            previous=picture.frame_number;
            order.push_back(2*(frames+picture.frame_number)-!picture.reference);
            continue;
        }
        const auto span=int64_t(1)<<syntax.order_bits;
        const int64_t current=picture.order_low;
        if (i==first) high=low=0;
        if (i==first && picture.unit_type==18) {
            low=current; // BLA resets the high part, but carries its own low part.
        }
        const auto top=order_msb(high,low,current,span);
        order.push_back(top+current+std::min(picture.bottom,int32_t(0)));
        if (picture.reference) {
            high=top;
            low=current;
        }
    }
    return order;
}

// A decoder that misses a picture fills the hole with whatever it decoded before, and the result then depends on
// what came earlier in the file. So every picture that a group refers to has to be in the group.
void check_group_references(Stream& stream,size_t first,size_t end,const std::vector<int64_t>& order) {
    constexpr auto missing="Some pictures are missing from this file or stored in the wrong order. Export the file again.";
    if (stream.syntax.name=="H.264") {
        // Each picture counts one up from the latest reference picture. H.264 7.4.3.
        uint32_t latest=0;
        for (size_t i=first+1;i<end;++i) {
            const auto& picture=stream.pictures[i];
            require(picture.frame_number==((latest+1)&((1u<<stream.syntax.frame_number_bits)-1)),missing);
            if (picture.reference) latest=picture.frame_number;
        }
        return;
    }
    // Leading pictures are shown before their keyframe and the others after it. H.265 7.4.2.2.
    auto keyframe=Role::Keyframe;
    int64_t keyframe_order=0;
    for (size_t i=first;i<end;++i) {
        const auto role=stream.pictures[i].role;
        const bool skipped=role==Role::SkippedLeading,leading=skipped || role==Role::Leading;
        require(!skipped || keyframe==Role::OpenKeyframe,missing);
        require(!leading || keyframe!=Role::LoneKeyframe,missing);
        if (leading || role==Role::Ordinary) require(leading==(order[i-first]<keyframe_order),missing);
        else {
            keyframe=role;
            keyframe_order=order[i-first];
        }
    }
    // Each picture names the ones that stay available. H.265 8.3.2.
    std::vector<size_t> available;
    std::vector<size_t> last_used(end-first);
    std::iota(last_used.begin(),last_used.end(),first);
    for (size_t i=first;i<end;++i) {
        const auto& set=stream.reference_sets[stream.pictures[i].references];
        std::vector<size_t> kept;
        // A BLA's own RPS can still describe references from the original sequence. It is an intra picture.
        if (stream.pictures[i].unit_type!=18) {
            for (const auto* side:{&set.before,&set.after})
                for (const auto& entry:*side) {
                    const auto target=order[i-first]+entry.distance;
                    const auto found=std::ranges::find_if(available,[&](size_t sample) { return order[sample-first]==target; });
                    require(found!=available.end() || !entry.used,missing);
                    if (found!=available.end()) {
                        kept.push_back(*found);
                        if (entry.used) last_used[*found-first]=i;
                    }
                }
        }
        available=std::move(kept);
        available.push_back(i);
    }
    size_t latest_use=first;
    uint32_t latest_shown=0;
    for (size_t i=first;i<end;++i) {
        const auto& picture=stream.pictures[i];
        const auto& refs=stream.reference_sets[picture.references];
        const auto used=[](const ReferenceSet::Entry& e) { return e.used; };
        if (picture.role==Role::OpenKeyframe && !std::ranges::any_of(refs.before,used) &&
            !std::ranges::any_of(refs.after,used) && stream.sync[i] && picture.reference &&
            !picture.discards_earlier) {
            auto after=i+1;
            while (after<end && stream.pictures[after].role==Role::SkippedLeading) ++after;
            // Exactly the RASL pictures can be dropped. A RADL or a picture on either side of the
            // boundary that straddles it would leave a hole or reorder the joined presentation.
            const auto resume=stream.shown[i];
            bool safe=resume==after-1 && (after==end || stream.pictures[after].role!=Role::Leading);
            for (auto j=i+1;safe && j<after;++j)
                safe=stream.shown[j]>=i && stream.shown[j]<resume && last_used[j-first]<after;
            safe=safe && latest_use<after && (i==first || latest_shown<i);
            if (safe) stream.open_cuts.push_back({uint32_t(i),uint32_t(after),resume});
        }
        latest_use=std::max(latest_use,last_used[i-first]);
        latest_shown=std::max(latest_shown,stream.shown[i]);
    }
}

void check_group_order(Stream& stream,size_t first,size_t end) {
    constexpr auto conflict="The display times in the file disagree with the order coded in its pictures. Export the file again.";
    const auto order=display_order(stream,first,end);
    check_group_references(stream,first,end,order);
    std::vector<int64_t> by_position(end-first,std::numeric_limits<int64_t>::min());
    for (size_t i=first;i<end;++i) {
        // Nothing in a group may be shown before it or after the next one.
        require(stream.shown[i]>=first && stream.shown[i]<end,conflict);
        by_position[stream.shown[i]-first]=order[i-first];
    }
    require(std::adjacent_find(by_position.begin(),by_position.end(),std::greater_equal<>{})==by_position.end(),conflict);
}

void check_carried(const Stream& stream,uint64_t first,uint64_t end,const std::string& owner) {
    for (auto i=first;i<end;++i) {
        const auto carried=stream.pictures[i].carried;
        const auto refuse=[&](const std::string& what) {
            throw std::runtime_error("The "+owner+" pictures in this range carry "+what+". A replacement would lose or misplace it.");
        };
        if (carried&BroadcastData) refuse("captions or other broadcast data");
        if (carried&PictureClock) refuse("their own timecode");
        if (carried&Unrecognized) refuse("a kind of data that Hot/Splice doesn't recognize");
    }
}

// The table goes into the new movie. Playing through never shows this fault, only jumping does.
void check_entries(const Stream& stream,uint64_t first,uint64_t end,const std::string& owner) {
    const auto wrong=std::ranges::lower_bound(stream.wrong_entries,first);
    require(wrong==stream.wrong_entries.end() || *wrong>=end,"The "+owner+"'s keyframe table lists pictures that can't be shown without earlier ones. "
                                                             "Players that jump there would show the wrong picture. Export the "+owner+" again.");
}

// These prefix messages explicitly set a display value. Other payloads stay on the history
// comparison path, including cancellation, suffix messages and repeated types.
std::optional<unsigned> explicit_display_types(const Stream& stream,const CodedPicture& picture) {
    if (picture.carried&(Unrecognized|BroadcastData)) return {};
    const auto& settings=stream.display_settings[picture.display_settings];
    unsigned types=0;
    for (size_t at=0;at<settings.size();) {
        const auto type=u32(settings,at),size=u32(settings,at+4);
        at+=8;
        unsigned flag=0;
        if (stream.syntax.name=="H.264") {
            // H.264 D.2 display orientation. Use the three-byte form with an explicit
            // transform, repetition period 1 and no extension, as in the qualified export.
            if (type==47 && size==3 && !(settings[at]&0x80) && (settings[at+2]&0x1f)==9) flag=1;
        } else if (type==144 && size==4) {
            const auto levels=u32(settings,at);
            const auto peak=levels>>16,average=levels&0xffff;
            if (average && average<=peak) flag=2;
        } else if (type==147 && size==1 && (settings[at]==16 || settings[at]==18)) {
            flag=4;
        }
        if (!flag || (types&flag)) return {};
        types|=flag;
        at+=size;
    }
    return types;
}

bool explicitly_replaces_history(const Stream& master,const Stream& fix,Range range) {
    if (master.syntax.picture_sets.size()!=1 || fix.syntax.picture_sets.size()!=1 ||
        range.end==master.pictures.size()) return false;
    unsigned required=0;
    for (const auto& [stream,first]:{std::pair{&master,range.first},std::pair{&fix,range.donor_first}}) {
        for (uint64_t i=0;i<first;++i) {
            const auto types=explicit_display_types(*stream,stream->pictures[i]);
            if (!types) return false;
            required|=*types;
        }
    }
    const auto resets=[required](const Stream& stream,uint64_t i) {
        const auto& picture=stream.pictures[i];
        const bool idr=stream.syntax.name=="H.264" ? picture.restart : picture.unit_type==19 || picture.unit_type==20;
        const auto types=explicit_display_types(stream,picture);
        return idr && stream.shown[i]==i && types && (*types&required)==required;
    };
    if (!resets(master,range.first) || !resets(fix,range.donor_first) || !resets(master,range.end)) return false;
    // The caller compares exact payloads, their order and their display positions throughout
    // the selected runs. The retained IDR can specify a new value of its own at the exit.
    for (uint64_t i=range.first;i<range.end;++i)
        if (!explicit_display_types(master,master.pictures[i])) return false;
    return true;
}

// Display messages can persist. Keep their exact sequence, decode order and display positions
// relative to the master, including pictures that inherit a setting without repeating it.
void check_display_settings(const Stream& master,const Stream& fix,Range range) {
    if (master.display_settings.size()==1 && fix.display_settings.size()==1) return;
    constexpr auto differ="The pictures carry different display settings at the cut. Match the master's picture order and display settings, then export the fix again.";
    const auto earlier_message=[](const Stream& stream,uint64_t first) {
        return std::any_of(stream.pictures.begin(),stream.pictures.begin()+long(first),
                           [](const CodedPicture& picture) { return picture.display_settings!=0; });
    };
    if (earlier_message(master,range.first) || earlier_message(fix,range.donor_first)) {
        if (range.first==range.donor_first) {
            // A message from before the selected run can still apply to pictures in it.
            range.first=range.donor_first=0;
        } else {
            require(explicitly_replaces_history(master,fix,range),
                    "Earlier display settings can carry into the cut. Use the same start frame number in the master and the fix, "
                    "or export only the replacement and repeat the display settings at the cut.");
        }
    }
    for (auto i=range.first;i<range.end;++i) {
        const auto source=range.donor_first+i-range.first;
        const auto& before=master.pictures[i];
        const auto& after=fix.pictures[source];
        require(master.display_settings[before.display_settings]==fix.display_settings[after.display_settings] &&
                before.restart==after.restart &&
                int64_t(master.shown[i])-int64_t(range.first)==int64_t(fix.shown[source])-int64_t(range.donor_first),
                differ);
    }
}

constexpr auto merged="Two keyframes that would sit next to each other carry the same number, and some players would read them as one picture. "
                      "Export the fix one frame earlier, and start it one frame later with its In point.";

// Two keyframes in a row need different numbers unless something else separates them. H.264 7.4.3. H.265 always marks where a picture starts.
bool merges(const CodedPicture& earlier,const CodedPicture& later) {
    return earlier.restart && later.restart && earlier.restart_id==later.restart_id && !later.delimited;
}
}

bool recognizes(std::string_view sample_entry) { return sample_entry=="avc1" || sample_entry=="hvc1" || sample_entry=="hev1"; }

void read_description(Track& track) {
    const auto& b=track.description;
    const bool h264=track.codec=="avc1";
    const std::string name=h264 ? "H.264" : "H.265";
    require(!u32(b,8) && !(u32(b,12)>>16) && u32(b,48)>>16==1 && (u32(b,82)>>16)==24,"The "+name+" sample description is unsupported.");
    track.width=uint16_t(u32(b,32)>>16);
    track.height=uint16_t(u32(b,32));
    require(!track.field_type,"Interlaced "+name+" isn't supported. Use a progressive master.");
    const auto* record=find(track.video_extensions,h264 ? "avcC" : "hvcC");
    require(record!=nullptr,"The "+name+" file header is missing.");
    auto stream=std::make_shared<Stream>();
    (h264 ? read_h264_configuration : read_hevc_configuration)(record->data,stream->syntax,track.picture);
    track.picture.codec=h264 ? PictureCodec::H264 : PictureCodec::H265;
    require(track.picture.width==track.width && track.picture.height==track.height,
            "The "+name+" pictures and the file header give different picture sizes.");
    track.coded=std::move(stream);
}

void read_tables(const Atom& table,Track& track,bool quicktime) {
    auto stream=std::make_shared<Stream>(*track.coded);
    require(track.samples && track.delta,"The movie has no pictures.");
    stream->offsets.assign(track.samples,0);
    stream->sync.assign(track.samples,true);
    if (const auto* atom=find(table.children,"ctts")) {
        stream->has_offsets=true;
        read_offsets(*atom,track,*stream,quicktime);
    }
    if (const auto* atom=find(table.children,"stss")) read_sync(*atom,track,*stream);
    const auto* descriptions=find(table.children,"sgpd");
    const auto* membership=find(table.children,"sbgp");
    require(bool(descriptions)==bool(membership),"The picture sample groups are incomplete.");
    if (descriptions) read_sync_groups(*descriptions,*membership,track,*stream);
    if (const auto* atom=find(table.children,"cslg")) read_offset_limits(*atom,*stream);
    if (const auto* atom=find(table.children,"sdtp")) {
        require(atom->data.size()==4+uint64_t(track.samples) && !u32(atom->data,0),"The picture dependency table is invalid.");
        stream->dependencies.assign(atom->data.begin()+4,atom->data.end());
    }
    read_display_positions(track,*stream);
    require(track.media_edit || !stream->first_time,"The pictures start late with no edit list to say so. Export the file again.");
    if (track.media_edit) {
        require(int64_t(track.media_start)>=stream->first_time,"The edit list starts before the first picture. Export the file again.");
        track.media_start=uint64_t(int64_t(track.media_start)-stream->first_time);
    }
    track.coded=std::move(stream);
}

namespace {
// Learn a layout only when it repeats and the sole exception is missing some of its starts.
// Recurring shorter layouts or different starts are legitimate ways to lay out a variable stream.
struct SliceLayout {
    std::vector<uint32_t> full;
    std::optional<uint32_t> shorter;
    uint32_t repeats{};
    bool varied{};

    void observe(const std::vector<uint32_t>& starts,uint32_t picture) {
        if (varied) return;
        if (full.empty() || (shorter==std::nullopt && repeats==1 && starts.size()>full.size() &&
                             std::ranges::includes(starts,full))) {
            if (!full.empty()) shorter=full_first;
            full=starts;
            full_first=picture;
            repeats=1;
        } else if (starts==full) {
            ++repeats;
        } else if (!shorter && starts.size()<full.size() && std::ranges::includes(full,starts)) {
            shorter=picture;
        } else {
            varied=true;
        }
    }
private:
    uint32_t full_first{};
};
}

void read_pictures(const File& file,Track& track,const Callbacks& callbacks,hotsplice_phase phase) {
    auto stream=std::make_shared<Stream>(*track.coded);
    stream->pictures.reserve(track.samples);
    const auto read=track.picture.codec==PictureCodec::H264 ? read_h264_picture : read_hevc_picture;
    std::vector<SliceLayout> layouts(stream->syntax.picture_sets.size()*3);
    bool comparable=true;
    PictureDetails details;
    for (uint32_t i=0;i<track.samples;++i) {
        if (i%64==0) {
            callbacks.check();
            callbacks.update(phase,i,track.samples);
        }
        details.display_settings.clear();
        details.references={};
        details.ending={};
        details.slices.starts.clear();
        details.slices.comparable=true;
        auto picture=read(file,track.frames[i],stream->syntax,details);
        const auto& slices=details.slices;
        comparable&=slices.comparable;
        if (comparable) layouts[slices.picture_set*3+slices.structure].observe(slices.starts,i);
        const bool ended=details.ending!=Ending::None;
        require(!ended || i+1==track.samples,"The "+std::string(stream->syntax.name)+" stream ends before the last picture. Export the file again in one piece.");
        stream->ended=ended;
        auto& settings=details.display_settings;
        if (auto& all=stream->reference_sets;details.references!=all.front()) {
            auto found=std::ranges::find(all,details.references);
            if (found==all.end()) {
                require(all.size()<65536,"The H.265 reference settings keep changing. Hot/Splice doesn't support that.");
                found=all.insert(all.end(),std::move(details.references));
            }
            picture.references=uint32_t(found-all.begin());
        }
        if (!settings.empty()) {
            auto& all=stream->display_settings;
            auto found=std::ranges::find(all,settings);
            if (found==all.end()) {
                require(all.size()<4096,"The pictures carry HDR settings that keep changing. Hot/Splice doesn't support that.");
                found=all.insert(all.end(),std::move(settings));
            }
            picture.display_settings=uint16_t(found-all.begin());
        }
        stream->has_bla|=picture.unit_type==18 && stream->syntax.name=="H.265";
        stream->buffer_timing|=(picture.carried&BufferTiming)!=0;
        if (!stream->sync_types.empty())
            require(stream->sync_types[i]==(stream->sync[i] ? picture.unit_type : 0),
                    "The H.265 sync group disagrees with the pictures or the keyframe table.");
        if (stream->sync[i] && !picture.entry) stream->wrong_entries.push_back(i);
        stream->pictures.push_back(picture);
    }
    if (comparable) {
        for (const auto& layout:layouts)
            if (!layout.varied && layout.repeats>=2 && layout.shorter) stream->missing_slices.push_back(*layout.shorter);
        std::ranges::sort(stream->missing_slices);
    }
    require(stream->pictures.front().restart,"The first picture isn't a clean keyframe, so the file can't be checked. Export the file again.");
    size_t first=0;
    for (size_t i=1;i<=track.samples;++i) {
        if (i<track.samples && !stream->pictures[i].restart) continue;
        check_group_order(*stream,first,i);
        // The keyframe table can leave a clean keyframe out, but players must be able to start at a cut.
        if (stream->sync[first]) stream->cuts.push_back(uint32_t(first));
        first=i;
    }
    stream->ends=stream->cuts;
    track.coded=std::move(stream);
}

void check_compatible(const Track& master,const Track& fix) {
    if (master.codec!=fix.codec || master.width!=fix.width || master.height!=fix.height || master.picture!=fix.picture)
        throw CompatibilityFailure("picture_bitstream_mismatch","The picture size, chroma or bit depth differs.");
    if (master.coded->syntax.decoder_settings!=fix.coded->syntax.decoder_settings)
        throw CompatibilityFailure("picture_configuration_mismatch","The "+std::string(master.coded->syntax.name)+" encoder settings in the file header differ.");
}

bool can_start(const Track& track,uint64_t stored) {
    return stored==track.samples || std::ranges::binary_search(track.coded->cuts,stored);
}

bool can_end(const Track& track,uint64_t stored) {
    return stored==track.samples || std::ranges::binary_search(track.coded->ends,stored);
}

Timing plan_timing(const Track& master,std::span<const PictureEdit> edits) {
    const auto& stream=*master.coded;
    Timing timing{stream.offsets,stream.sync,stream.dependencies,stream.sync_types};
    const auto lowest=*std::ranges::min_element(stream.offsets);
    for (const auto& edit:edits) {
        const auto& track=edit.donor->tracks[Video];
        const auto& donor=*track.coded;
        const auto range=edit.stored;
        for (auto i=range.first;i<range.end;++i) {
            const auto source=range.donor_first+i-range.first;
            // The picture keeps its place inside the group. The group moves to the master's time.
            const auto ahead=int64_t(donor.shown[source])-int64_t(source);
            const auto offset=stream.first_time+ahead*int64_t(master.delta);
            require(stream.has_offsets || !offset,"The master stores no reordered pictures and the fix does. Match the master's B-frame setting.");
            // A lower value would move every decode time in the file.
            require(offset>=std::min(lowest,stream.signed_offsets ? lowest : 0) && offset<=INT32_MAX && offset>=INT32_MIN &&
                    (!stream.offset_limits || (offset>=stream.offset_limits->first && offset<=stream.offset_limits->second)),
                    "The fix reorders its pictures further than the master allows. Match the master's B-frame setting.");
            require(stream.has_sync || donor.sync[source],"Every picture in the master is a keyframe, and the fix has other pictures. "
                                                          "Set the keyframe interval to 1 and export the fix again.");
            timing.offsets[i]=offset;
            timing.sync[i]=donor.sync[source];
            if (!timing.sync_types.empty())
                timing.sync_types[i]=donor.sync[source] ? donor.pictures[source].unit_type : 0;
            // Zero means unknown.
            if (!timing.dependencies.empty()) timing.dependencies[i]=donor.dependencies.empty() ? uint8_t(0) : donor.dependencies[source];
        }
    }
    return timing;
}

namespace {
// A BLA resets the POC high bits and drains pending display pictures. A decoder
// can still have references from the preceding run when it allocates the BLA.
// Track the short-term reference numbers in the actual joined decoding order.
struct HevcJoinOrder {
    int64_t high{},low{};
    std::vector<int64_t> references,next;

    void add(const Stream& stream,uint64_t index,bool retag=false) {
        const auto& picture=stream.pictures[index];
        const auto type=retag ? 18 : picture.unit_type;
        const auto span=int64_t(1)<<stream.syntax.order_bits;
        const int64_t current=picture.order_low;
        const bool idr=type==19 || type==20;
        if (idr) references.clear();
        const auto top=picture.restart || retag ? 0 : order_msb(high,low,current,span);
        const auto poc=top+current;
        require(std::ranges::find(references,poc)==references.end(),
                "An H.265 join repeats a picture order count still in use. Export the fix with closed groups or choose another cut.");
        if (picture.reference || idr || type==18) {
            high=top;
            low=current;
        }
        const auto& set=stream.reference_sets[picture.references];
        next.clear();
        for (const auto* side:{&set.before,&set.after})
            for (const auto& entry:*side) next.push_back(poc+entry.distance);
        next.push_back(poc);
        references.swap(next);
    }
};


void check_slices(const Stream& stream,uint64_t first,uint64_t end) {
    const auto missing=std::ranges::lower_bound(stream.missing_slices,first);
    require(missing==stream.missing_slices.end() || *missing>=end,
            "A picture in the fix appears to be missing slices. Export the fix again.");
}
}

void check_replacement(const Track& master,const Track& fix,Range range) {
    const auto& before=*master.coded;
    const auto& after=*fix.coded;
    const auto donor_end=range.donor_first+range.end-range.first;
    require(can_end(master,range.first) && can_start(master,range.end) && can_start(fix,range.donor_first) && can_end(fix,donor_end) &&
            range.first<range.end && range.end<=master.samples && donor_end<=fix.samples,"The replacement doesn't start and end at cut points.");
    check_entries(after,range.donor_first,donor_end,"fix");
    check_slices(after,range.donor_first,donor_end);
    check_carried(before,range.first,range.end,"master's");
    check_carried(after,range.donor_first,donor_end,"fix's");
    require(!before.buffer_timing && !after.buffer_timing,
            "These pictures carry broadcast buffer timing (HRD), which counts across the whole file. A replacement would break it.");
    require(range.first || (after.pictures[range.donor_first].carried&BufferStart)==(before.pictures.front().carried&BufferStart),
            "The fix's first picture doesn't carry the master's buffer settings. Export the fix with the master's settings and use it from its first frame.");
    check_display_settings(before,after,range);
    constexpr auto dropped="A keyframe at the edge of this range tells players to drop the pictures before it. Hot/Splice can't join there.";
    require(!range.first || !after.pictures[range.donor_first].discards_earlier,dropped);
    require(range.end==master.samples || !before.pictures[range.end].discards_earlier,dropped);
    require(!range.first || !merges(before.pictures[range.first-1],after.pictures[range.donor_first]),merged);
    require(range.end==master.samples || !merges(after.pictures[donor_end-1],before.pictures[range.end]),merged);
}

void check_kept(const Track& master,std::span<const PictureEdit> edits) {
    uint64_t first=0;
    for (const auto& edit:edits) {
        check_entries(*master.coded,first,edit.stored.first,"master");
        first=edit.stored.end;
    }
    check_entries(*master.coded,first,master.samples,"master");
}

void check_joins(std::span<const PictureEdit> edits) {
    for (size_t i=1;i<edits.size();++i) {
        const auto &earlier=edits[i-1].stored,&later=edits[i].stored;
        if (earlier.end!=later.first) continue;
        const auto last=earlier.donor_first+earlier.end-earlier.first-1;
        require(!merges(edits[i-1].donor->tracks[Video].coded->pictures[last],edits[i].donor->tracks[Video].coded->pictures[later.donor_first]),merged);
    }
}

void check_whole_hevc_order(const Track& master,std::span<const PictureEdit> edits) {
    if (master.picture.codec!=PictureCodec::H265 || edits.empty()) return;
    if (!master.coded->has_bla && !std::ranges::any_of(edits,[](const PictureEdit& edit) {
        return edit.donor->tracks[Video].coded->has_bla;
    })) return;
    HevcJoinOrder order;
    const auto append=[&](const Stream& stream,uint64_t first,uint64_t end) {
        for (auto index=first;index<end;++index) order.add(stream,index);
    };
    uint64_t position=0;
    for (const auto& edit:edits) {
        const auto range=edit.stored;
        append(*master.coded,position,range.first);
        append(*edit.donor->tracks[Video].coded,range.donor_first,range.donor_first+range.end-range.first);
        position=range.end;
    }
    append(*master.coded,position,master.samples);
}

bool partial_join(const Track& master,std::span<const PictureEdit> edits) {
    if (master.picture.codec!=PictureCodec::H265) return false;
    return std::ranges::any_of(edits,[&](const PictureEdit& edit) {
        const auto& fix=edit.donor->tracks[Video];
        const auto range=edit.stored;
        return !can_end(master,range.first) || !can_start(master,range.end) ||
               !can_start(fix,range.donor_first) || !can_end(fix,range.donor_first+range.end-range.first);
    });
}

std::vector<Sample> join_pictures(const Movie& master,std::span<const PictureEdit> edits) {
    const auto& track=master.tracks[Video];
    const auto& original=*track.coded;
    require(original.display_settings.size()==1,
            "An open H.265 join can't preserve these display settings. Export with closed groups.");
    HevcJoinOrder order;
    std::vector<Sample> result;
    result.reserve(track.samples);
    const auto append=[&](const Movie& movie,uint64_t first,uint64_t end,bool donor) {
        if (first==end) return;
        const auto& source=movie.tracks[Video];
        const auto& stream=*source.coded;
        // Changing the restart type can change how a decoder applies persistent display
        // messages. This join has only been qualified without those messages.
        require(stream.display_settings.size()==1,
                "An open H.265 join can't preserve these display settings. Export with closed groups.");
        const auto cut=std::ranges::lower_bound(stream.open_cuts,first,{},&OpenCut::resume);
        const bool retag=!can_start(source,first) && cut!=stream.open_cuts.end() && cut->resume==first;
        require(retag || can_start(source,first),"The H.265 join does not start at a proven keyframe.");
        const auto finish=std::ranges::lower_bound(stream.open_cuts,end,{},&OpenCut::key);
        require(can_end(source,end) || (finish!=stream.open_cuts.end() && finish->key==end),
                "The H.265 join does not end at a proven cut.");
        const auto key=retag ? cut->key : first;
        const auto after=retag ? cut->after_leading : key+1;
        require(key<end && after<=end && (!retag || stream.shown[key]==first),
                "The H.265 cut does not contain a complete run.");
        require(!stream.buffer_timing,"The H.265 pictures carry broadcast buffer timing across the join.");
        const auto& opening=stream.pictures[key];
        require(result.empty() || !opening.discards_earlier,"The keyframe at this H.265 join drops earlier pictures.");
        require(!stream.ended || end<source.samples || result.size()+end-first==track.samples,
                "An H.265 stream ends before the last picture of the new movie.");
        check_entries(stream,key,key+1,"source");
        check_entries(stream,after,end,"source");
        if (donor) {
            // An open cut selects the restart key and skips its leading pictures.
            check_slices(stream,key,key+1);
            check_slices(stream,after,end);
        }
        check_carried(stream,key,end,"source");
        for (auto i=key;i<end;++i) {
            if (i>key && i<after) continue;
            require(stream.shown[i]>=first && stream.shown[i]<end,"A picture spans the H.265 join.");
            order.add(stream,i,retag && i==key);
            result.push_back({&movie,uint32_t(i),retag && i==key});
        }
    };
    uint64_t position=0;
    for (const auto& edit:edits) {
        const auto range=edit.stored;
        require(position<=range.first && range.first<range.end && range.end<=track.samples,
                "The H.265 picture fixes overlap or run beyond the master.");
        append(master,position,range.first,false);
        check_carried(original,range.first,range.end,"master's");
        append(*edit.donor,range.donor_first,range.donor_first+range.end-range.first,true);
        require(result.size()==range.end,"The H.265 fix changes the number of pictures.");
        position=range.end;
    }
    append(master,position,track.samples,false);
    require(result.size()==track.samples,"The H.265 joins change the number of pictures.");
    return result;
}

Timing join_timing(const Track& master,std::span<const PictureEdit> edits,std::span<const Sample> pictures) {
    const auto& stream=*master.coded;
    Timing timing{stream.offsets,stream.sync,stream.dependencies,stream.sync_types};
    const auto lowest=*std::ranges::min_element(stream.offsets);
    std::vector<bool> used(master.samples,false);
    auto edit=edits.begin();
    for (size_t i=0;i<pictures.size();++i) {
        const auto& sample=pictures[i];
        const auto& source=*sample.source->tracks[Video].coded;
        while (edit!=edits.end() && i>=edit->stored.end) ++edit;
        const auto shown=int64_t(source.shown[sample.index]);
        const auto position=edit!=edits.end() && edit->stored.uses_donor(i) ?
            shown+int64_t(edit->stored.first)-int64_t(edit->stored.donor_first) : shown;
        require(uint64_t(position)<master.samples && !used[size_t(position)],"The H.265 join leaves a missing or duplicate picture.");
        used[size_t(position)]=true;
        const auto offset=stream.first_time+(position-int64_t(i))*int64_t(master.delta);
        require((stream.has_offsets || !offset) && offset>=lowest && offset<=INT32_MAX &&
                (!stream.offset_limits || (offset>=stream.offset_limits->first && offset<=stream.offset_limits->second)),
                "The H.265 join reorders pictures further than the master allows.");
        timing.offsets[i]=offset;
        require(stream.has_sync || source.sync[sample.index],"The H.265 fix uses non-keyframes with an all-keyframe master.");
        timing.sync[i]=source.sync[sample.index];
        if (!timing.dependencies.empty())
            timing.dependencies[i]=source.dependencies.empty() ? 0 : source.dependencies[sample.index];
        if (!timing.sync_types.empty())
            timing.sync_types[i]=timing.sync[i] ? (sample.retag ? 18 : source.pictures[sample.index].unit_type) : 0;
    }
    return timing;
}

void write_timing(std::vector<Atom>& table,const Track& master,const Timing& timing) {
    Bytes types;
    std::array<uint8_t,22> groups{};
    for (auto type:timing.sync_types) {
        if (!type || groups.at(type)) continue;
        types.push_back(type);
        groups[type]=uint8_t(types.size());
    }
    for (auto& atom:table) {
        if (atom.type=="sgpd") {
            require(!types.empty(),"The output has no H.265 sync group.");
            atom.data.resize(12);
            append32(atom.data,uint32_t(types.size()));
            atom.data.insert(atom.data.end(),types.begin(),types.end());
        }
        if (atom.type=="sbgp") {
            Bytes runs;
            uint32_t rows=0;
            for (size_t i=0;i<timing.sync_types.size();) {
                auto end=i+1;
                const auto type=timing.sync_types[i];
                while (end<timing.sync_types.size() && timing.sync_types[end]==type) ++end;
                append32(runs,uint32_t(end-i));
                append32(runs,groups.at(type));
                ++rows;
                i=end;
            }
            atom.data.resize(8);
            append32(atom.data,rows);
            atom.data.insert(atom.data.end(),runs.begin(),runs.end());
        }
        if (atom.type=="ctts") {
            Bytes runs;
            uint32_t count=0;
            for (size_t i=0;i<timing.offsets.size();) {
                auto end=i;
                while (end<timing.offsets.size() && timing.offsets[end]==timing.offsets[i]) ++end;
                append32(runs,uint32_t(end-i));
                append32(runs,uint32_t(int32_t(timing.offsets[i])));
                ++count;
                i=end;
            }
            atom.data.resize(4);
            append32(atom.data,count);
            atom.data.insert(atom.data.end(),runs.begin(),runs.end());
        }
        if (atom.type=="stss") {
            atom.data.resize(4);
            append32(atom.data,uint32_t(std::ranges::count(timing.sync,true)));
            for (size_t i=0;i<timing.sync.size();++i)
                if (timing.sync[i]) append32(atom.data,uint32_t(i+1));
        }
        if (atom.type=="sdtp") {
            require(timing.dependencies.size()==master.samples,"The picture dependency table is invalid.");
            atom.data.resize(4);
            atom.data.insert(atom.data.end(),timing.dependencies.begin(),timing.dependencies.end());
        }
    }
}
}
