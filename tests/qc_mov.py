# SPDX-License-Identifier: GPL-3.0-only
"""Compare repaired MOVs to their masters with independent tools. Inputs are read-only."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes
from fractions import Fraction
from functools import lru_cache
from hashlib import sha256
import json
import mmap
from pathlib import Path
import re
import shutil
import struct
import subprocess

CONTAINERS = {"moov", "trak", "mdia", "minf", "stbl", "dinf", "edts", "tref", "gmhd"}
SAMPLE_TAGS = {"colr", "mdcv", "clli", "clap", "pasp", "fiel", "gama", "chan"}
MI_FIELDS = {
    "Format", "Format_Profile", "Format_Level", "CodecID", "CodecID_Compatible", "Duration",
    "FrameRate", "FrameRate_Mode", "FrameCount", "Width", "Height", "Stored_Width", "Stored_Height",
    "PixelAspectRatio", "DisplayAspectRatio", "ScanType", "ScanOrder", "ColorSpace", "ChromaSubsampling",
    "BitDepth", "colour_description_present", "colour_range", "colour_primaries", "transfer_characteristics",
    "matrix_coefficients", "MasteringDisplay_ColorPrimaries", "MasteringDisplay_Luminance",
    "MaxCLL", "MaxFALL", "HDR_Format", "Channels", "ChannelPositions", "ChannelLayout",
    "SamplingRate", "Language", "Title", "TimeCode_FirstFrame", "TimeCode_LastFrame",
    "TimeCode_DropFrame", "TimeCode_Striped", "Source_Duration", "Delay", "Delay_Source",
}


def run(*args, timeout=150):
    return subprocess.run(args, capture_output=True, timeout=timeout)


def checked(*args, timeout=150):
    result = run(*args, timeout=timeout)
    if result.returncode or result.stderr:
        raise ValueError(f"{args[0]} status {result.returncode}: {result.stderr.decode(errors='replace').strip()}")
    return result.stdout


def atoms(data, start, end, *, sample_padding=False):
    while start < end:
        if sample_padding and end - start == 4 and data[start:end] == b"\0"*4:
            return
        if end - start < 8:
            raise ValueError("Truncated MOV atom header")
        size, kind = struct.unpack_from(">I4s", data, start)
        header = 8
        if size == 1:
            if end - start < 16:
                raise ValueError("Truncated extended MOV atom header")
            size, = struct.unpack_from(">Q", data, start + 8)
            header = 16
        if size == 0:
            size = end - start
        if size < header or size > end - start:
            raise ValueError("Invalid MOV atom extent")
        yield kind.decode("latin1"), start + header, start + size
        start += size


def atom_report(path, picture_change):
    def nested(data, start, end, video=False):
        result = []
        for kind, at, stop in atoms(data, start, end):
            payload = data[at:stop] if kind not in CONTAINERS else None
            if kind == "trak":
                mdia = next((a, b) for name, a, b in atoms(data, at, stop) if name == "mdia")
                handler = next(a for name, a, _ in atoms(data, *mdia) if name == "hdlr")
                video = data[handler + 8:handler + 12] == b"vide"
            if kind in CONTAINERS:
                result.append([kind, nested(data, at, stop, video)])
            elif picture_change and kind in ("stco", "co64"):
                result.append(["chunk-offsets", payload[:8].hex()])
            elif picture_change and video and kind == "stsz":
                result.append([kind, payload[:4].hex(), payload[8:12].hex()])
            elif kind == "stsd" and video:
                tags = []
                for _, entry, end_entry in atoms(data, at + 8, stop):
                    for name, begin_tag, end_tag in atoms(data, entry + 78, end_entry, sample_padding=True):
                        if name in SAMPLE_TAGS:
                            tags.append([name, data[begin_tag:end_tag].hex()])
                result.append([kind, sha256(payload).hexdigest(), tags])
            else:
                result.append([kind, sha256(payload).hexdigest()])
        return result

    with Path(path).open("rb") as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
        top = list(atoms(data, 0, len(data)))
        order = [kind for kind, _, _ in top]
        if not order or order[0]!="ftyp" or order.count("mdat")!=1 or order.count("moov")!=1:
            raise ValueError("Unexpected MOV top-level structure")
        semantic = []
        physical = []
        for kind, at, end in top:
            physical.append([kind, at, end])
            if kind == "moov":
                semantic.append([kind, nested(data, at, end)])
            elif kind not in ("mdat", "wide", "free"):
                semantic.append([kind, sha256(data[at:end]).hexdigest()])
        # File-level meta may move across the media/metadata boxes on rewrap.
        semantic.sort(key=lambda value: value[0])
        return semantic, physical, order.index("moov") < order.index("mdat")


@lru_cache(maxsize=32)
def probe(path):
    return json.loads(checked("ffprobe", "-v", "error", "-show_streams", "-show_format", "-show_packets",
                              "-show_data_hash", "sha256", "-of", "json", path))


def stream_signature(stream):
    return {key: value for key, value in stream.items() if key not in ("bit_rate", "max_bit_rate")}


def signatures(probe_data):
    return (
        {key: value for key, value in probe_data["format"].items()
         if key not in ("filename", "size", "bit_rate", "probe_score")},
        [stream_signature(stream) for stream in probe_data["streams"]],
    )


def is_picture(stream):
    return stream["codec_type"] == "video" and not stream.get("disposition",{}).get("attached_pic",0)


def packets(probe_data, index, include_data=True):
    return [{key: value for key, value in packet.items()
             if key != "pos" and (include_data or key not in ("size", "data_hash"))}
            for packet in probe_data.get("packets", []) if packet["stream_index"] == index]


def display_indices(raw, frame_count):
    # An edit can expose seven of eight stored samples. Trust the decoder's
    # displayed count, then find those packets by their edited timing.
    if len(raw) == frame_count:
        return list(range(frame_count))
    indices = [i for i, packet in enumerate(raw)
               if "D" not in packet["flags"] and packet.get("pts",0)>=0]
    if len(indices) != frame_count:
        raise ValueError(f"Cannot map {len(raw)} packets to {frame_count} decoded pictures")
    return indices


@lru_cache(maxsize=20)
def decode(path, pixel):
    args = ["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-err_detect", "explode", "-threads", "2",
            "-i", path, "-map", "0:V:0", "-map", "0:a?", "-c:v", "rawvideo", "-threads:v", "1"]
    args += ["-pix_fmt", pixel, "-f", "framehash", "-"]
    output = checked(*args, timeout=240).decode()
    rows = [line.split(",") for line in output.splitlines() if not line.startswith("#")]
    return tuple(row[-1].strip() for row in rows if row[0].strip() == "0")


@lru_cache(maxsize=24)
def pcm(path, track):
    info = [s for s in probe(path)["streams"] if s["codec_type"] == "audio"][track]
    fmt = re.fullmatch(r"pcm_([sf])(16|24|32)(le|be)", info["codec_name"])
    if not fmt:
        raise ValueError(f"Unsupported QC PCM descriptor {info['codec_name']}")
    style, bits, endian = fmt.groups()
    width = int(bits) // 8
    raw = checked("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-map",
                  f"0:a:{track}", "-c:a", "copy", "-f", "data", "-")
    return raw, info["channels"], width, endian, style, info["sample_rate"]


def audio_compare(master, output, track, edits):
    original, channels, word, endian, style, rate = pcm(master, track)
    delivered = pcm(output, track)
    if delivered[1:] != (channels, word, endian, style, rate):
        raise ValueError(f"PCM track {track + 1} descriptor changed")
    expected = bytearray(original)
    ranges = []
    for edit in edits:
        if edit["source_track"]<1:
            raise ValueError(f"PCM track {track + 1} plan targets an invalid donor track")
        source, count, width, order, source_style, source_rate = pcm(edit["donor"], edit["source_track"]-1)
        if (word, style, rate) != (width, source_style, source_rate):
            raise ValueError(f"PCM track {track + 1} donor format differs")
        start, end = edit["first"], edit["end"]
        channel, source_channel, source_first = edit["channel"], edit["source_channel"], edit["source_first"]
        ramp = edit.get("fade", 0)
        if not (1<=channel<=channels and 1<=source_channel<=count and
                0<=start<end<=len(original)//(word*channels) and
                0<=source_first<=len(source)//(word*count)-(end-start) and
                (ramp==0 or 2<=ramp<=end-start and style=="s")):
            raise ValueError(f"PCM track {track + 1} plan exceeds a source or has an invalid fade")
        if any(channel==other_channel and start<other_end and other_start<end
               for other_channel, other_start, other_end in ranges):
            raise ValueError(f"PCM track {track + 1} plan has overlapping channel ranges")
        ranges.append((channel,start,end))
        for sample in range(start, end):
            to = (sample * channels + channel - 1) * word
            at = ((source_first + sample - start) * count + source_channel - 1) * word
            value = source[at:at+word]
            if endian != order:
                value = value[::-1]
            if ramp:
                from_in = sample - start if start else ramp
                from_out = end - 1 - sample if end < len(original)//(word*channels) else ramp
                weight = min(from_in, from_out)
                if weight < ramp:
                    byte_order = "little" if endian == "le" else "big"
                    base = int.from_bytes(original[to:to+word], byte_order, signed=True)
                    donor = int.from_bytes(value, byte_order, signed=True)
                    numerator = base*(ramp-1-weight) + donor*weight
                    magnitude, remainder = divmod(abs(numerator), ramp-1)
                    if remainder*2 > ramp-1 or (remainder*2 == ramp-1 and magnitude % 2):
                        magnitude += 1
                    mixed = -magnitude if numerator < 0 else magnitude
                    value = mixed.to_bytes(word, byte_order, signed=True)
            expected[to:to+word] = value
    if delivered[0] != expected:
        raise ValueError(f"PCM track {track + 1} differs from the planned sample/channel map")


def load_mediainfo(library):
    dll = ctypes.CDLL(str(library))
    for method, args, result in (
        ("New", [], ctypes.c_void_p), ("Delete", [ctypes.c_void_p], None),
        ("Open", [ctypes.c_void_p, ctypes.c_char_p], ctypes.c_size_t),
        ("Option", [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p], ctypes.c_char_p),
        ("Inform", [ctypes.c_void_p, ctypes.c_size_t], ctypes.c_char_p),
    ):
        function = getattr(dll, f"MediaInfoA_{method}")
        function.argtypes, function.restype = args, result

    def inspect(path):
        handle = dll.MediaInfoA_New()
        if not handle:
            raise ValueError("MediaInfo could not create a handle")
        try:
            dll.MediaInfoA_Option(handle, b"Inform", b"JSON")
            if not dll.MediaInfoA_Open(handle, path.encode("utf-8")):
                raise ValueError("MediaInfo could not open the movie")
            decoded = json.loads(dll.MediaInfoA_Inform(handle, 0))
            return [{key: value for key, value in track.items() if key == "@type" or key in MI_FIELDS}
                    for track in decoded["media"]["track"]]
        finally:
            dll.MediaInfoA_Delete(handle)
    return inspect


def native_semantics(value):
    if isinstance(value, dict):
        return {key: native_semantics(item) for key, item in value.items()}
    if isinstance(value, list):
        return [native_semantics(item) for item in value]
    if isinstance(value, str):
        time = re.fullmatch(r"(-?\d+)/(\d+) flags=(\d+)",value)
        if time and int(time[2]):
            # AVFoundation can choose the timescale of either track for the
            # same movie duration. Preserve flags and compare rational times.
            return str(Fraction(int(time[1]),int(time[2]))) + " flags=" + time[3]
    return value


def pair(case, mediainfo, avfoundation, exiftool):
    master, output = case["master"], case["output"]
    result = {"case": case["name"], "source": case["source"], "operation": case["operation"],
              "master": master, "output": output, "findings": [], "limits": [],
              "expected_findings": case.get("expected_findings", [])}
    def check(name, function):
        try:
            result[name] = function()
        except (KeyError, OSError, ValueError, TypeError, IndexError, StopIteration, subprocess.TimeoutExpired) as error:
            result["findings"].append(f"{name}: {error}")

    pictures, audio = case.get("picture", []), case.get("audio", [])

    def container():
        source, layout, faststart = atom_report(master, bool(pictures))
        final, final_layout, final_faststart = atom_report(output, bool(pictures))
        if source != final:
            # Preserve the independent trees in the failure receipt for triage.
            result["atom_difference"] = [source, final]
            raise ValueError("Retained MOV atom payloads differ")
        if faststart != final_faststart or (not pictures and layout != final_layout):
            raise ValueError("MOV layout changed outside an approved picture rewrap")
        return {"faststart": faststart, "master_atoms": layout, "output_atoms": final_layout}
    check("atoms", container)

    def demux():
        source, final = probe(master), probe(output)
        before, after = signatures(source), signatures(final)
        if before != after:
            result["ffprobe_difference"] = [before, after]
            raise ValueError("Format or stream descriptors differ")
        audio_tracks = 0
        count = sum(stream["codec_type"]=="audio" for stream in source["streams"])
        if any(not 1<=edit["track"]<=count for edit in audio):
            raise ValueError("PCM plan targets an absent track")
        for stream in source["streams"]:
            index, kind = stream["index"], stream["codec_type"]
            altered_picture = bool(pictures) and is_picture(stream)
            altered_audio = kind == "audio" and any(edit["track"] == audio_tracks+1 for edit in audio)
            old, new = (packets(data, index, not altered_audio and not altered_picture)
                        for data in (source, final))
            if old != new:
                raise ValueError(f"Unexpected packet data, timing or flags on stream {index}")
            if altered_picture:
                master_packets = packets(source,index)
                output_packets = packets(final,index)
                visible = display_indices(master_packets,len(decode(master,stream["pix_fmt"])))
                expected_hashes = [packet["data_hash"] for packet in master_packets]
                for edit in pictures:
                    donor = probe(edit["donor"])
                    track = next(track["index"] for track in donor["streams"] if is_picture(track))
                    donor_packets = packets(donor,track)
                    donor_visible = display_indices(donor_packets,len(decode(edit["donor"],stream["pix_fmt"])))
                    if edit["end"] > len(visible) or edit["source_first"]+edit["end"]-edit["first"] > len(donor_visible):
                        raise ValueError(f"Plan exceeds displayed master or donor packet count on stream {index}")
                    for j in range(edit["first"],edit["end"]):
                        selected = donor_visible[edit["source_first"]+j-edit["first"]]
                        expected_hashes[visible[j]] = donor_packets[selected]["data_hash"]
                if expected_hashes != [packet["data_hash"] for packet in output_packets]:
                    raise ValueError("Compressed video packets differ from the frame map")
            if altered_audio:
                audio_compare(master, output, audio_tracks, [e for e in audio if e["track"] == audio_tracks+1])
            if kind == "audio":
                audio_tracks += 1
        return before
    check("ffprobe", demux)

    def decoded():
        video = next(s for s in probe(master)["streams"] if is_picture(s))
        pixel = video["pix_fmt"]
        original, final = decode(master, pixel), decode(output, pixel)
        expected = list(original)
        occupied = set()
        for edit in pictures:
            first, end, start = edit["first"], edit["end"], edit["source_first"]
            donor = decode(edit["donor"], pixel)
            if not (0 <= first < end <= len(expected) and 0 <= start <= len(donor)-(end-first)):
                raise ValueError("Displayed picture edit exceeds a source")
            target = set(range(first, end))
            if occupied & target:
                raise ValueError("Picture edits overlap")
            occupied |= target
            expected[first:end] = donor[start:start+end-first]
        if tuple(expected) != final:
            changed = [i for i, (a, b) in enumerate(zip(expected, final)) if a != b]
            raise ValueError(f"Decoded frame count or source differs, first mismatches {changed[:8]}")
        return {"frames": len(final), "picture_joins": [[e["first"], e["end"]] for e in pictures]}
    check("ffmpeg_decode", decoded)

    if mediainfo:
        def media():
            before, after = mediainfo(master), mediainfo(output)
            if before != after:
                result["mediainfo_difference"] = [before, after]
                raise ValueError("MediaInfo retained descriptors differ")
            return before
        check("mediainfo", media)
    if exiftool:
        def exif():
            fields = ["-MajorBrand", "-CompatibleBrands", "-MediaDuration", "-TrackDuration",
                      "-MediaTimeScale", "-ColorPrimaries", "-TransferCharacteristics",
                      "-MatrixCoefficients", "-HandlerType", "-HandlerDescription", "-MediaLanguageCode",
                      "-VideoFrameRate", "-VideoFieldOrder", "-AudioChannels", "-AudioSampleRate",
                      "-Timecode", "-G1", "-a", "-s", "-j"]
            old, new = json.loads(checked(exiftool, *fields, master, output))
            for document in (old, new):
                document.pop("SourceFile")
            if old != new:
                result["exiftool_difference"] = [old, new]
                raise ValueError("ExifTool retained descriptors differ")
            return old
        check("exiftool", exif)
    if avfoundation:
        def native():
            options = ["--export"] if case.get("native_export") else []
            source, final = map(json.loads, checked(avfoundation, *options, master, output, timeout=180).splitlines())
            result["avfoundation"] = [source, final]
            if native_semantics(source) != native_semantics(final):
                raise ValueError("AVFoundation master/output observations differ")
            errors = []
            if "error" in source:
                errors.append(source["error"])
            if source.get("playable") is False:
                errors.append("Asset is not declared playable")
            if source.get("exportable") is False:
                errors.append("Asset is not declared exportable")
            for track in source.get("tracks", []):
                if "error" in track.get("decode", {}):
                    errors.append(f"track {track['id']}: {track['decode']['error']}")
            if "error" in source.get("export", {}):
                errors.append(source["export"]["error"])
            result["limits"].extend("AVFoundation master and output: " + error for error in errors)
            return [source, final]
        check("avfoundation", native)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("matrix", type=Path)
    parser.add_argument("report", type=Path)
    parser.add_argument("--mediainfo-library", type=Path)
    parser.add_argument("--avfoundation")
    parser.add_argument("--jobs", type=int, default=2, choices=range(1, 5))
    args = parser.parse_args()
    cases = json.loads(args.matrix.read_text())
    if not cases or len({case["name"] for case in cases}) != len(cases):
        parser.error("the matrix must contain uniquely named cases")
    exiftool = shutil.which("exiftool")
    if args.avfoundation and not Path(args.avfoundation).is_file():
        parser.error("build the AVFoundation probe before running this check")
    media = load_mediainfo(args.mediainfo_library) if args.mediainfo_library else None
    tools = {"ffprobe": checked("ffprobe","-version").decode().splitlines()[0],
             "ffmpeg": checked("ffmpeg","-version").decode().splitlines()[0],
             "exiftool": exiftool, "mediainfo": str(args.mediainfo_library) if media else None,
             "avfoundation": args.avfoundation}
    with args.report.open("x", encoding="utf-8") as report, ThreadPoolExecutor(max_workers=args.jobs) as workers:
        report.write(json.dumps({"tools": tools}) + "\n")
        for result in workers.map(lambda case: pair(case, media, args.avfoundation, exiftool), cases):
            expected = result["expected_findings"]
            findings = result["findings"]
            if expected:
                result["accepted"] = all(any(finding.startswith(required) for finding in findings)
                                         for required in expected)
            else:
                result["accepted"] = not findings
            # Persist the verdict as well as the independent observations.
            report.write(json.dumps(result) + "\n")
            report.flush()
            print("PASS" if result["accepted"] else "FAIL",result["case"],*findings,flush=True)
    return int(any(not json.loads(line).get("accepted",True) for line in args.report.read_text().splitlines()))


if __name__ == "__main__":
    raise SystemExit(main())
