# SPDX-License-Identifier: GPL-3.0-only
"""Generate ProRes raster delivery controls, repair them, and record a QC matrix."""

import argparse
from fractions import Fraction
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import wave

from qc_matrix import case, saved
from qc_mov import atoms, probe

# label, coded raster, exact rate, sample aspect, centered clean aperture, field order, profile
RASTERS = (
    ("480p", "720x480", "30000/1001", "32/27", (704, 480), "", 3),
    ("486i", "720x486", "30000/1001", "10/11", (704, 480), "top", 3),
    ("576i", "720x576", "25", "16/15", (704, 576), "bottom", 3),
    ("540p", "960x540", "24", "1/1", None, "", 3),
    ("720p", "1280x720", "60000/1001", "1/1", None, "", 3),
    ("1080p", "1920x1080", "24", "1/1", None, "", 3),
    ("1080i", "1920x1080", "30000/1001", "1/1", None, "top", 3),
    ("dci2k", "2048x1080", "24", "1/1", None, "", 3),
    ("uhd", "3840x2160", "24", "1/1", None, "", 3),
    ("dci4k", "4096x2160", "24", "1/1", None, "", 3),
    ("uhd8k", "7680x4320", "24", "1/1", None, "", 3),
    ("dci8k", "8192x4320", "24", "1/1", None, "", 5),
)


def command(*args, time_child=False, status=0):
    timed = time_child and sys.platform == "darwin"
    prefix = ["/usr/bin/time", "-l"] if timed else []
    start = time.monotonic()
    reply = subprocess.run([*prefix, *args], capture_output=True, timeout=900)
    elapsed = time.monotonic() - start
    if reply.returncode != status:
        raise RuntimeError(f"{args}: status {reply.returncode}: {reply.stderr.decode(errors='replace')}")
    peak = re.search(rb"(\d+) +maximum resident set size", reply.stderr) if timed else None
    return reply.stdout, {"seconds": round(elapsed, 3), "max_rss_bytes": int(peak[1]) if peak else None}


def box(kind, payload):
    return struct.pack(">I4s", len(payload)+8, kind) + payload


def add_aperture(path, aperture):
    data = path.read_bytes()
    replaced = 0

    def rewrite(kind, start, end):
        nonlocal replaced
        payload = data[start:end]
        if kind in ("moov", "trak", "mdia", "minf", "stbl"):
            payload = b"".join(rewrite(*atom) for atom in atoms(data, start, end))
        elif kind == "stsd":
            for entry, begin, stop in atoms(data, start+8, end):
                if entry != "apch":
                    continue
                assert begin == start+16 and stop == end
                body = data[begin:stop]
                payload = payload[:8] + box(b"apch", body + box(b"clap", struct.pack(
                    ">8I", aperture[0], 1, aperture[1], 1, 0, 1, 0, 1)))
                replaced += 1
        return box(kind.encode("latin1"), payload)

    top = list(atoms(data, 0, len(data)))
    kind, start, end = top[-1]
    assert kind == "moov"
    result = data[:start-8] + rewrite(kind, start, end)
    assert replaced == 1
    path.write_bytes(result)


def movie(path, spec, donor):
    _, raster, rate, aspect, aperture, fields, profile = spec
    fps = Fraction(rate)
    input_rate = fps * (2 if fields else 1)
    samples = round(5*48000/fps)
    filters = [f"setsar={aspect}"]
    if fields:
        filters.insert(0, f"tinterlace=interleave_{fields}")
    filters.append("trim=end_frame=5")
    if donor:
        filters.append("hflip")
    pixel = "yuv444p10le" if profile == 5 else "yuv422p10le"
    args = ["ffmpeg", "-n", "-nostdin", "-v", "error", "-filter_threads", "2",
            "-f", "lavfi", "-i", f"testsrc2=s={raster}:r={input_rate}",
            "-f", "lavfi", "-i", f"aevalsrc=0.1*sin(1000*t)|0.05*cos(1500*t):s=48000,atrim=end_sample={samples}",
            "-map", "0:v:0", "-map", "1:a:0", "-vf", ",".join(filters), "-c:v", "prores_ks",
            "-profile:v", str(profile), "-pix_fmt", pixel, "-threads:v", "2", "-c:a", "pcm_s24le",
            "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+write_colr",
            "-movie_timescale", "120000", "-use_editlist", "0", "-timecode", "01:00:00:00"]
    if fields:
        args += ["-flags:v", "+ildct", "-field_order", "tt" if fields == "top" else "bb"]
    _, metric = command(*args, path, time_child=True)
    if aperture:
        add_aperture(path, aperture)
    info = next(stream for stream in probe(str(path))["streams"] if stream["codec_type"] == "video")
    assert f"{info['width']}x{info['height']}" == raster
    assert Fraction(info["sample_aspect_ratio"].replace(":", "/")) == Fraction(aspect), info
    assert info["field_order"] in {"": ("progressive",), "top": ("tt", "tb"), "bottom": ("bb", "bt")}[fields], info
    return metric


def check_raster_cap(binary, master, malformed):
    data = bytearray(master.read_bytes())
    container = (0,len(data))
    for tag in ("moov","trak","mdia","minf","stbl","stsd"):
        container = next((lo,hi) for kind,lo,hi in atoms(data,*container) if kind == tag)
    entry, end = container
    kind, begin, _ = next(atoms(data,entry+8,end))
    assert kind == "ap4x"
    assert struct.unpack_from(">HH",data,begin+24) == (8192,4320)
    struct.pack_into(">H",data,begin+26,4322)
    malformed.write_bytes(data)
    reply = json.loads(command(binary,"--json","describe",malformed,status=3)[0])
    assert "unsupported ProRes raster" in reply["message"], reply


def usage(path):
    info = path.stat()
    return {"logical_bytes": info.st_size,
            "allocated_bytes": info.st_blocks*512 if hasattr(info, "st_blocks") else None}


def check_free(path, planned=0):
    if shutil.disk_usage(path).free < (40 << 30) + planned:
        raise RuntimeError("This test requires 40 GiB free after the planned write.")


def repair(binary, folder, label, master, edits, metrics):
    manifest = folder / (label + "-fixes.json")
    plan = folder / (label + "-plan.json")
    output = folder / (label + ".mov")
    manifest.write_text(json.dumps(edits), encoding="utf-8")
    text, metrics["plan"] = command(binary, "plan-many", master, manifest, time_child=True)
    plan.write_bytes(text)
    preview = json.loads(command(binary, "--json", "apply", "--dry-run", plan, output)[0])["result"]
    assert not output.exists() and preview["dry_run"]
    check_free(folder, preview["output_bytes"])
    response, metrics["apply_full"] = command(binary, "--json", "apply", "--full-decode", plan, output, time_child=True)
    assert json.loads(response)["result"]["media_verified"]
    response, metrics["verify_full"] = command(binary, "--json", "verify", "--full-decode", plan, output, time_child=True)
    assert json.loads(response)["result"]["media_verified"]
    metrics["output"] = usage(output)
    assert metrics["output"]["logical_bytes"] == preview["output_bytes"]
    source, picture, audio = saved(plan)
    return case(folder.name + "/" + label, source, output, picture, audio, native_export=True,
                operation="mixed-picture-pcm" if picture else "pcm-only")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--case", action="append", choices=[spec[0] for spec in RASTERS])
    options = parser.parse_args()
    binary = options.binary.resolve()
    work = options.work.resolve()
    work.mkdir()
    donor_pcm = work/"patch.wav"
    with wave.open(str(donor_pcm), "wb") as audio:
        audio.setparams((1,3,48000,256,"NONE","not compressed"))
        audio.writeframes(bytes((1,2,3))*256)
    rows = []
    with (work/"metrics.ndjson").open("x", encoding="utf-8") as metrics:
        for spec in RASTERS:
            label, raster, *_ = spec
            if options.case and label not in options.case:
                continue
            check_free(work)
            folder = work/label
            folder.mkdir()
            master, donor = folder/"master.mov", folder/"donor.mov"
            data = {"case": label, "raster": raster, "encode_master": movie(master, spec, False),
                    "encode_donor": movie(donor, spec, True), "master": usage(master), "donor": usage(donor),
                    "available_bytes_start": shutil.disk_usage(work).free}
            picture = json.loads(command(binary, "--json", "describe", master)[0])["result"]["picture"]
            assert picture["scan"] == {"": "Progressive", "top": "Top field first",
                                       "bottom": "Bottom field first"}[spec[5]], picture
            video = [dict(kind="picture", donor=str(donor), first=first, end=first+1, donor_first=first+1)
                     for first in (1,3)]
            audio = [dict(kind="audio", donor=str(donor_pcm), at_sample=position, donor_first=12,
                          samples=48, map=f"1.{channel}=1.1") for position, channel in ((120,1),(250,2))]
            for name, edits in (("mixed", video+audio), ("pcm", audio)):
                data[name] = {}
                rows.append(repair(binary,folder,name,master,edits,data[name]))
            if label == "dci8k":
                check_raster_cap(binary,master,folder/"above-raster-cap.mov")
                data["above_area_limit_refused"] = True
            data["available_bytes_end"] = shutil.disk_usage(work).free
            metrics.write(json.dumps(data)+"\n")
            metrics.flush()
            print("PASS",label,raster,flush=True)
    (work/"matrix.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
