# SPDX-License-Identifier: GPL-3.0-only
"""Prove that verification refuses wrong output.

Part one builds a scratch copy of the engine with switchable faults in the writer and in the code
the writer shares with the parser. The shipped source has no test hooks. Each fault must be refused
before publication. A fault that never changes the published bytes is reported as a test error.

Part two damages finished files. Every byte of the movie index, the brand and the media header is
changed in turn, along with samples of the media and larger structural changes.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import subprocess

from qc_mov import atoms

ROOT = Path(__file__).resolve().parents[1]
PICTURE, SOUND, FADE, MANY = "picture", "sound", "fade", "many"
# H.264 and H.265 pictures, whose groups, display times and keyframe marks move too.
CODED, CODED_MP4, CODED_MANY, CODED_H265 = "coded", "coded-mp4", "coded-many", "coded-h265"
CODED_ALL = [CODED, CODED_MP4, CODED_MANY, CODED_H265]
COPIED = [PICTURE, MANY, CODED, CODED_MANY, CODED_H265]
PCM = [SOUND, FADE, MANY]

# Source text (must occur exactly once), and the same text with switches. @name@ becomes 0 or 1 at run time.
EDITS = [
    ("engine.cpp", """        if (range.uses_donor(i))
            return donor.tracks[Video].frames.at(range.donor_first+i-range.first);
""", """        if (@edit-one-early@ && i+1==range.first) return donor.tracks[Video].frames.at(0);
        if (range.uses_donor(i) && !(@donor-stale-first@ && i==range.first))
            return donor.tracks[Video].frames.at(range.donor_first+i-range.first+@donor-one-late@);
"""),
    ("engine.cpp", "const auto source=video(i);", "const auto source=video(@swapped-pictures@ ? i^1 : i);"),
    ("engine.cpp", "        range=edit.stored;", """        range={edit.stored.first+@resolved-range-late@,edit.stored.end+@resolved-range-late@,
               edit.stored.donor_first+@resolved-source-late@+12*@resolved-source-group-late@};"""),
    ("engine.cpp", "edit.stored.donor_first+frame-edit.stored.first)};",
     "edit.stored.donor_first+frame-edit.stored.first+@many-donor-one-late@)};"),
    ("engine.cpp", "            pictures.push_back(check_cuts(master,donor,range));", """            auto resolved_edit=check_cuts(master,donor,range);
            resolved_edit.stored.first+=@many-resolved-range-late@;
            resolved_edit.stored.end+=@many-resolved-range-late@;
            if (!@many-picture-dropped@ || pictures.empty()) pictures.push_back(resolved_edit);"""),
    ("engine.cpp", "offsets[item.track][item.index]=pos;",
     """offsets[item.track][item.index]=pos;
            if (item.index==1) {
                if (@picture-offset@ && item.track==Video) ++offsets[item.track][1];
                if (@sound-offset@ && item.track==Audio) offsets[item.track][1]+=6;
                if (@other-offset@ && master.tracks[item.track].kind==Opaque) ++offsets[item.track][1];
            }"""),
    ("engine.cpp", "for (auto& offset:track) offset+=index_size;", "for (auto& offset:track) offset+=index_size+@fast-start-offset@;"),
    ("engine.cpp", "        uint64_t pos=master.ftyp.size()+16;", """        const auto swap_offsets=[&](TrackIndex kind) {
            for (size_t j=0;j<master.tracks.size();++j) {
                const auto& chunks=master.tracks[j].chunks;
                if (master.tracks[j].kind!=kind || chunks.size()<4) continue;
                require(chunks[1].bytes.size==chunks[2].bytes.size,"fixture chunk sizes differ");
                std::swap(offsets[j][1],offsets[j][2]);
            }
        };
        uint64_t pos=master.ftyp.size()+16;"""),
    ("engine.cpp", "sizes[i]=uint32_t(source.source.size);", "sizes[i]=uint32_t(source.source.size)-(@sample-size@ && i==3);"),
    ("engine.cpp", "        metadata=master.mapped_metadata(offsets,sizes,times).encode();\n        if (master.faststart) {",
     """        if (@unindexed-media@) { copies.push_back({&master.file,{0,8}}); media_size+=8; }
        if (@sound-chunks-swapped@) swap_offsets(Audio);
        if (@other-chunks-swapped@) swap_offsets(Opaque);
        metadata=master.mapped_metadata(offsets,sizes,times).encode();
        if (master.faststart) {"""),
    ("mov.cpp", "    Atom result = metadata;", "    Atom result = metadata;\n    if (@index-header@) result.one(\"mvhd\").data[7]^=1;"),
    ("mov.cpp", "        if (entry->kind==Video && timing) h26x::write_timing(tbl.children,*entry,*timing);\n        for (auto& atom : tbl.children) {",
     """        if (entry->kind==Video && timing && !@coded-times-kept@) h26x::write_timing(tbl.children,*entry,*timing);
        if (@coded-times-traded@ && entry->kind==Video) std::swap_ranges(tbl.one("ctts").data.begin()+20,tbl.one("ctts").data.begin()+24,tbl.one("ctts").data.begin()+28);
        if (@coded-keyframe-late@ && entry->kind==Video) ++tbl.one("stss").data.back();
        if (@coded-keyframe-lost@ && entry->kind==Video) {
            auto& keys=tbl.one("stss").data;
            keys.resize(keys.size()-4);
            --keys[7];
        }
        if (@index-description@ && entry->kind==Video) tbl.one("stsd").data[70]^=1;
        for (auto& atom : tbl.children) {"""),
    ("engine.cpp", """            copy.file->read(copy.source.offset+pos,block.data(),count);
            write_all(fd,block,count);
""", """            copy.file->read(copy.source.offset+pos,block.data(),count);
            if (@block-zeroed@ && copied) std::fill_n(block.begin(),std::min<size_t>(count,4096),uint8_t(0));
            if (!(@block-dropped@ && copied)) write_all(fd,block,count);
            if (@block-repeated@ && !copied) write_all(fd,block,count);
"""),
    ("engine.cpp", "    const auto trailing=trailing_metadata(input.master);\n    write_all(fd,trailing,trailing.size());",
     "    const auto trailing=trailing_metadata(input.master);\n    write_all(fd,trailing,trailing.size());\n    if (@trailing-bytes@) write_all(fd,Bytes(8),8);"),
    ("engine.cpp", "    platform::set_attributes(fd,attrs);", "    if (!@attributes-dropped@) platform::set_attributes(fd,attrs);"),
    ("engine.cpp", "    auto ready=destination.prepare_permissions(fd,candidate,master);",
     "    if (@changed-after-check@) write_all(fd,Bytes(1),1);\n    auto ready=destination.prepare_permissions(fd,candidate,master);"),
    ("engine.cpp", "            for (const auto& window:splice->write_windows()) {",
     "            if (@many-sound-dropped@ && splice==input.audio.front()) continue;\n            for (const auto& window:splice->write_windows()) {"),
    ("audio.cpp", "edits.push_back({index,start,start+length,selection.donor_start,",
     "edits.push_back({index,start+@sound-edit-late@,start+length+@sound-edit-late@,selection.donor_start+@sound-source-late@,"),
    ("audio.cpp", "windows.push_back({{chunk.bytes.offset+(first-chunk.first)*width,",
     "windows.push_back({{chunk.bytes.offset+(first-chunk.first+@sound-window-late@)*width,"),
    ("audio.cpp", "routes.push_back({out_slots[channel],in_track,in_slots[channel]});",
     """routes.push_back({@sound-channel@ ? out_slots[channel]^1u : out_slots[channel],in_track,
                                  @sound-source-channel@ ? in_slots[channel]^1u : in_slots[channel]});"""),
    ("audio.cpp", "    const auto width=donor_format(track).frame_bytes();\n    if (wave)",
     "    const auto width=donor_format(track).frame_bytes();\n    first+=@sound-reader-late@;\n    if (wave)"),
    ("mov.cpp", "        t.chunks.push_back({{start,length},sample,count});",
     "        t.chunks.push_back({{start,length},sample+(@sound-chunk-table@ && kind==Audio && j),count});"),
    ("wave.cpp", "            data={pos,size};", "            data={pos+(@wave-data-late@ ? pcm.frame_bytes() : 0),size};"),
    ("mov.cpp", "        pcm.big_endian=!*little_endian;", "        pcm.big_endian=!*little_endian || @sound-byte-order@;"),
    ("audio.cpp", "        const bool swap=input.big_endian!=pcm.big_endian;",
     "        const bool swap=(input.big_endian!=pcm.big_endian)!=bool(@sound-word-swap@);"),
    ("audio.cpp", "            const auto from_start=sample-edit.start,from_end=edit.end-1-sample;",
     """            const auto from_start=sample-edit.start,from_end=edit.end-1-sample;
            if (@sound-last-sample@ && !from_end) { std::copy_n(original+at,word,destination); continue; }"""),
    ("audio.cpp", "            std::copy_n(original+at,word,output+at);",
     "            std::copy_n(original+(@sound-other-channel@ ? i*width : at),word,output+at);"),
    ("audio.cpp", "    const auto numerator=master*(divisor-weight)+donor*weight;",
     "    if (@fade-weight@ && weight) --weight;\n    const auto numerator=master*(divisor-weight)+donor*weight;"),
    ("audio.cpp", "        const auto fade_in=start ? selection.fade : 0;", "        const auto fade_in=start ? selection.fade-@fade-length@ : 0;"),
]
MXF_PICTURE, MXF_SOUND, MXF_FADE = "mxf-picture", "mxf-sound", "mxf-fade"
# Which kinds of repair must refuse each fault.
FAULTS = {
    "edit-one-early": [PICTURE, CODED], "donor-stale-first": [PICTURE, CODED], "donor-one-late": [PICTURE, CODED, CODED_MP4, CODED_H265],
    "resolved-range-late": [PICTURE, CODED], "resolved-source-late": [PICTURE, CODED],
    "resolved-source-group-late": [CODED, CODED_MP4, CODED_H265],
    "coded-times-kept": [CODED, CODED_MP4, CODED_MANY], "coded-times-traded": CODED_ALL, "coded-keyframe-late": CODED_ALL, "coded-keyframe-lost": CODED_ALL,
    "many-donor-one-late": [MANY, CODED_MANY], "many-picture-dropped": [MANY, CODED_MANY], "many-resolved-range-late": [MANY, CODED_MANY],
    "swapped-pictures": COPIED, "picture-offset": COPIED, "sound-offset": COPIED, "other-offset": COPIED,
    "sound-chunks-swapped": COPIED, "other-chunks-swapped": COPIED, "fast-start-offset": COPIED, "sample-size": COPIED, "unindexed-media": COPIED, "index-header": COPIED, "index-description": COPIED,
    "block-zeroed": [PICTURE], "block-dropped": [PICTURE], "block-repeated": [PICTURE], "trailing-bytes": [PICTURE],
    "attributes-dropped": [PICTURE, SOUND, MANY], "changed-after-check": [PICTURE, SOUND, MANY],
    "many-sound-dropped": [MANY], "sound-edit-late": PCM, "sound-source-late": PCM, "sound-window-late": PCM,
    "sound-channel": PCM, "sound-source-channel": PCM, "sound-reader-late": PCM, "sound-chunk-table": PCM,
    "wave-data-late": PCM, "sound-byte-order": PCM, "sound-word-swap": PCM, "sound-last-sample": [SOUND, MANY], "sound-other-channel": PCM,
    "fade-weight": [FADE], "fade-length": [FADE],
}
# An MXF output needs the same refusals. The faults left out act on QuickTime tables.
for name in ("resolved-range-late", "resolved-source-late", "changed-after-check"):
    FAULTS[name] = [*FAULTS[name], MXF_PICTURE]
for name in ("sound-edit-late", "sound-source-late", "sound-window-late", "sound-channel", "sound-source-channel",
             "sound-reader-late", "wave-data-late", "sound-word-swap", "sound-last-sample", "changed-after-check"):
    FAULTS[name] = [*FAULTS[name], MXF_SOUND]
for name in ("sound-reader-late", "fade-weight", "fade-length"):
    FAULTS[name] = [*FAULTS[name], MXF_FADE]


def run(*args, **options):
    reply = subprocess.run(list(map(str, args)), capture_output=True, timeout=900, **options)
    assert reply.returncode == 0, (args, reply.stdout.decode(errors="replace")[-3000:], reply.stderr.decode(errors="replace")[-3000:])
    return reply.stdout


def ffmpeg(*args):
    return run("ffmpeg", "-nostdin", "-v", "error", *args)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cli(binary, *args, fault=None):
    env = dict(os.environ, HOTSPLICE_TEST_FAULT=fault or "")
    reply = subprocess.run(list(map(str, (binary, "--json", *args))), capture_output=True, timeout=120, env=env)
    return reply.returncode, json.loads(reply.stdout) if reply.stdout else {"message": reply.stderr.decode(errors="replace")}


def note(path):
    """Give a file an extended attribute that the output has to carry."""
    if shutil.which("xattr"):
        run("xattr", "-w", "com.example.note", "kept", path)


def build(work, deps):
    """Compile every fault into one scratch engine. An environment variable selects one at run time."""
    source = work / "source"
    source.mkdir()
    for name in ("CMakeLists.txt", "LICENSE", "NOTICE", "THIRD_PARTY_LICENSES.md"):
        shutil.copy2(ROOT / name, source)
    for name in ("cmake", "completions", "docs", "include", "src", "third_party"):
        shutil.copytree(ROOT / name, source / name)
    # The build lists this check. Only the command itself is compiled here.
    (source / "tests").mkdir()
    shutil.copy2(ROOT / "tests/mxf_checks.cpp", source / "tests")
    header = source / "src/platform.hpp"
    header.write_text(header.read_text() + """
#include <cstdlib>
#include <cstring>
namespace patch {
inline unsigned test_fault(const char* name) {
    static const char* chosen=std::getenv("HOTSPLICE_TEST_FAULT");
    return chosen && !std::strcmp(chosen,name);
}
}
""")
    used = set()
    for file, before, after in EDITS:
        path = source / "src" / file
        text = path.read_text()
        assert text.count(before) == 1, f"Source changed. Fix this anchor for src/{file}, found {text.count(before)}: {before}"
        pieces = after.split("@")
        used.update(pieces[1::2])
        pieces[1::2] = [f'test_fault("{name}")' for name in pieces[1::2]]
        path.write_text(text.replace(before, "".join(pieces)))
    assert used == set(FAULTS), used ^ set(FAULTS)
    output = work / "build"
    run("cmake", "-S", source, "-B", output, "-DCMAKE_BUILD_TYPE=Release", f"-DMEDIA_PATCH_DEPS_DIR={deps.resolve()}")
    run("cmake", "--build", output, "--target", "patch_cli", "-j", "4")
    return output / "hotsplice"


PRORES = ["-c:v", "prores_ks", "-threads:v", "1", "-profile:v", "3", "-pix_fmt", "yuv422p10le", "-use_editlist", "0"]
# The encoder places its B pictures by content, so the master and the fix need different display times.
H264 = ["-c:v", "libx264", "-threads:v", "1", "-pix_fmt", "yuv420p",
        "-x264-params", "keyint=12:min-keyint=12:scenecut=0:open-gop=0:bframes=5:b-adapt=2"]
H265 = ["-c:v", "libx265", "-tag:v", "hvc1", "-pix_fmt", "yuv420p",
        "-x265-params", "keyint=12:min-keyint=12:scenecut=0:open-gop=0:bframes=5:b-adapt=2:pools=1:frame-threads=1:log-level=none"]


def movie(path, look, tone, frames, flags="", coding=PRORES):
    """Picture, two PCM tracks in different byte orders, one µ-law track copied as is and linked timecode."""
    seconds = f"{frames / 24:.6f}"
    tones = [f"aevalsrc=0.3*sin(2*PI*{tone+n}*t)|0.2*cos(2*PI*{tone+n+7}*t):s=48000:d={seconds}" for n in (0, 100, 200)]
    ffmpeg("-f", "lavfi", "-i", f"testsrc2=s=96x64:r=24:d={seconds}",
           *[part for source in tones for part in ("-f", "lavfi", "-i", source)],
           "-map", "0:v", "-map", "1:a", "-map", "2:a", "-map", "3:a", "-vf", look,
           *coding, "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
           "-c:a:0", "pcm_s24le", "-c:a:1", "pcm_s24be", "-c:a:2", "pcm_mulaw", "-movie_timescale", "24000",
           "-movflags", "+write_colr" + flags, "-timecode", "01:00:00:00", path)


def coded_mp4(path, look, frames):
    ffmpeg("-f", "lavfi", "-i", "testsrc2=s=96x64:r=24", "-f", "lavfi", "-i", "sine=r=48000", "-frames:v", str(frames), "-vf", look,
           *H264, "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-c:a", "aac", "-shortest", path)


def mxf_movie(path, look, tone, frames):
    """DNxHR picture and two stereo PCM tracks in an OP1a MXF."""
    seconds = f"{frames / 24:.6f}"
    tones = [f"aevalsrc=0.3*sin(2*PI*{tone+n}*t)|0.2*cos(2*PI*{tone+n+7}*t):s=48000:d={seconds}" for n in (0, 100)]
    ffmpeg("-f", "lavfi", "-i", f"testsrc2=s=1920x1080:r=24:d={seconds}",
           *[part for source in tones for part in ("-f", "lavfi", "-i", source)],
           "-map", "0:v", "-map", "1:a", "-map", "2:a", "-frames:v", str(frames),
           "-vf", f"{look},setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709",
           "-c:v", "dnxhd", "-profile:v", "dnxhr_hq", "-pix_fmt", "yuv422p", "-color_primaries", "bt709", "-color_trc", "bt709",
           "-colorspace", "bt709", "-color_range", "tv", "-c:a", "pcm_s24le", "-timecode", "01:00:00:00", "-f", "mxf", path)


class Cases:
    def __init__(self, work, binary):
        self.work, self.plan = work, work / "picture.plan"
        self.master, self.donor, self.wave, self.fixes = (work / n for n in ("master.mov", "donor.mov", "fix.wav", "fixes.json"))
        movie(self.master, "null", 440, 24, "+faststart")
        movie(self.donor, "negate", 660, 12)
        self.mxf_master, self.mxf_donor = work / "master.mxf", work / "donor.mxf"
        mxf_movie(self.mxf_master, "null", 440, 24)
        mxf_movie(self.mxf_donor, "negate", 660, 12)
        # Random words. A neighbouring sample or channel can never pass as the right one.
        noise = random.Random(7)
        raw = work / "fix.raw"
        raw.write_bytes(noise.randbytes(9600 * 6))
        ffmpeg("-f", "s24le", "-ar", "48000", "-ac", "2", "-i", raw, "-c:a", "pcm_s24le", self.wave)
        note(self.master)
        self.coded, self.coded_fix = work / "coded.mov", work / "coded-fix.mov"
        self.coded4, self.coded4_fix = work / "coded.mp4", work / "coded-fix.mp4"
        changed = "negate,hue=H=2*PI*t,noise=alls=40:allf=t:all_seed=5"
        movie(self.coded, "null", 440, 48, "+faststart", H264)
        movie(self.coded_fix, changed, 660, 48, coding=H264)
        self.coded5, self.coded5_fix = work / "coded-h265.mov", work / "coded-h265-fix.mov"
        movie(self.coded5, "null", 440, 48, "+faststart", H265)
        movie(self.coded5_fix, changed, 660, 48, coding=H265)
        coded_mp4(self.coded4, "null", 48)
        coded_mp4(self.coded4_fix, changed, 48)
        for path in (self.coded, self.coded4, self.coded5):
            note(path)
        self.coded_fixes = work / "coded-fixes.json"
        self.coded_fixes.write_text(json.dumps([
            {"kind": "picture", "donor": str(self.coded_fix), "first": 12, "end": 24, "donor_first": 0},
            {"kind": "audio", "donor": str(self.wave), "at_sample": 5000, "donor_first": 40, "samples": 6000, "map": "1.2=1.1"},
            {"kind": "picture", "donor": str(self.coded_fix), "first": 36, "end": 48, "donor_first": 12},
        ]))
        # The plan holds the requested frames. A writer fault acts later, while the plan is applied.
        status, reply = cli(binary, "plan", self.master, self.donor, 4, 9, 2)
        assert status == 0, reply
        self.plan.write_text(reply["plan_text"] + "\n")
        self.fixes.write_text(json.dumps([
            {"kind": "picture", "donor": str(self.donor), "first": 4, "end": 7, "donor_first": 2},
            {"kind": "audio", "donor": str(self.wave), "at_sample": 5000, "donor_first": 40, "samples": 6000, "map": "1.2=1.1"},
            {"kind": "picture", "donor": str(self.donor), "first": 15, "end": 16, "donor_first": 6},
            {"kind": "audio", "donor": str(self.donor), "at_sample": 21000, "donor_first": 900, "samples": 5000,
             "map": "1.1=2.2,2.2=2.1"},
        ]))

    def commands(self, scenario):
        """Routes to a verified file for one kind of repair."""
        m, d, w = self.master, self.donor, self.wave
        if scenario == PICTURE:
            return [("plan", ["apply", self.plan]), ("direct", ["-i", m, "-patch", d, "--in", "4", "--out", "9", "--source-in", "2"])]
        if scenario == MXF_PICTURE:
            return [("direct", ["-i", self.mxf_master, "-patch", self.mxf_donor, "--in", "4", "--out", "9", "--source-in", "2"])]
        if scenario in (CODED, CODED_MP4, CODED_H265):
            m, d = {CODED: (self.coded, self.coded_fix), CODED_MP4: (self.coded4, self.coded4_fix),
                    CODED_H265: (self.coded5, self.coded5_fix)}[scenario]
            return [("direct", ["-i", m, "-patch", d, "--in", "12", "--out", "23", "--source-in", "12"])]
        if scenario == CODED_MANY:
            return [("list", ["splice-many", self.coded, self.coded_fixes])]
        if scenario == MANY:
            return [("list", ["splice-many", m, self.fixes])]
        place = ["-at-sample", "5000", "-from-sample", "40", "-samples", "6000"]
        if scenario in (FADE, MXF_FADE):
            place += ["--fade", "32"]
        if scenario in (MXF_SOUND, MXF_FADE):
            m, d = self.mxf_master, self.mxf_donor
        return [("wave", ["audio", "-i", m, "-audio", w, "-map-a", "1.2=1.1", *place]),
                ("movie", ["audio", "-i", m, "-audio", d, "-map-a", "1.1=2.2", "-map-a", "2.2=2.1", *place]),
                ("mxf", ["audio", "-i", m, "-audio", self.mxf_donor, "-map-a", "2.1=1.2", *place])]

    def write(self, binary, scenario, name, fault=None):
        for route, command in self.commands(scenario):
            output = self.work / f"{name}-{scenario}-{route}.{'mxf' if scenario.startswith('mxf') else 'mp4' if scenario == CODED_MP4 else 'mov'}"
            yield route, output, cli(binary, *command, output, fault=fault)


def writer_faults(options, work):
    binary = options.instrumented or build(work, options.deps)
    cases = Cases(work, options.binary)
    good = {}
    for scenario in (PICTURE, SOUND, FADE, MANY, *CODED_ALL, MXF_PICTURE, MXF_SOUND, MXF_FADE):
        for (route, output, (status, reply)), (_, shipped, (plain, _)) in zip(
                cases.write(binary, scenario, "good"), cases.write(options.binary, scenario, "shipped")):
            assert status == plain == 0, (scenario, route, reply)
            good[scenario, route] = sha(output)
            assert sha(shipped) == good[scenario, route], "The scratch engine must write the same bytes as the shipped one."
    print(f"PASS clean writes with every fault switched off, {len(good)} routes", flush=True)

    def attempt(case):
        """Return the refused and escaped routes. Every fault must change what at least one route writes."""
        name, scenario = case
        lines, escaped, refused = [], [], 0
        for route, output, (status, reply) in cases.write(binary, scenario, name, fault=name):
            label = f"{name:26} {scenario}/{route}"
            if status:
                assert not output.exists(), label
                lines.append(f"  refused {label}: status {status}, {reply.get('message', '')[:120]}")
                refused += 1
                continue
            same = sha(output) == good[scenario, route] and name != "attributes-dropped"
            lines.append(f"  {'no change' if same else 'ESCAPED'} {label}")
            if not same:
                escaped.append(label)
            output.unlink()
        return lines, escaped, refused, None if escaped or refused else f"{name} in {scenario}"

    cases_to_run = [(name, scenario) for name, scenarios in FAULTS.items() for scenario in scenarios
                    if not options.only or name in options.only]
    escaped, refused, idle = [], 0, []
    with ThreadPoolExecutor(options.jobs) as pool:
        for lines, wrong, count, unused in pool.map(attempt, cases_to_run):
            print(*lines, sep="\n", flush=True)
            escaped += wrong
            refused += count
            idle += [unused] if unused else []
    assert not idle, f"These faults never changed the output, so they prove nothing: {idle}"
    assert not list(work.glob(".media-patch-*")), "A refused repair left a temporary file."
    assert not escaped or options.baseline, f"{len(escaped)} wrong files passed verification: {escaped}"
    print(f"{'BASELINE' if escaped else 'PASS'} writer faults: {refused} refused, {len(escaped)} escaped", flush=True)


def output_damage(options, work):
    """Change a finished file and require the standalone check to refuse it."""
    binary = options.binary
    cases = Cases(work, options.binary)
    for scenario, planner in ((PICTURE, ["plan", cases.master, cases.donor, 4, 9, 2]), (MANY, ["plan-many", cases.master, cases.fixes]),
                              (CODED, ["plan", cases.coded, cases.coded_fix, 12, 24, 12]),
                              (CODED_MP4, ["plan", cases.coded4, cases.coded4_fix, 12, 24, 12]),
                              (CODED_H265, ["plan", cases.coded5, cases.coded5_fix, 12, 24, 12]),
                              (CODED_MANY, ["plan-many", cases.coded, cases.coded_fixes])):
        plan = work / f"{scenario}.plan"
        status, reply = cli(binary, *planner)
        assert status == 0, reply
        plan.write_text(reply["plan_text"] + "\n")
        output = work / f"{scenario}-repaired.{'mp4' if scenario == CODED_MP4 else 'mov'}"
        status, reply = cli(binary, "apply", plan, output)
        assert status == 0, reply
        data = output.read_bytes()
        media = next((begin, end) for kind, begin, end in atoms(data, 0, len(data)) if kind == "mdat")
        index = [i for i in range(len(data)) if not media[0] <= i < media[1]]
        if options.quick:
            index = index[::7]
        chooser = random.Random(1129)
        damage = [(f"index byte {i}", i, bytes([data[i] ^ (1 << (i % 8))])) for i in index]
        places = [media[0], media[1] - 1, *chooser.sample(range(*media), 400)]
        damage += [(f"media byte {i}", i, bytes([data[i] ^ 1])) for i in places]
        for size in (512, 4096):
            damage += [(f"{size} zeros at {i}", i, bytes(size)) for i in chooser.sample(range(media[0], media[1] - size), 12)]
        whole = [("last byte missing", data[:-1]), ("last block missing", data[:-4096]), ("extra byte", data + b"\0"),
                 ("extra free box", data + b"\0\0\0\x08free"), ("extra empty media", data + b"\0\0\0\x08mdat"),
                 ("empty", b""), ("unrepaired master", Path(planner[1]).read_bytes())]

        def attempt(item):
            name, *change = item
            path = work / f"damage-{hashlib.sha256(name.encode()).hexdigest()[:16]}.mov"
            if len(change) == 1:
                path.write_bytes(change[0])
            else:
                at, value = change
                if data[at:at + len(value)] == value:
                    return name, None, {}
                path.write_bytes(data[:at] + value + data[at + len(value):])
            note(path)
            status, reply = cli(binary, "verify", plan, path)
            path.unlink()
            return name, status, reply.get("result") or {}

        # An undamaged copy made the same way must pass. Otherwise every refusal could have another cause.
        assert attempt(("control", data))[1] == 0
        with ThreadPoolExecutor(options.jobs) as pool:
            results = [entry for entry in pool.map(attempt, damage + whole) if entry[1] is not None]
        passed = [name for name, status, reply in results if status == 0 or reply.get("media_verified")]
        assert not passed or options.baseline, f"{scenario}: {len(passed)} damaged files passed: {passed[:40]}"
        print(f"{'BASELINE' if passed else 'PASS'} {scenario}: {len(results) - len(passed)} damaged copies refused, "
              f"{len(index)} index and header bytes among them, {len(passed)} passed {passed[:40]}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--deps", type=Path, help="Pinned dependency prefix for the instrumented build")
    parser.add_argument("--instrumented", type=Path, help="Reuse an instrumented build")
    parser.add_argument("--only", nargs="*", help="Run these writer faults")
    parser.add_argument("--baseline", action="store_true", help="List faults that escape without failing")
    parser.add_argument("--quick", action="store_true", help="Damage one index byte in seven")
    parser.add_argument("--jobs", type=int, default=6, help="Repairs or checks to run at once")
    parser.add_argument("--part", choices=("writer", "output"))
    options = parser.parse_args()
    options.binary = options.binary.resolve()
    options.instrumented = options.instrumented and options.instrumented.resolve()
    options.work = options.work.resolve()
    options.work.mkdir()
    for part, test in (("writer", writer_faults), ("output", output_damage)):
        if options.part in (None, part):
            folder = options.work / part
            folder.mkdir()
            test(options, folder)
