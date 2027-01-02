# SPDX-License-Identifier: GPL-3.0-only
"""Exercise mixed repair, independent source checks and unpublished failure paths."""
import argparse
import hashlib
import json
import os
from fractions import Fraction
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import time

import dnx_mov as dnx
from qc_mov import atom_report, atoms


def run(*args, **options):
    return subprocess.run(args, check=True, capture_output=True, timeout=90, **options).stdout


def ffmpeg(*args):
    return run("ffmpeg", "-nostdin", "-v", "error", *args)


def movie(path, rate, clock, pattern, frequency, faststart=False, codec="pcm_s24le"):
    ffmpeg("-f", "lavfi", "-i", f"{pattern}=s=96x64:r={rate}:d=0.6",
           "-f", "lavfi", "-i", f"aevalsrc=0.3*sin(2*PI*{frequency}*t)|0.2*cos(2*PI*{frequency+11}*t):s=48000:d=0.6",
           "-c:v", "prores_ks", "-threads:v", "1", "-profile:v", "3", "-pix_fmt", "yuv422p10le",
           "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
           "-c:a", codec, "-movie_timescale", "120000", "-use_editlist", "0",
           "-movflags", "+write_colr" + ("+faststart" if faststart else ""), "-timecode", clock, path)


def packets(path, stream):
    data = run("ffprobe", "-v", "error", "-select_streams", stream, "-show_packets",
               "-show_data_hash", "sha256", "-show_entries", "packet=pos,data_hash",
               "-of", "json", path)
    return json.loads(data)["packets"]


def pcm(path, channels=2):
    return ffmpeg("-i", path, "-map", "0:a:0", "-ac", str(channels), "-f", "s24le", "-")


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def cli(binary, *args, status=0, env=None):
    reply = subprocess.run([binary, "--json", *args], capture_output=True, timeout=90, env=env)
    assert reply.stdout, (args, reply)
    data = json.loads(reply.stdout)
    assert reply.returncode == data["status"] == status, (args, reply)
    return data


def exercise(options):
    work = options.work.resolve()
    work.mkdir()
    binary = options.binary.resolve()
    master, a, b, wave = (work / name for name in ("master.mov", "a.mov", "b.mov", "audio.wav"))
    movie(master, "30000/1001", "00:00:59;28", "testsrc2", 440, faststart=True)
    movie(a, "30000/1001", "01:00:00;00", "smptehdbars", 660)
    movie(b, "30000/1001", "02:00:00;00", "smptebars", 880, codec="pcm_s24be")
    ffmpeg("-f", "lavfi", "-i", "sine=frequency=1200:sample_rate=48000:duration=0.1",
           "-c:a", "pcm_s24le", wave)
    inputs = [master, a, b, wave]
    digests = [sha(path) for path in inputs]
    ids = [(path.stat().st_dev, path.stat().st_ino) for path in inputs]

    fixes, plan, output = (work / name for name in ("fixes.json", "plan.json", "result.mov"))
    edits = [
        {"kind": "picture", "donor": str(b), "first": 10, "end": 13, "donor_first": 4},
        {"kind": "audio", "donor": str(wave), "at_sample": 4500, "donor_first": 4, "samples": 1800, "map": "1.2=1.1"},
        {"kind": "picture", "donor": str(a), "first": "00:00:59;29", "end": "00:01:00;04", "donor_first": "01:00:00;01"},
        {"kind": "audio", "donor": str(b), "at": "00:01:00;02", "donor_first": 64, "samples": 3000, "map": "1.1=1.2"},
    ]

    def save(items):
        fixes.write_text(json.dumps(items), encoding="utf-8")

    def no_candidate():
        assert not output.exists() and not list(work.glob(".media-patch-*")), list(work.iterdir())

    save(edits)
    ready = cli(binary, "plan-many", master, fixes)
    plan.write_text(ready["plan_text"] + "\n", encoding="utf-8")
    preview = cli(binary, "apply", "--dry-run", plan, output)["result"]
    assert preview["dry_run"] and preview["edits"] == ready["result"]["edits"], preview
    resolved = preview["edits"]
    assert (resolved[2]["first"], resolved[2]["end"], resolved[2]["donor_first"]) == (1, 4, 1)
    assert resolved[3]["tracks"][0]["first_sample"] == 3203
    assert resolved[3]["tracks"][0]["routes"][0]["byte_order_converted"]
    assert [item["donor"]["path"] for item in resolved] == [edit["donor"] for edit in edits]
    no_candidate()
    text = run(binary, "apply", "--dry-run", plan, output).decode()
    for number, edit in enumerate(edits, 1):
        assert f"Fix {number}, {edit['kind']} from {edit['donor']}" in text.splitlines(), text
    assert f"Output {output}" in text.splitlines() and '"' not in text and "\\/" not in text, text
    if os.name == "nt":
        print("NOT EXERCISED: preview with control characters in a POSIX filename")
    else:
        # A file name can hold control characters. They must not fake another preview line.
        hostile = work / "patch\nOutput \x1b[2Jfake.mov"
        shutil.copyfile(a, hostile)
        save([{**edits[2], "donor": str(hostile)}, edits[0]])
        text = run(binary, "splice-many", "--dry-run", master, fixes, output).decode()
        assert f"Fix 1, picture from {work}/patch\ufffdOutput \ufffd[2Jfake.mov" in text.splitlines() and "\x1b" not in text, text
        hostile.unlink()

    # Overlap on the same channel, overlap through a resolved DF position and an invalid later donor.
    for extra, detail in [
        ({**edits[0], "first": 11}, "Picture fixes overlap"),
        (edits[2], "Picture fixes overlap"),
        ({**edits[1], "at_sample": 5000}, "Audio fixes overlap"),
        ({**edits[3], "map": "1.1=1.1,1.1=1.2"}, "uses a channel twice"),
        ({**edits[0], "first": 15, "end": 16, "donor": str(wave)}, "Fix 5"),
    ]:
        save([*edits, extra])
        refusal = cli(binary, "splice-many", master, fixes, output, status=3)
        assert detail in refusal["message"], refusal
        no_candidate()

    save(edits)
    ambiguous = fixes.read_text(encoding="utf-8").replace('"first": 10', '"first": 10, "\\u0066irst": 11')
    fixes.write_text(ambiguous, encoding="utf-8")
    invalid = cli(binary, "splice-many", master, fixes, output, status=3)
    assert "duplicate" in invalid["message"]
    no_candidate()

    save(edits)
    direct = work / "direct.mov"
    assert cli(binary, "splice-many", master, fixes, direct)["result"]["media_verified"]
    verified = cli(binary, "apply", "--full-decode", plan, output)["result"]
    assert verified["media_verified"] and verified["decoded_frames"] == len(packets(master, "v:0"))
    assert sha(direct) == sha(output)
    assert (output.stat().st_dev, output.stat().st_ino) not in ids
    assert cli(binary, "verify", plan, output)["result"]["media_verified"]
    expected = [item["data_hash"] for item in packets(master, "v:0")]
    expected[1:4] = [item["data_hash"] for item in packets(a, "v:0")[1:4]]
    expected[10:13] = [item["data_hash"] for item in packets(b, "v:0")[4:7]]
    actual_video = packets(output, "v:0")
    assert [item["data_hash"] for item in actual_video] == expected
    assert packets(output, "d:0")[0]["data_hash"] == packets(master, "d:0")[0]["data_hash"]
    expected_pcm = bytearray(pcm(master))
    for start, src_start, count, target, src_width, src_channel, media in [
        (4500, 4, 1800, 1, 3, 0, pcm(wave, 1)),
        (3203, 64, 3000, 0, 6, 1, pcm(b)),
    ]:
        for offset in range(count):
            dst = (start + offset) * 6 + target * 3
            src = (src_start + offset) * src_width + src_channel * 3
            expected_pcm[dst:dst + 3] = media[src:src + 3]
    assert pcm(output) == expected_pcm
    assert [sha(path) for path in inputs] == digests
    assert [(p.stat().st_dev, p.stat().st_ino) for p in inputs] == ids
    print("PASS mixed DF picture/PCM, overlapping distinct channel ranges, exact packets and PCM")

    # Corrupt retained and repaired video packets and both selected and retained PCM words.
    bad = work / "bad-result.mov"
    original = output.read_bytes()
    audio_packets = packets(output, "a:0")
    positions = [int(actual_video[i]["pos"]) + 64 for i in (1, 6)]
    positions += [int(audio_packets[0]["pos"]) + 3, int(audio_packets[5]["pos"]) + 3]
    for offset in positions:
        data = bytearray(original)
        data[offset] ^= 1
        bad.write_bytes(data)
        cli(binary, "verify", plan, bad, status=5)
    print("PASS verify rejects four retained and repaired picture/PCM corruptions")

    if options.trace:
        shim = work / "forward_io.dylib"
        run("cc", "-Wall", "-Wextra", "-Werror", "-dynamiclib", Path(__file__).with_name("forward_io.c"), "-o", shim)
        env = dict(os.environ, DYLD_INSERT_LIBRARIES=str(shim),
                   PATCH_TEST_MASTER=str(master), PATCH_TEST_DONOR1=str(a),
                   PATCH_TEST_DONOR2=str(b), PATCH_TEST_DONOR3=str(wave))
        traced = work / "traced.mov"
        args = [binary, "--json", "apply", plan, traced]
        proc = subprocess.run(args, capture_output=True, timeout=60, env=env)
        assert proc.returncode == 0 and proc.stderr.count(b"opened one empty stage") == 1, proc
        assert sha(traced) == sha(output)
        # Force an identical-byte rewrite. The interposer must catch it.
        mutant = work / "mutant"
        mutant.mkdir()
        proc = subprocess.run([*args[:-1], mutant / "result.mov"], capture_output=True, timeout=60,
                              env=dict(env, PATCH_TEST_REWRITE="1"))
        assert proc.returncode == 91 and b"rejected a non-append operation" in proc.stderr, proc
        assert not (mutant / "result.mov").exists()
        # The interposer stops unconditionally, simulating forced process loss.
        for stage in mutant.iterdir():
            assert stage.name.startswith(".media-patch-")
            if stage.is_dir():
                for entry in stage.iterdir():
                    assert entry.name.startswith(".media-patch-") and entry.is_file()
                    entry.unlink()
                stage.rmdir()
            else:
                stage.unlink()
        print("PASS exclusive fresh stage, contiguous writes, no clone/copy/overwrite, and rewrite negative control")

    # A changed saved plan or donor fails before publication.
    changed_plan = work / "changed-plan.json"
    changed_plan.write_text(ready["plan_text"].replace('"first":10', '"first":11', 1), encoding="utf-8")
    refusal = cli(binary, "apply", changed_plan, work / "stale.mov", status=3)
    assert "stale" in refusal["message"]
    data = bytearray(wave.read_bytes())
    data[-1] ^= 1
    wave.write_bytes(data)
    cli(binary, "apply", plan, work / "stale.mov", status=3)
    assert not (work / "stale.mov").exists()
    data[-1] ^= 1
    wave.write_bytes(data)

    if options.faults:
        output.unlink()
        env = dict(os.environ, DYLD_INSERT_LIBRARIES=str(options.faults.resolve()))
        for fault, status in [("enospc", 7), ("zero", 3), ("corrupt", 5)]:
            cli(binary, "apply", plan, output, status=status, env=dict(
                env, PATCH_TEST_FAULT=fault, PATCH_TEST_CORRUPT_OFFSET=str(positions[-1])))
            no_candidate()
        with subprocess.Popen([binary, "--json", "apply", plan, output], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, env=dict(env, PATCH_TEST_FAULT="stop")) as process:
            try:
                deadline = time.monotonic() + 30
                while True:
                    pid, state = os.waitpid(process.pid, os.WUNTRACED | os.WNOHANG)
                    if pid:
                        assert os.WIFSTOPPED(state) and os.WSTOPSIG(state) == signal.SIGSTOP
                        break
                    assert time.monotonic() < deadline, "Timed out waiting for the write fault to stop the process."
                    time.sleep(0.01)
                assert list(work.glob(".media-patch-stage-*")) or list(work.glob(".media-patch-*.tmp"))
                process.send_signal(signal.SIGINT)
                process.send_signal(signal.SIGCONT)
                stdout, stderr = process.communicate(timeout=30)
                assert process.returncode == json.loads(stdout)["status"] == 6, stderr
            finally:
                if process.poll() is None:
                    process.kill()
        no_candidate()
        print("PASS partial write failure, injected corruption and cancellation with private staging cleanup")

    # Audio-only retains the master layout. Adjacent repairs on the same channel are legal.
    ndf = work / "ndf.mov"
    movie(ndf, "24", "01:00:00:00", "testsrc2", 440)
    audio = [dict(edits[1], at_sample=2000, samples=20),
             {"kind": "audio", "donor": str(wave), "at": "01:00:00:00+1f",
              "donor_first": 12, "samples": 20, "map": "1.1=1.1"}]
    save(audio)
    audio_output = work / "audio-only.mov"
    assert cli(binary, "splice-many", ndf, fixes, audio_output)["result"]["media_verified"]
    assert audio_output.stat().st_size == ndf.stat().st_size
    expected_audio = bytearray(pcm(ndf))
    input_audio = pcm(wave, 1)
    for offset in range(20):
        for channel, start in ((0, 12), (1, 4)):
            dst = (2000 + offset) * 6 + channel * 3
            src = (start + offset) * 3
            expected_audio[dst:dst+3] = input_audio[src:src+3]
    assert pcm(audio_output) == expected_audio
    if options.baseline:
        for fade in ([], ["--fade", "16"]):
            old, new = (work / ("old-" + str(len(fade)) + ".mov"),
                        work / ("new-" + str(len(fade)) + ".mov"))
            args = ["audio", "-i", ndf, "-audio", wave, "-map-a", "1.2=1.1", "-at-sample", "2000",
                    "-from-sample", "12", "-samples", "128", *fade]
            cli(options.baseline.resolve(), *args, old)
            if options.trace:
                trace_env = dict(os.environ, DYLD_INSERT_LIBRARIES=str(shim),
                                 PATCH_TEST_MASTER=str(ndf), PATCH_TEST_DONOR1=str(wave))
                receipt = subprocess.run([binary, "--json", *args, new], capture_output=True, timeout=90,
                                         env=trace_env)
                assert receipt.returncode == 0 and receipt.stderr.count(b"opened one empty stage") == 1, receipt
            else:
                cli(binary, *args, new)
            assert sha(old) == sha(new), (fade, sha(old), sha(new))
            print("PASS single PCM baseline byte identity", "fade" if fade else "hard cut", sha(new))
    print("PASS NDF positioning and audio-only PCM repair")
    inherited_timecode_case(binary, work, master, a)


def inherited_timecode_case(binary, work, master, donor):
    def child(data, kind, bounds):
        return next((begin, end) for name, begin, end in atoms(data, *bounds) if name == kind)

    source = bytearray(master.read_bytes())
    movie_atoms = child(source, "moov", (0, len(source)))
    for kind, start, end in atoms(source, *movie_atoms):
        if kind != "trak":
            continue
        media = child(source, "mdia", (start, end))
        handler, _ = child(source, "hdlr", media)
        if source[handler + 8:handler + 12] == b"tmcd":
            table = child(source, "stbl", child(source, "minf", media))
            description, description_end = child(source, "stsd", table)
            clock, _ = child(source, "tmcd", (description + 8, description_end))
            break
    else:
        raise AssertionError("The fixture must have a linked timecode track")

    # Leave valid stored timing and use a half-rate counter. The picture still
    # decodes, but a picture frame has no one-to-one timecode label.
    assert source[clock + 24] == 30
    struct.pack_into(">I", source, clock + 12, 0)
    source[clock + 24] = 15
    inherited = work / "inherited-clock.mov"
    inherited.write_bytes(source)
    edits = work / "inherited-clock-fixes.json"
    edits.write_text(json.dumps([
        {"kind": "picture", "donor": str(donor), "first": first, "end": first + 1, "donor_first": 0}
        for first in (0, 2)
    ]), encoding="utf-8")
    output = work / "inherited-clock-result.mov"
    plan = work / "inherited-clock-plan.json"
    warning = "Master timecode does not match the picture clock."
    key = "master_timecode_warning"
    assert key not in cli(binary, "describe", master)["result"]
    assert warning in cli(binary, "describe", inherited)["result"][key]
    planned = cli(binary, "plan-many", inherited, edits)
    assert warning in planned["result"][key]
    plan.write_text(planned["plan_text"], encoding="utf-8")
    assert warning in cli(binary, "apply", "--dry-run", plan, output)["result"][key]
    assert warning.encode() in run(binary, "apply", "--dry-run", plan, output)
    assert not output.exists()
    single = work / "inherited-clock-single.json"
    single.write_text(cli(binary, "plan", inherited, donor, "0", "1", "0")["plan_text"], encoding="utf-8")
    assert warning in cli(binary, "apply", "--dry-run", single, output)["result"][key]
    audio = cli(binary, "audio", "--dry-run", "-i", inherited, "-audio", work / "audio.wav",
                "-map-a", "1.2=1.1", "-at-sample", "0", "-samples", "32", output)["result"]
    assert warning in audio[key]
    assert not output.exists()
    # Earlier v4 plans had no warning field. Apply must still report findings
    # by reading the actual master rather than relying on the saved text.
    original_plan = planned["plan_text"].replace("," + json.dumps(key) + ":" +
                                                json.dumps(planned["result"][key]), "")
    assert original_plan != planned["plan_text"]
    plan.write_text(original_plan, encoding="utf-8")
    assert warning in cli(binary, "apply", "--full-decode", plan, output)["result"][key]
    assert warning in cli(binary, "verify", plan, output)["result"][key]
    assert inherited.read_bytes() == source
    assert atom_report(inherited, True)[0] == atom_report(output, True)[0]
    assert [p["data_hash"] for p in packets(output, "d:0")] == [
        p["data_hash"] for p in packets(inherited, "d:0")]
    source[clock + 24] = 0
    rejected = work / "rejected-clock.mov"
    rejected.write_bytes(source)
    rejected_output = work / "rejected-clock-result.mov"
    for options in (("--dry-run",), ()):
        details = cli(binary, "splice-many", *options, rejected, edits, rejected_output, status=3)
        assert "Master rejected: Invalid timecode rate" in details["message"], details
        assert not rejected_output.exists()
        assert not list(work.glob(".media-patch-*"))
    print("PASS inherited master clock warning and exact clock retention, invalid clock refuses before writing")


def dnx_with_sound(path, mode, rate, frames, donor, **options):
    """Write a DNx MOV with timecode and two channels of distinct 24-bit words."""
    picture = path.with_suffix(".picture.mov")
    if mode[0] == 1256:
        dnx.encode_hd444(picture, rate, frames, donor)
    else:
        dnx.encode(picture, (mode[0], mode[1], min(mode[2], 10), 0), rate, frames, donor, **options)
    count = frames * 48000 // round(Fraction(rate)) + 64
    seed = 4242 if donor else 11
    words = b"".join(((index * 7919 + channel * 1301 + seed) % 8000001 - 4000000).to_bytes(3, "little", signed=True)
                     for index in range(count) for channel in range(2))
    raw = path.with_suffix(".raw")
    raw.write_bytes(words)
    ffmpeg("-i", picture, "-f", "s24le", "-ar", "48000", "-ac", "2", "-i", raw, "-map", "0:v", "-map", "1:a",
           "-c", "copy", "-c:a", "pcm_s24le", "-movie_timescale", rate.split("/")[0], "-use_editlist", "0",
           "-timecode", "01:00:00:00", path)
    if mode[2] == 12:
        dnx.deepen(path)
    picture.unlink()
    raw.unlink()


def mixed_case(binary, work, name, master, donors, wave):
    """Repair two picture ranges and two PCM ranges, then compare with sources read by FFmpeg."""
    manifest, plan, output, bad = (work / f"{name}{suffix}" for suffix in ("-fixes.json", ".json", ".mov", "-bad.mov"))
    rate = Fraction(dnx.probe(master)["streams"][0]["r_frame_rate"])
    clock = dnx.probe(master, "d:0")["streams"][0]["tags"]["timecode"]
    base = int(clock.replace(";", ":").rsplit(":", 1)[1])
    label = f"{clock[:-2]}{base + 2:02d}"
    fixes = [
        {"kind": "picture", "donor": str(donors[1]), "first": 5, "end": 7, "donor_first": 1},
        {"kind": "audio", "donor": str(wave), "at": label, "donor_first": 7, "samples": 3000, "map": "1.1=1.1"},
        {"kind": "picture", "donor": str(donors[0]), "first": 1, "end": 2, "donor_first": 2},
        {"kind": "audio", "donor": str(wave), "at_sample": 4501, "donor_first": 30, "samples": 1700, "map": "1.2=1.1"},
    ]
    manifest.write_text(json.dumps(fixes), encoding="utf-8")
    sources = [master, *donors, wave]
    before = [sha(path) for path in sources]
    ready = cli(binary, "plan-many", master, manifest)
    plan.write_text(ready["plan_text"], encoding="utf-8")
    picture = cli(binary, "describe", master)["result"]["picture"]
    assert ready["result"]["picture"] == picture and ready["result"]["identity_policy"] == "preserve_master", ready
    preview = cli(binary, "apply", "--dry-run", plan, output)["result"]
    assert (preview.get("picture_repair_support") == "beta") == picture["codec"].startswith("CineForm") and not output.exists(), preview
    text = run(binary, "apply", "--dry-run", plan, output).decode()
    assert text.count("Check the new file") == 1 and "beta" not in text, text
    assert ("The MOV labels the picture" in text) == ("container_bit_depth" in picture), text

    video = {path: [packet["data_hash"] for packet in packets(path, "v:0")] for path in sources[:-1]}
    native = {path: dnx.native_hashes(path) for path in sources[:-1]}
    def repaired(values):
        expected = list(values[master])
        expected[1] = values[donors[0]][2]
        expected[5:7] = values[donors[1]][1:3]
        assert all(expected[i] != values[master][i] for i in (1, 5, 6)), (name, "the fix must change the picture")
        return expected
    start = ready["result"]["edits"][1]["tracks"][0]["first_sample"]
    assert abs(start - 2 * 48000 / rate) < 1, (name, start)
    sound, patch = bytearray(pcm(master)), pcm(wave, 1)
    for first, donor_first, count, channel in ((start, 7, 3000, 0), (4501, 30, 1700, 1)):
        for index in range(count):
            at = (first + index) * 6 + channel * 3
            source = (donor_first + index) * 3
            sound[at:at + 3] = patch[source:source + 3]
    assert sound != pcm(master)
    direct = work / f"{name}-direct.mov"
    for flags, target in (([], direct), (["--full-decode"], output)):
        receipt = cli(binary, "apply", *flags, plan, target)["result"]
        assert receipt["media_verified"] and receipt["mov_metadata_verified"], receipt
        cli(binary, "verify", *flags, plan, target)
    assert receipt["decoded_frames"] == len(video[master])
    assert sha(direct) == sha(output)
    actual, sizes = packets(output, "v:0"), [int(packet["size"]) for packet in dnx.probe(output)["packets"]]
    assert [packet["data_hash"] for packet in actual] == repaired(video), name
    assert dnx.native_hashes(output) == repaired(native), name
    assert pcm(output) == sound, name
    assert packets(output, "d:0")[0]["data_hash"] == packets(master, "d:0")[0]["data_hash"]
    assert cli(binary, "describe", output)["result"]["picture"] == picture
    assert atom_report(master, True)[0] == atom_report(output, True)[0], name
    assert [sha(path) for path in sources] == before

    # Damage retained and repaired pictures and PCM. Then put valid, unrepaired pictures back.
    data = output.read_bytes()
    audio_at = int(packets(output, "a:0")[0]["pos"])
    for offset in (int(actual[1]["pos"]) + sizes[1] // 2, int(actual[3]["pos"]) + sizes[3] // 2, audio_at, audio_at + 3):
        changed = bytearray(data)
        changed[offset] ^= 1
        bad.write_bytes(changed)
        cli(binary, "verify", plan, bad, status=5)
    original, old = master.read_bytes(), dnx.probe(master)["packets"][5]
    changed = bytearray(data)
    at, source = int(actual[5]["pos"]), int(old["pos"])
    changed[at:at + sizes[5]] = original[source:source + int(old["size"])].ljust(sizes[5], b"\0")[:sizes[5]]
    bad.write_bytes(changed)
    for flags in ([], ["--full-decode"]):
        cli(binary, "verify", *flags, plan, bad, status=5)

    # These MOVs have no qualified PCM path as a donor, and one unusable fix stops the whole set.
    manifest.write_text(json.dumps([fixes[0], {**fixes[1], "donor": str(donors[0])}]), encoding="utf-8")
    refusal = cli(binary, "splice-many", master, manifest, bad.with_name("refused.mov"), status=3)
    codec = "CineForm" if picture["codec"].startswith("CineForm") else "DNx"
    assert "Fix 2" in refusal["message"] and f"{codec} MOV is unqualified as a PCM donor" in refusal["message"], refusal
    assert not bad.with_name("refused.mov").exists() and not list(work.glob(".media-patch-*"))
    for path in (direct, output, bad):
        path.unlink()
    print("PASS two picture and two PCM fixes on one master", name, picture["codec"],
          f"{picture['width']}x{picture['height']}", flush=True)


def dnx_cases(binary, work, resolve):
    work.mkdir()
    wave = work / "fix.wav"
    ffmpeg("-f", "lavfi", "-i", "aevalsrc=0.4*sin(2*PI*1217*t):s=48000:d=0.1", "-c:a", "pcm_s24le", wave)
    rgb = {"pixel": "gbrp10le"}
    kept = {}
    for name, mode, rate, options in (
        ("hd-lb", (1253, "36M", 8), "24", {}), ("hd-hqx", (1235, "175M", 10), "25", {}),
        ("hd-720", (1251, "220M", 8), "60000/1001", {"raster": "1280x720"}),
        ("hd-1080i", (1243, "185M", 8), "25", {"interlaced": True}), ("hd-444", (1256, None, 10), "24", {}),
        ("hr-ntsc", (1273, "dnxhr_sq", 8), "30000/1001", {"raster": "720x486"}),
        ("hr-pal", (1272, "dnxhr_hq", 8), "25", {"raster": "720x576"}),
        ("hr-hq", (1272, "dnxhr_hq", 8), "24", {}), ("hr-hqx", (1271, "dnxhr_hqx", 10), "24", {}),
        ("hr-hqx12", (1271, "dnxhr_hqx", 12), "24", {}), ("hr-dci", (1271, "dnxhr_hqx", 12), "48", {"raster": "2048x1080"}),
        ("hr-rgb", (1270, "dnxhr_444", 10), "24", rgb), ("hr-rgb12", (1270, "dnxhr_444", 12), "24", rgb),
        ("hr-uhd", (1274, "dnxhr_lb", 8), "50", {"raster": "3840x2160"}),
        ("hr-4k", (1270, "dnxhr_444", 10), "24", {"raster": "4096x2160", **rgb}),
        ("hr-8k", (1274, "dnxhr_lb", 8), "24", {"raster": "8192x4320"}),
    ):
        master, a, b = (work / f"{name}-{part}.mov" for part in ("master", "a", "b"))
        for path, donor in ((master, False), (a, True), (b, True)):
            dnx_with_sound(path, mode, rate, 8, donor, **options)
        mixed_case(binary, work, name, master, [a, b], wave)
        if name in ("hr-hq", "hr-hqx", "hr-hqx12"):
            kept[name] = master, a
        else:
            for path in (master, a, b):
                path.unlink()
    for name, other, detail in (("hr-hq", "hr-hqx", "Set the codec to DNxHR HQ"), ("hr-hqx", "hr-hqx12", "depth")):
        master, donor = kept[name]
        manifest = work / f"{name}-mismatch.json"
        manifest.write_text(json.dumps([
            {"kind": "picture", "donor": str(path), "first": first, "end": first + 1, "donor_first": 0}
            for path, first in ((donor, 0), (kept[other][1], 4))]), encoding="utf-8")
        refusal = cli(binary, "splice-many", master, manifest, work / "refused.mov", status=3)
        assert detail in refusal["message"], refusal
        assert not (work / "refused.mov").exists()
    print("PASS mismatched DNx donors refuse the whole fix set", flush=True)
    if resolve:
        for name in ("dnxhr-hq", "dnxhr-sq"):
            source = resolve / name / "input.mov"
            donors = [work / f"resolve-{name}-{part}.mov" for part in ("a", "b")]
            # Shift each donor so frames 1, 5 and 6 come from other pictures of the same export.
            for path in donors:
                shutil.copyfile(source, path)
            mixed_case(binary, work, f"resolve-{name}", source, donors, wave)


def picture_case(binary, work, name, master, donor):
    manifest, plan, output = (work / (name + suffix) for suffix in ("-fixes.json", ".json", ".mov"))
    manifest.write_text(json.dumps([
        {"kind": "picture", "donor": str(donor), "first": 2, "end": 3, "donor_first": 0},
        {"kind": "picture", "donor": str(donor), "first": 0, "end": 1, "donor_first": 0},
    ]), encoding="utf-8")
    plan.write_text(cli(binary, "plan-many", master, manifest)["plan_text"], encoding="utf-8")
    cli(binary, "apply", "--full-decode", plan, output)
    cli(binary, "verify", plan, output)
    expected = [item["data_hash"] for item in packets(master, "v:0")]
    expected[0] = expected[2] = packets(donor, "v:0")[0]["data_hash"]
    assert [item["data_hash"] for item in packets(output, "v:0")] == expected
    print("PASS two disjoint picture fixes and native decode", name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--faults", type=Path)
    parser.add_argument("--trace", action="store_true", help="Trace append-only media writes on macOS.")
    parser.add_argument("--picture-case", nargs=3, action="append", default=[], metavar=("NAME", "MASTER", "DONOR"))
    parser.add_argument("--dnx", action="store_true", help="Run mixed fixes across DNx families and rasters.")
    parser.add_argument("--dnx-only", action="store_true", help="Run only the DNx mixed fixes.")
    parser.add_argument("--resolve-fixtures", type=Path, help="Retained Resolve DNxHR exports for --dnx.")
    options = parser.parse_args()
    if not options.dnx_only:
        exercise(options)
    if options.dnx or options.dnx_only:
        dnx_cases(options.binary.resolve(), options.work.resolve() / "dnx" if options.dnx else options.work.resolve(),
                  options.resolve_fixtures and options.resolve_fixtures.resolve())
    for name, master, donor in options.picture_case:
        picture_case(options.binary.resolve(), options.work.resolve(), name, Path(master).resolve(), Path(donor).resolve())
