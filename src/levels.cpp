// SPDX-License-Identifier: GPL-3.0-only
#include "codecs/h26x.hpp"
#include "levels.hpp"
#include "engine.hpp"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace patch {
namespace {

// Thresholds in 10-bit codes. tests/levels.py holds the pairs they were set with.
constexpr double similar_pictures=0.9;   // Correlation needed before levels can be compared.
constexpr double same_scene=0.6;         // The same, before leaving out the part that changed most.
constexpr double flat_picture=4;         // Standard deviation of a picture with no detail.
constexpr double visible_change=6;       // Smaller average differences are left alone.
constexpr double range_match=0.4;        // A range conversion must explain at least 60% of the difference.
constexpr double graded_range_match=0.55;
constexpr double large_offset=64;        // Middle of the picture.
constexpr double largest_gain=1.45;      // A little over one stop.
constexpr double large_black_offset=48;  // Darkest tenth of the picture.

enum class Verdict { Same, Expanded, Squeezed, Offset, Different };

double mean(const std::vector<double>& values) {
    return std::accumulate(values.begin(),values.end(),0.0)/double(values.size());
}

double deviation(const std::vector<double>& values) {
    const auto average=mean(values);
    double sum=0;
    for (const auto value:values) sum+=(value-average)*(value-average);
    return std::sqrt(sum/double(values.size()));
}

struct Fit { double gain,offset,correlation,overall; };

Fit fit_line(const std::vector<double>& master,const std::vector<double>& fix,const std::vector<size_t>& used) {
    double x=0,y=0,xx=0,yy=0,xy=0;
    const auto count=double(used.size());
    for (const auto i:used) {
        x+=master[i]/count;
        y+=fix[i]/count;
    }
    for (const auto i:used) {
        xx+=(master[i]-x)*(master[i]-x);
        yy+=(fix[i]-y)*(fix[i]-y);
        xy+=(master[i]-x)*(fix[i]-y);
    }
    if (xx<=0 || yy<=0) return {1,0,0,0};
    const auto correlation=xy/std::sqrt(xx*yy);
    return {xy/xx,y-xy/xx*x,correlation,correlation};
}

// Fit the levels to the three quarters of the picture that agree best. A repaired object is left out.
Fit fit_levels(const std::vector<double>& master,const std::vector<double>& fix) {
    std::vector<size_t> used(master.size());
    std::iota(used.begin(),used.end(),size_t{0});
    auto fit=fit_line(master,fix,used);
    const auto overall=fit.overall;
    const auto kept=master.size()*3/4;
    for (int pass=0;pass<8;++pass) {
        std::vector<double> error(master.size());
        for (size_t i=0;i<error.size();++i) error[i]=std::abs(fit.gain*master[i]+fit.offset-fix[i]);
        used.resize(master.size());
        std::iota(used.begin(),used.end(),size_t{0});
        std::nth_element(used.begin(),used.begin()+long(kept),used.end(),[&](size_t i,size_t j) { return error[i]<error[j]; });
        used.resize(kept);
        fit=fit_line(master,fix,used);
    }
    fit.overall=overall;
    return fit;
}

// Average error after dropping the quarter of the picture that changed most. A fix is allowed to change something.
template<class Convert>
double difference(const std::vector<double>& master,const std::vector<double>& fix,Convert convert) {
    std::vector<double> errors(master.size());
    for (size_t i=0;i<master.size();++i) errors[i]=std::abs(std::clamp(convert(master[i]),0.0,1023.0)-fix[i]);
    const auto kept=errors.size()*3/4;
    std::nth_element(errors.begin(),errors.begin()+long(kept),errors.end());
    errors.resize(kept);
    return mean(errors);
}

double expand_light(double v) { return (v-64)*1023/876; }
double squeeze_light(double v) { return v*876/1023+64; }
double expand_color(double v) { return (v-512)*1023/896+512; }
double squeeze_color(double v) { return (v-512)*896/1023+512; }

Verdict compare(const PictureSample& master,const PictureSample& fix,const PictureFacts& facts) {
    const auto& a=master.grid[0];
    const auto& b=fix.grid[0];
    if (a.empty() || b.empty()) return Verdict::Different; // A picture couldn't be decoded.
    const bool flat=deviation(a)<flat_picture && deviation(b)<flat_picture;
    const auto fit=flat ? Fit{1,0,1,1} : fit_levels(a,b);
    if (fit.correlation<similar_pictures || fit.overall<same_scene || (!flat && (deviation(a)<flat_picture || deviation(b)<flat_picture)))
        return Verdict::Different;
    const auto total=[&](auto light,auto color) {
        auto error=difference(a,b,light);
        for (size_t i=1;i<3;++i)
            error+=(facts.is_rgb() ? difference(master.grid[i],fix.grid[i],light) :
                                     difference(master.grid[i],fix.grid[i],color))/2;
        return error;
    };
    const auto same=[](double v) { return v; };
    const auto unchanged=total(same,same);
    if (unchanged>=visible_change) {
        const auto expanded=total(expand_light,expand_color),squeezed=total(squeeze_light,squeeze_color);
        const auto left=std::min(expanded,squeezed)/unchanged;
        // A small grade on top of the wrong range leaves more behind, but the slope still gives it away.
        const auto range_gain=expanded<squeezed ? 1023.0/876 : 876.0/1023;
        if (left<range_match || (left<graded_range_match && std::abs(fit.gain-range_gain)<0.03))
            return expanded<squeezed ? Verdict::Expanded : Verdict::Squeezed;
    }
    std::vector<size_t> order(a.size());
    std::iota(order.begin(),order.end(),size_t{0});
    std::sort(order.begin(),order.end(),[&](size_t i,size_t j) { return a[i]<a[j]; });
    std::vector<double> dark,all;
    for (size_t rank=0;rank<order.size();++rank) {
        const auto change=b[order[rank]]-a[order[rank]];
        all.push_back(change);
        if (rank<order.size()/10) dark.push_back(change);
    }
    const auto middle=[](std::vector<double>& values) {
        std::nth_element(values.begin(),values.begin()+long(values.size()/2),values.end());
        return std::abs(values[values.size()/2]);
    };
    if (fit.gain>largest_gain || fit.gain<1/largest_gain || middle(all)>=large_offset || middle(dark)>=large_black_offset) return Verdict::Offset;
    return Verdict::Same;
}

struct LevelStats {
    double black=0,white=0,average=0,outside=0;
    uint64_t count=0;

    void add(const PictureSample& sample) {
        outside=std::max(outside,sample.outside);
        if (sample.grid[0].empty()) return;
        ++count;
        black+=sample.black;
        white+=sample.white;
        average+=mean(sample.grid[0]);
    }

    std::string summary() const {
        if (!count) return "unreadable pictures";
        return "darkest parts "+std::to_string(std::lround(black/count))+", brightest "+
               std::to_string(std::lround(white/count))+", average "+std::to_string(std::lround(average/count));
    }
};

struct EditFinding { Verdict verdict; std::string warning,note; };

EditFinding compare_edit(const Movie& master,const PictureEdit& edit,uint64_t samples,const Callbacks& callbacks) {
    const auto count=edit.stored.end-edit.stored.first;
    const auto& picture=master.tracks[Video];
    const auto& donor=edit.donor->tracks[Video];
    PictureSampler original_reader(master),fix_reader(*edit.donor);

    // The replaced pictures may be wrong. Use matching pictures at the cuts as a reference.
    std::vector<std::pair<Verdict,PictureSample>> sides;
    LevelStats adjacent;
    const auto edge=[&](uint64_t frame,uint64_t fix_frame) {
        auto original=original_reader.sample(frame,callbacks);
        auto fix=fix_reader.sample(fix_frame,callbacks);
        adjacent.add(original);
        sides.emplace_back(compare(original,fix,picture.picture),std::move(fix));
    };
    if (edit.stored.first>picture.first_visible_sample())
        edge(edit.stored.first-1,edit.stored.donor_first);
    if (edit.stored.end<picture.samples)
        edge(edit.stored.end,edit.stored.donor_first+count-1);

    uint64_t compared=0,expanded=0,squeezed=0,offset=0;
    const auto tally=[&](Verdict verdict) {
        compared+=verdict!=Verdict::Different;
        expanded+=verdict==Verdict::Expanded;
        squeezed+=verdict==Verdict::Squeezed;
        offset+=verdict==Verdict::Offset;
    };
    uint64_t flagged=0;
    std::string examples;
    bool consistent=true;
    LevelStats replaced,fix_levels;
    for (uint64_t i=0;i<samples;++i) {
        const auto step=samples==count ? i : samples==1 ? 0 : i*(count-1)/(samples-1);
        const auto before=edit.stored.first+step,after=edit.stored.donor_first+step;
        const auto original=original_reader.sample(before,callbacks),fix=fix_reader.sample(after,callbacks);
        if (fix.grid[0].empty())
            throw Failure(HOTSPLICE_INPUT_REJECTED,("Hot/Splice can't decode frame "+std::to_string(after-donor.first_visible_sample())+
                                                    " of the fix. Export the fix again.").c_str());
        replaced.add(original);
        fix_levels.add(fix);
        const auto verdict=compare(original,fix,picture.picture);
        tally(verdict);
        if (verdict==Verdict::Same || verdict==Verdict::Different) continue;
        if (++flagged<=4)
            examples+=" Donor frame "+std::to_string(after-donor.first_visible_sample())+
                      " at master frame "+std::to_string(before-picture.first_visible_sample())+".";
        // A matching cut can explain a difference when the fix keeps those levels through the edit.
        if (consistent)
            consistent=std::any_of(sides.begin(),sides.end(),[&](const auto& side) {
                return side.first==Verdict::Same && compare(side.second,fix,picture.picture)==Verdict::Same;
            });
    }
    const auto side_same=std::any_of(sides.begin(),sides.end(),[](const auto& side) { return side.first==Verdict::Same; });
    const auto side_wrong=std::any_of(sides.begin(),sides.end(),[](const auto& side) {
        return side.first!=Verdict::Same && side.first!=Verdict::Different;
    });
    if (!compared) for (const auto& side:sides) tally(side.first);
    const auto describe=[&](const std::string& problem,const std::string& step) {
        const auto& reference=replaced.count ? replaced : adjacent;
        const auto more=flagged>4 ? " "+std::to_string(flagged-4)+" more pictures differed." : "";
        return problem+examples+more+"\nYour master: "+reference.summary()+".\nYour fix: "+fix_levels.summary()+
               ". On this 10-bit scale, video black is 64 and white is 940.\nTo fix it: "+step;
    };
    const auto resolve=[](const std::string& levels) {
        return "Export the fix at "+levels+" data levels. In DaVinci Resolve, open the Deliver page, then Video and Advanced Settings, "
               "and set Data Levels to "+levels+". Then export the fix again.\nExport settings: "+match_guide;
    };
    if (expanded+squeezed || (offset && offset*2>=compared)) {
        if (side_same && !side_wrong && consistent)
            return {Verdict::Same,{},"The fix changes the levels of the pictures it replaces and matches the pictures next to them."};
        const auto range=expanded+squeezed>0;
        if (range && expanded>=squeezed)
            return {Verdict::Expanded,describe("The fix looks like it was exported at full data levels and the master at video levels.",
                resolve("Video")),{}};
        if (range)
            return {Verdict::Squeezed,describe("The fix looks like it was exported at video data levels and the master at full levels.",
                resolve("Full")),{}};
        return {Verdict::Offset,describe("The fix is much lighter or darker than the pictures it replaces.",
            "Check the color space, gamma and data levels in the fix's export settings. Then export it again.\nExport settings: "+std::string(match_guide)),{}};
    }
    if (compared) return {Verdict::Same,{},replaced.count<samples ? "Some of the master pictures you're replacing can't be decoded. The levels were checked against the others." : ""};
    if (std::max(replaced.outside,adjacent.outside)<0.001 && fix_levels.outside>0.01)
        return {Verdict::Expanded,describe("The fix uses levels outside the video range and the master pictures here don't.",
            resolve("Video")),{}};
    return {Verdict::Different,{},"The fix and the master pictures here are too different to compare their levels. Check the brightness at both cuts."};
}
}

LevelsFinding compare_levels(const Movie& master,std::span<const PictureEdit> edits,const Callbacks& callbacks) {
    LevelsFinding result;
    for (const auto& edit:edits) result.total+=edit.stored.end-edit.stored.first;
    if (master.tracks[Video].coded) {
        if (!edits.empty()) {
            result.note="Hot/Splice has no "+std::string(master.tracks[Video].coded->syntax.name)+" decoder, so it can't compare the levels. Check the brightness at both cuts.";
            result.note_code="no_decoder";
        }
        return result;
    }
    constexpr uint64_t short_fix=100;
    const auto sample_limit=std::clamp<size_t>(96/std::max<size_t>(edits.size(),1),3,12);
    const auto add=[&](std::string& all,const std::string& text,size_t index) {
        if (text.empty()) return;
        if (!all.empty()) all+='\n';
        if (edits.size()>1) all+="At frame "+std::to_string(edits[index].displayed.first)+": ";
        all+=text;
    };
    for (size_t i=0;i<edits.size();++i) {
        callbacks.check();
        const auto& edit=edits[i];
        const auto count=edit.stored.end-edit.stored.first;
        const auto samples=count<=short_fix || callbacks.request.flags&HOTSPLICE_ALL_LEVELS ? count : sample_limit;
        const auto finding=compare_edit(master,edit,samples,callbacks);
        result.checked+=samples;
        add(result.warning,finding.warning,i);
        add(result.note,finding.note,i);
    }
    return result;
}
}
