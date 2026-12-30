# SPDX-License-Identifier: GPL-3.0-only
"""Drive editor entry through the CLI and compare with canonical numeric edits."""
import json
import os
from pathlib import Path
import subprocess
import sys
import wave

binary, work = (Path(arg).resolve() for arg in sys.argv[1:])
work.mkdir()


def exec_cli(*args, status=0, error=None):
    reply = subprocess.run([binary, "--json", *map(str, args)], capture_output=True, text=True, timeout=60)
    data = json.loads(reply.stdout)
    assert reply.returncode == data["status"] == status, (args, reply)
    if error:
        assert error in data["message"], data
    return data, [json.loads(line) for line in reply.stderr.splitlines()]


def ffmpeg(*args):
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", *map(str, args)], check=True, timeout=60)


def movie(name, rate, label, *, frames=16, pattern="testsrc2", tracks=0, layout="stereo",
          size="64x48", profile=3, audio_duration="0.25"):
    path = work / (name + ".mov")
    inputs = ["-f", "lavfi", "-i", f"{pattern}=s={size}:r={rate}:d=12"]
    audio = []
    if tracks:
        inputs += ["-f", "lavfi", "-i", f"anullsrc=r=48000:cl={layout}"]
        audio = ["-map", "1:a"] * tracks + ["-c:a", "pcm_s24le", "-shortest", "-t", audio_duration]
    clock = ["-timecode", label] if label else ["-write_tmcd", "0"]
    ffmpeg(*inputs, "-map", "0:v", *audio, "-frames:v", frames, "-c:v", "prores_ks",
           "-threads:v", 1, "-profile:v", profile, "-pix_fmt", "yuv422p10le", "-color_primaries", "bt709",
           "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+write_colr",
           "-use_editlist", 0, "-movie_timescale", 120000, *clock, path)
    return path


def tc(source, value, frame, label):
    results, _ = exec_cli("tc", source, value)
    assert (results["result"]["frame"], results["result"]["timecode"]) == (frame, label), results


master = movie("master", "24", "01:00:00:00", frames=240)
donor = movie("donor", "24", "02:00:03:00", pattern="smptehdbars")
no_clock = movie("no-clock", "24", None)
ntsc = movie("23.976", "24000/1001", "00:00:59:22")
df = movie("29.97df", "30000/1001", "00:00:59;28")
df10 = movie("29.97df-tenth", "30000/1001", "00:09:59;28")
df60 = movie("59.94df", "60000/1001", "00:00:59;58")

for value, frame, label in [
    ("tc:1000300", 72, "01:00:03:00"), ("tc:1.03.", 72, "01:00:03:00"),
    ("ndf:01:00:03:00", 72, "01:00:03:00"), ("01:00:03:00-1:00", 48, "01:00:02:00"),
    ("head+12", 12, "01:00:00:12"), ("tail-1f", 238, "01:00:09:22"),
    ("2s", 48, "01:00:02:00"), ("35mm4p:12ft8f", 200, "01:00:08:08"),
]:
    tc(master, value, frame, label)
example = movie("keypad-example", "24", "01:00:12:00")
tc(example, "tc:1001203", 3, "01:00:12:03")
slate, _ = exec_cli("tc", master, "tc:1.03.", "--slate-offset", "+12f")
assert (slate["result"]["frame"], slate["result"]["timecode"]) == (84, "01:00:03:12")
exec_cli("tc", master, "tc:1.03.", "--slate-offset", "+-2", status=2, error="one sign")
tc(ntsc, "tc:10000", 2, "00:01:00:00")
tc(df, "df:10002", 2, "00:01:00;02")
tc(df, "tc:100;02", 2, "00:01:00;02")
tc(df, "00:00:59;29+1", 2, "00:01:00;02")
tc(df, "df:10002-1f", 1, "00:00:59;29")
tc(df10, "df:100000", 2, "00:10:00;00")
tc(df60, "df:10004", 2, "00:01:00;04")
tc(df60, "00:00:59;59+1f", 2, "00:01:00;04")
for source, value, message in [
    (df, "df:10000", "skipped"), (df, "00:01:00;01", "skipped"),
    (df, "ndf:10002", "prefix"), (df, "tc:100;0.", "keypad"),
    (master, "tc:10003;00", "semicolon requires drop-frame"),
    (df60, "df:10003", "skipped"), (df60, "df:10060", "differs"),
    (ntsc, "head+2s", "between picture frames"), (df, "2s", "between picture frames"),
    (ntsc, "35mm4p:0ft4f", "requires 24 fps"), (master, "35mm4p:0ft16f", "0 through 15"),
    (master, "head+18446744073709551616", "within range"), (master, "head-1", "outside"),
    (master, "tail+1", "outside"), (master, "head+18446744073709551615s", "too large"),
    (master, "head+1:24", "nominal picture rate"), (master, "+12", "anchor"),
    (master, "tc:123456789", "too many digits"), (no_clock, "tc:00000000", "no matching"),
]:
    exec_cli("timecode", source, value, status=2, error=message)
high_rate_failures = []
high_rate_error = "exactly nine keypad digits"
high_rate_wave = work / "high-rate-audio.wav"
ffmpeg("-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "0.01",
       "-c:a", "pcm_s24le", high_rate_wave)

for name, rate, clock, mode, fps in [
    ("100", "100", "00:00:00:000", "ndf:", 100),
    ("119.88ndf", "120000/1001", "00:00:00:000", "ndf:", 120),
    ("119.88df", "120000/1001", "00:00:00;000", "df:", 120),
    ("120", "120", "00:00:00:000", "ndf:", 120),
]:
    high_rate = movie(name, rate, clock, frames=242, tracks=1, audio_duration="2.1")
    donor_at_rate = movie(f"{name}-donor", rate, clock, frames=12, pattern="smptehdbars")
    label = "00:00:01" + clock[8:]
    invalid = mode + "00001000"
    for prefix in ("tc:", mode):
        tc(high_rate, prefix + "000001000", fps, label)
        tc(high_rate, prefix + label, fps, label)
    tc(high_rate, label[:-1], fps, label)

    record = ["-i", high_rate, "-patch", donor_at_rate]
    audio = ["-i", high_rate, "-audio", high_rate_wave, "-map-a", "1.1-2=1.1-2"]
    routes = [
        ("reader-short", ["tc", high_rate, "tc:1000"]),
        ("reader-nine-with-period", ["tc", high_rate, "tc:00000100."]),
        ("reader-offset", ["timecode", high_rate, invalid + "+1f"]),
        ("reader-slate-offset", ["tc", high_rate, invalid, "--slate-offset", "1"]),
        ("plan-in", ["plan", high_rate, donor_at_rate, "--in", invalid, "--dur", "2f"]),
        ("plan-out", ["plan", high_rate, donor_at_rate, "--in", "0", "--out", invalid]),
        ("plan-source-in", ["plan", high_rate, donor_at_rate, "--in", "0", "--dur", "2f",
                            "--source-in", mode + "006"]),
        ("picture-mark-in", [*record, "--in", invalid, "--dur", "2f"]),
        ("picture-mark-out", ["overwrite", *record, "--in", "0", "--out", invalid]),
        ("picture-source-in", ["splice", *record, "--in", "0", "--dur", "2f",
                               "--source-in", mode + "006"]),
        ("picture-placement", [*record, "-at", invalid]),
        ("picture-period", [*record, "--in", mode + "10.", "--dur", "2f"]),
        ("pcm-placement", [*audio, "-at", invalid]),
        ("pcm-placement-alias", ["punch-in", *audio, "--at", "tc:1000"]),
    ]
    for route, args in routes:
        output = work / f"refused-{name}-{route}.mov"
        if route.startswith(("picture-", "pcm-")):
            args.append(output)
        try:
            exec_cli(*args, status=2, error=high_rate_error)
            assert not output.exists()
        except AssertionError as failure:
            high_rate_failures.append((name, route, str(failure), output.exists()))

if os.name != "nt":
    import errno
    import pty
    import select
    import time

    for route, replies in [
        ("guided-picture", [high_rate, donor_at_rate, "", "tc:1000"]),
        ("guided-marks", [high_rate, donor_at_rate, "", "in 0 dur 2f source-in tc:006"]),
        ("guided-pcm", [high_rate, high_rate_wave, "tc:00001000", ""]),
    ]:
        output = work / f"{route}.mov"
        tty, child_tty = pty.openpty()
        child = subprocess.Popen([binary], stdin=child_tty, stdout=child_tty, stderr=child_tty)
        os.close(child_tty)
        transcript = bytearray()
        deadline = time.monotonic() + 20
        sent = False
        try:
            os.write(tty, ("\n".join(map(str, [*replies, output])) + "\n").encode())
            while True:
                remaining = deadline - time.monotonic()
                assert remaining > 0 and select.select([tty], [], [], remaining)[0], transcript
                try:
                    part = os.read(tty, 4096)
                except OSError as error:
                    if error.errno != errno.EIO:
                        raise
                    break
                if not part:
                    break
                transcript.extend(part)
                if not sent and b"Type yes to confirm." in transcript:
                    os.write(tty, b"no\n")
                    sent = True
            status = child.wait(timeout=5)
            if status != 1 or high_rate_error.encode() not in transcript or output.exists():
                high_rate_failures.append((route, status, bytes(transcript), output.exists()))
        finally:
            os.close(tty)
            if child.poll() is None:
                child.kill()
                child.wait()

assert not high_rate_failures, high_rate_failures
print("PASS high-rate timecode read, plan, picture, PCM, and guided routes require nine keypad digits")

exec_cli("desc", ntsc, "--expect-codec", "ProRes 422 HQ", "--expect-rate", "23.98NDF")
exec_cli("describe", df, "--expect-rate", "29.97DF")
exec_cli("describe", df60, "--expect-rate", "59.94DF")
exec_cli("describe", df, "--expect-rate", "29.97NDF", status=3, error="matching linked")
exec_cli("describe", master, "--expect-rate", "24DF", status=2, error="Use DF only")
exec_cli("describe", master, "--expect-codec", "PXY", status=3, error="ProRes 422 HQ")
exec_cli("describe", master, "--expect-codec", "4444XQ", status=3, error="ProRes 422 HQ")
exec_cli("describe", master, "--expect-raster", "DCI 2K", status=3, error="stored width")
exec_cli("describe", master, "--expect-raster", "2K", status=2, error="Choose FHD")
fhd_proxy = movie("fhd-proxy", "24", None, frames=1, size="1920x1080", profile=0, pattern="smptehdbars")
exec_cli("describe", fhd_proxy, "--expect-codec", "PXY", "--expect-raster", "FHD", "--expect-rate", "24")
print("PASS keypad, frame and footage entry, fractional rates, DF minute/tenth-minute transitions, offsets and overflow")

alias, _ = exec_cli("check", master, donor)
assert alias["result"]["compatible"]
canonical, _ = exec_cli("plan", master, donor, 72, 78, 2)
marked, events = exec_cli("plan", master, donor, "--track", "V1", "--record-in", "tc:1.03.",
                         "--record-out", "77f", "--donor-in", "tc:2000302")
assert canonical["plan_text"] == marked["plan_text"]
assert len([x for x in events if x["event"] == "resolved_edit"]) == 1
assert "master_metadata" in marked["result"]
assert all(x["event"] in ("progress", "resolved_edit") for x in events), events
path = work / "marked.json"
path.write_text(marked["plan_text"], encoding="utf-8")
old, new, unused = [work / f"{name}.mov" for name in ("canonical", "editor", "unwritten")]
exec_cli("apply", path, old)
direct = ["overwrite", "-i", master, "-patch", donor, "--in", "tc:1.03.", "--dur", "6f", "--source-in", "2"]
preview, _ = exec_cli(*direct, "--dry-run", new)
assert not new.exists() and "Source frame 2 (02:00:03:02)" in preview["result"]["resolved_edit"]
_, events = exec_cli(*direct, new)
resolved = next(i for i, event in enumerate(events) if event["event"] == "resolved_edit")
writing = next(i for i, event in enumerate(events) if event.get("phase") == 2)
assert resolved < writing and "Record frame 72 (01:00:03:00)" in events[resolved]["summary"]
assert old.read_bytes() == new.read_bytes()
for marks, error in [
    (["--in", "tail", "--out", "head"], "Out at or after"),
    (["--in", "tail", "--duration", "2f"], "through the end"),
    (["--in", "72", "--duration", "17f"], "past the donor"),
    (["--in", "72", "--duration", "1f", "--source-in", "16"], "past the donor"),
    (["--in", "72", "--out", "72", "--duration", "1f"], "exactly one"),
    (["--in", "72", "--record-in", "73", "--out", "73"], "one value"),
    (["--in", "72", "--out", "72", "--track", "V2"], "sole picture track"),
    (["--in", "72", "--out", "72", "-at", "72"], "Choose -at"),
]:
    exec_cli("splice", "-i", master, "-patch", donor, *marks, unused, status=2, error=error)
    assert not unused.exists()
eof, _ = exec_cli("splice", "-i", master, "-patch", donor, "--in", "tail", "--out", "tail", "--dry-run", unused)
assert (eof["result"]["first_frame"], eof["result"]["end_frame_exclusive"]) == (239, 240)
if sys.platform != "win32":
    read_end, write_end = os.pipe()
    os.close(read_end)
    try:
        failure = subprocess.run([binary, *map(str, direct), unused], stderr=write_end, capture_output=False,
                                 stdout=subprocess.PIPE, timeout=30)
    finally:
        os.close(write_end)
    assert failure.returncode != 0 and not unused.exists()
    assert not list(work.glob(".media-patch-*"))
print("PASS marked plan identity, inclusive final frame, pre-write echo ordering, and byte-identical picture output")

audio_master = movie("audio-master", "24", "01:00:00:00", tracks=2, layout="stereo")
audio_donor = work / "noise.wav"
ffmpeg("-f", "lavfi", "-i", "aevalsrc=0.2*sin(200*t)|0.1*sin(100*t):s=48000:d=0.04",
       "-c:a", "pcm_s24le", audio_donor)
audio_base = ["audio", "-i", audio_master, "-audio", audio_donor]
audio_old, audio_new = work / "numeric-audio.mov", work / "named-audio.mov"
exec_cli(*audio_base, "-map-a", "2.1=1.2,2.2=1.1", "-at", "1", audio_old)
receipt, events = exec_cli("punch-in", *audio_base[1:], "--map", "A2.L=A1.R,A2.R=A1.L", "--at", "head+1", audio_new)
assert audio_old.read_bytes() == audio_new.read_bytes()
assert receipt["result"]["start_timecode"] == "01:00:00:01"
assert any("Master channel 1 from donor track 1 channel 2." in x.get("summary", "") for x in events)
assert any("Picture frame 1 (01:00:00:01)" in x.get("summary", "") for x in events)
for invalid_map, error in [("A2.LFE=A1.L", "that speaker"), ("A2.L=A1", "both ends"),
                           ("A2.L=A1.L,A2.L=A1.R", "uses a channel twice")]:
    status = 3 if "twice" in error else 2
    exec_cli(*audio_base, "--map", invalid_map, unused, status=status, error=error)
    assert not unused.exists()
plain = work / "no-declared-layout.wav"
with wave.open(str(plain), "wb") as stream:
    stream.setparams((2, 3, 48000, 0, "NONE", "not compressed"))
    stream.writeframes(b"\0" * 60)
exec_cli("audio", "-i", audio_master, "-audio", plain, "--map", "A2.LR=A1.LR", unused,
         status=2, error="does not declare")
exec_cli("audio", "-i", audio_master, "-audio", plain, "--map", "A2=A1", unused, status=2, error="does not declare")
exec_cli("audio", "-i", audio_master, "-audio", plain, "-map-a", "2.1-2=1.1-2", "-at-sample", "0", "--dry-run", unused)
exec_cli("audio", "-i", audio_master, "-audio", audio_donor, "--map", "A1-A2=A1", unused,
         status=3, error="same number")
copy = work / "audio-track-pair.mov"
copy.write_bytes(audio_master.read_bytes())
multiple, _ = exec_cli("audio", "-i", audio_master, "-audio", copy, "--map", "A1-A2=A1-A2",
                       "--dry-run", unused)
assert [edit["master_track"] for edit in multiple["result"]["edits"]] == [1, 2]
assert not unused.exists()
print("PASS explicit audio speaker routing, whole-track ranges, missing declarations, and byte-identical PCM output")

for layout, tag, raw_order, numeric, descriptive in [
    ("5.1(side)", 122, (1, 2, 5, 6, 3, 4),
     "1.1=1.1,1.2=1.2,1.3=1.5,1.4=1.6,1.5=1.3,1.6=1.4", "5.1"),
    ("7.1", 128, (1, 2, 3, 4, 7, 8, 5, 6),
     "1.1-4=1.1-4,1.5-6=1.7-8,1.7-8=1.5-6", "7.1"),
]:
    surround = movie(f"master-{tag}", "24", "01:00:00:00", tracks=1, layout=layout)
    data = bytearray(surround.read_bytes())
    chan = data.index(b"chan")
    assert int.from_bytes(data[chan-4:chan], "big") >= 24
    # An allowed QuickTime channel atom declares the physical order independently of the WAVE mask.
    assert data[chan+16:chan+20] == b"\0" * 4
    data[chan+8:chan+12] = (tag << 16 | len(raw_order)).to_bytes(4, "big")
    data[chan+12:chan+16] = b"\0" * 4
    surround.write_bytes(data)
    surround_donor = work / f"donor-{tag}.wav"
    signals = "|".join(f"{i / 100:.2f}" for i in range(1, len(raw_order)+1))
    ffmpeg("-f", "lavfi", "-i", f"aevalsrc={signals}:s=48000:d=0.04:c={layout}",
           "-c:a", "pcm_s24le", surround_donor)
    numerically, by_name = work / f"numeric-{tag}.mov", work / f"layout-{tag}.mov"
    start = ["audio", "-i", surround, "-audio", surround_donor, "-at-sample", "0"]
    exec_cli(*start, "-map-a", numeric, numerically)
    result, _ = exec_cli(*start, "--map", f"A1.{descriptive}=A1.{descriptive}", by_name)
    assert by_name.read_bytes() == numerically.read_bytes()
    routes = result["result"]["edits"][0]["routes"]
    assert sorted((r["master_channel"], r["donor_channel"]) for r in routes) == list(enumerate(raw_order, 1))
print("PASS 5.1 and 7.1 routes translate differing declared physical channel orders")
