# SPDX-License-Identifier: GPL-3.0-only
"""D-10 qualification. mxf_d10.py BUILD NEW_WORK_DIRECTORY generated|real BMX_BIN [LOCAL_MEDIA]."""
from fractions import Fraction
import hashlib
import json
from math import pi, sin
import os
from pathlib import Path
import select
import shlex
import shutil
import subprocess
import struct
import sys
import time
import wave

from mxf_broadcast import checksum, metadata, report, shown
from mxf_reader import klvs, property_offset
from mxf_wide import BMX, CHECKS, CLI, GROUP, WORK, ok, picture_fix, refused, run, wave_data

FRAMES = 12
CHECK = ("--picture-check", "ffmpeg")
PICTURE = bytes.fromhex("05010100")
SOUND = bytes.fromhex("06011000")
INDEX = bytes.fromhex("0d01020101100100")
XML = b'<?xml version="1.0"?><fixture>Generated D-10</fixture>'


def elements(data, number):
    return [k for k in klvs(data) if k.key[8:12] == b"\x0d\x01\x03\x01" and k.key[12:] == number]


def tones(path, channels, width, seed):
    with wave.open(str(path), "wb") as stream:
        stream.setparams((channels, width, 48000, 0, "NONE", "not compressed"))
        amplitude = (1 << (8 * width - 3))
        stream.writeframes(b"".join(int(amplitude * sin(2 * pi * (277 + c * 93 + seed) * i / 48000))
                                    .to_bytes(width, "little", signed=True)
                                    for i in range(24000) for c in range(channels)))
    return path


def wrap(name, mbps, rate, height, audio, options=(), fix=False):
    video, mxf = (WORK / f"{name}{suffix}" for suffix in (".m2v", ".mxf"))
    rate_bps = mbps * 1_000_000
    graph = f"testsrc2=size=720x{height}:rate={rate}" + (",negate" if fix else "") + ",setfield=tff"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", graph, "-frames:v", FRAMES, "-threads:v", 2,
       "-pix_fmt", "yuv422p", "-c:v", "mpeg2video", "-profile", 0, "-level", 5, "-flags", "+ildct+ilme", "-g", 1,
       "-b:v", rate_bps, "-minrate", rate_bps, "-maxrate", rate_bps, "-bufsize", mbps * 40000,
       "-intra_vlc", 1, "-non_linear_quant", 1, "-qmax", 28, "-f", "mpeg2video", video)
    kind = ("as11d10", *options) if options else ("d10",)
    ok(BMX / "raw2bmx", "-t", *kind, "-f", rate, "--repeat-index", "--seq-off", 2 if height == 512 else 0,
       "-o", mxf, f"--d10_{mbps}", video, "--wave", audio)
    return mxf


def active_words(path, channels, canonical_phase=False):
    """Add real F, U, C and parity to bmx's unflagged sample pack. Preserve the channel positions and PCM."""
    data = bytearray(path.read_bytes())
    sample_index = 0
    for item in elements(data, SOUND):
        if canonical_phase:
            data[item.value] += 1
        data[item.value] |= 128
        for offset in range(item.value + 4, item.end, 32):
            phase = sample_index % 192
            for channel in range(channels):
                at = offset + channel * 4
                value = struct.unpack_from("<I", data, at)[0]
                value |= (8 if phase == 0 else 0) | (0x20000000 if phase % 5 == 2 else 0) | (0x40000000 if phase == 2 else 0)
                value |= ((value >> 4).bit_count() % 2) << 31
                struct.pack_into("<I", data, at, value)
            sample_index += 1
    path.write_bytes(data)


def extract(path, width):
    return ok("ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path, "-map", "0:a:0",
              "-c:a", f"pcm_s{width * 8}le", "-f", f"s{width * 8}le", "-")


def extraction_agrees(path, width, expected):
    decoded = extract(path, width)
    wav = path.with_suffix(".bmx.wav")
    ok(BMX / "bmxtranswrap", "-t", "wave", "-o", wav, "--disable-video", path)
    assert decoded == wave_data(wav) == expected


def patch_expected(pcm, width, channels, first, count, dest_chan, donor, donor_first, donor_chan, donor_channels):
    for i in range(count):
        a = ((first + i) * channels + dest_chan) * width
        b = ((donor_first + i) * donor_channels + donor_chan) * width
        pcm[a:a + width] = donor[b:b + width]


def sample_offset(data, sample, channel):
    for item in elements(data, SOUND):
        count = (item.end - item.value - 4) // 32
        if sample < count:
            return item.value + 4 + sample * 32 + channel * 4
        sample -= count
    raise AssertionError(sample)


def changed_word(data, at, value):
    # Change a 24-bit sample in a flagged subframe, independently restoring parity.
    old = int.from_bytes(data[at:at + 4], "little")
    new = (old & 0x7000000F) | (value & 0xFFFFFF) << 4
    new |= ((new >> 4).bit_count() & 1) << 31
    data[at:at + 4] = new.to_bytes(4, "little")


def mutant(plan, output, name, reason, mutate):
    data = bytearray(output.read_bytes())
    mutate(data)
    candidate = WORK / f"mutant-{name}.mxf"
    candidate.write_bytes(data)
    refused(reason, "verify", *CHECK, plan, candidate)
    print(f"PASS checker refused {name}", flush=True)
    return candidate


def check_dolby(path, clean, mono):
    data = bytearray(clean.read_bytes())
    # Pa/Pb then Pc (24-bit Dolby E) / Pd, sequential across an edit-unit boundary.
    for sample, value in enumerate((0x96F872, 0xA54E1F, 0x005C00, 0x000001), 1918):
        changed_word(data, sample_offset(data, sample, 0), value)
    path.write_bytes(data)
    output = WORK / "refused-carrier.mxf"
    for master, donor in ((path, mono), (clean, path)):
        refused("Dolby E", "-i", master, "-audio", donor, "-map-a", "1.1=1.1", "-at-sample", 5000,
                "-samples", 9, "--dry-run", output, output=output)
    output = WORK / "other-channel.mxf"
    report("-i", path, "-audio", mono, "-map-a", "1.3=1.1", "-at-sample", 5, "-samples", 9, output)
    print("PASS packed ST 337 master and donor across edit units, unrelated channel allowed", flush=True)


def guided(master, fix, output, decoder, *, broken=False, position="in 4 dur 1f source-in 2"):
    import errno
    import pty

    terminal, slave = pty.openpty()
    try:
        with subprocess.Popen([CLI], stdin=slave, stdout=slave, stderr=slave) as child:
            os.close(slave)
            slave = None
            entries = [shlex.quote(str(master)), shlex.quote(str(fix)), "", position,
                       shlex.quote(str(output)), decoder]
            os.write(terminal, ("\n".join(entries) + "\n").encode())
            transcript = b""
            deadline = time.monotonic() + 30
            confirmed = False
            try:
                while True:
                    remaining = deadline - time.monotonic()
                    assert remaining > 0 and select.select([terminal], [], [], remaining)[0], transcript
                    try:
                        part = os.read(terminal, 8192)
                    except OSError as exc:
                        if exc.errno != errno.EIO:
                            raise
                        break
                    if not part:
                        break
                    transcript += part
                    if b"Type yes to confirm." in transcript and not confirmed:
                        assert decoder and b"This repair requires FFmpeg." in transcript and not output.exists(), transcript
                        os.write(terminal, b"yes\n")
                        confirmed = True
                expected = 1 if decoder and (broken or decoder != "ffmpeg") else 0
                assert child.wait(timeout=5) == expected, transcript
                assert b"This repair requires FFmpeg." in transcript, transcript
                if broken:
                    assert b"couldn't decode the fix" in transcript, transcript
                elif expected:
                    assert b"There is no program at" in transcript, transcript
                elif decoder:
                    assert b"Picture check passed." in transcript, transcript
                else:
                    assert not confirmed, transcript
                assert output.exists() == bool(decoder and not expected), transcript
            finally:
                if child.poll() is None:
                    child.kill()
    finally:
        if slave is not None:
            os.close(slave)
        os.close(terminal)


def companion(master, donor, broken):
    agent = Path(__file__).resolve().parents[1] / "agent"
    sys.path.insert(0, str(agent / "tests"))
    from agent_mcp_terminal import confirm

    root = WORK / "companion-media"
    root.mkdir()
    for movie in (master, donor, broken):
        shutil.copyfile(movie, root / movie.name)
    command = [sys.executable, "-I", str(agent / "hotsplice_agent.py"), "--root", str(root),
               "--state", str(WORK / "companion-state"), "--hotsplice", str(CLI)]

    def request(*args, statuses=(0,)):
        result = subprocess.run([*command, "--json", *map(str, args)], capture_output=True, timeout=90)
        assert result.returncode in statuses, (args, result.stdout, result.stderr)
        return json.loads(result.stdout or result.stderr)

    output = root / "companion-fixed.mxf"
    args = ("plan", master.name, donor.name, 4, 5, 2, output.name, "--wait")
    error = request(*args, statuses=(1,))
    assert "D-10/IMX picture repairs require --picture-check ffmpeg" in error["message"], error
    assert not output.exists()
    planned = request(*args, *CHECK)
    assert planned["picture_check"]["decoder"] == "FFmpeg", planned
    plan_id = planned["plan_id"]
    confirm([*command, "approve", plan_id], rb"Decoder +FFmpeg [^\r\n]+[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")

    def apply(plan_id):
        job = request("apply", plan_id)["job_id"]
        deadline = time.monotonic() + 60
        while (done := request("job-status", job))["state"] in ("queued", "running"):
            assert time.monotonic() < deadline, done
            time.sleep(0.05)
        return done

    done = apply(plan_id)
    assert done["state"] == "succeeded" and output.exists(), done
    assert done["result"]["native"]["result"]["picture_check"]["status"] == "checked", done

    recipe = root / "companion-sound.json"
    recipe.write_text(json.dumps([
        {"kind": "audio", "donor": donor.name, "at_sample": start, "donor_first": 12,
         "samples": 8, "map": "1.1=1.2"} for start in (0, 1920)
    ]))
    output = root / "companion-sound.mxf"
    planned = request("plan-many", master.name, recipe.name, output.name, "--wait")
    plan_id = planned["plan_id"]
    confirm([*command, "approve", plan_id],
            rb"Picture copied unchanged[^\r\n]*[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")
    done = apply(plan_id)
    assert done["state"] == "succeeded" and output.exists(), done

    output = root / "companion-broken.mxf"
    # FFmpeg may see the bad slice while probing its first output frame or on full decode.
    planned = request("plan", master.name, broken.name, 4, 5, 2, output.name, "--wait", *CHECK, statuses=(0, 1))
    if "plan_id" in planned:
        plan_id = planned["plan_id"]
        confirm([*command, "approve", plan_id], rb"Type (APPROVE [A-Z0-9]+) to approve")
        done = apply(plan_id)
        assert done["state"] == "failed", done
    else:
        assert planned["code"] == "cli_refused", planned
        done = planned
    assert "couldn't decode the fix" in json.dumps(done) and not output.exists(), done


def picture_gate(master, donor):
    why = "D-10/IMX picture repairs require --picture-check ffmpeg"
    output = WORK / "gate-output.mxf"
    plan = WORK / "gate.json"
    batch = WORK / "gate-batch.json"
    many = WORK / "gate-many.json"
    recipe = WORK / "gate-fixes.json"
    broken = WORK / "gate-broken.mxf"
    data = bytearray(donor.read_bytes())
    picture = elements(data, PICTURE)[2]
    start = data.index(bytes.fromhex("00000101"), picture.value, picture.end) + 64
    assert start + 512 < picture.end
    data[start:start + 512] = bytes(512)
    broken.write_bytes(data)

    def recipes(fix):
        plan.write_bytes(ok(CLI, "plan", master, fix, 4, 5, 2))
        recipe.write_text(json.dumps([picture_fix(str(fix), 0, 1, 0), picture_fix(str(fix), 4, 5, 2)]))
        many.write_bytes(ok(CLI, "plan-many", master, recipe))
        batch.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": "0", "output": str(output)}]))

    recipes(donor)
    direct = ("-i", master, "-patch", donor, "--in", "4", "--duration", "1f", "--source-in", "2", output)
    for index, args in enumerate((direct, ("apply", plan, output), ("apply", many, output), ("batch", batch))):
        refused(why, *args, output=output)
        refused("There is no program at", *args[:-1], "--picture-check", WORK / "missing-ffmpeg", args[-1], output=output)
        receipt = report(*args[:-1], *CHECK, "--all-levels", args[-1])
        if args[0] == "batch":
            receipt = receipt["jobs"][0]
        assert receipt["picture_check"]["status"] == "checked", receipt
        assert receipt["levels_check"]["coverage"] == "none" and receipt["levels_check"]["checked"] == 0, receipt
        if args[0] == "apply":
            refused(why, "verify", args[1], output)
            plan_sha = hashlib.sha256(args[1].read_bytes()).hexdigest()
            output_sha = hashlib.sha256(output.read_bytes()).hexdigest()
            archive = ("verify", "--archive", plan_sha, output_sha)
            refused(why, *archive, args[1], output)
            result = report(*archive, *CHECK, args[1], output)
            assert result["archive_verification"]["output"]["sha256"] == output_sha, result
            assert result["picture_check"]["pictures"] == FRAMES, result
            checksum(output, result)
        output.rename(WORK / f"gate-passed-{index}.mxf")

    recipes(broken)
    direct = ("-i", master, "-patch", broken, "--in", "4", "--duration", "1f", "--source-in", "2", output)
    for args in (direct, ("apply", plan, output), ("apply", many, output), ("batch", batch)):
        refused("FFmpeg couldn't decode the fix", *args[:-1], *CHECK, args[-1], output=output)

    if os.name != "nt":
        guided(master, donor, WORK / "guided-cancelled.mxf", "")
        guided(master, donor, WORK / "guided-missing.mxf", str(WORK / "missing-ffmpeg"))
        guided(master, donor, WORK / "guided-fixed.mxf", "ffmpeg")
        guided(master, broken, WORK / "guided-broken.mxf", "ffmpeg", broken=True)
        companion(master, donor, broken)
    sound_output = WORK / "gate-sound-only.mxf"
    sound_recipe = WORK / "gate-sound-fixes.json"
    sound_plan = WORK / "gate-sound.json"
    sound_recipe.write_text(json.dumps([
        {"kind": "audio", "donor": str(donor), "at_sample": start, "donor_first": 12,
         "samples": 8, "map": "1.1=1.2"} for start in (0, 1920)
    ]))
    sound_plan.write_bytes(ok(CLI, "plan-many", master, sound_recipe))
    no_decoder = os.environ | {"PATH": ""}
    for operation in ("apply", "verify"):
        result = subprocess.run([CLI, "--json", operation, sound_plan, sound_output],
                                env=no_decoder, capture_output=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)
        checksum(sound_output, json.loads(result.stdout)["result"])
    assert shown(sound_output) == shown(master)
    print("PASS required FFmpeg gate for D-10 picture repairs, damaged-fix refusals and decoder-free sound repairs", flush=True)


def generated():
    mono = tones(WORK / "mono.wav", 1, 3, 707)
    xml = WORK / "header.xml"
    xml.write_bytes(XML)
    for height in (608, 512):
        rate = "25" if height == 608 else "30000/1001"
        for mbps in (30, 40, 50):
            name = f"{height}-{mbps}"
            channels, width = (4, 2) if mbps == 40 else (8, 3)
            wav = tones(WORK / f"{name}-master.wav", channels, width, 0)
            fixed_wav = tones(WORK / f"{name}-fix.wav", channels, width, 31)
            is_x7 = height == 608 and mbps == 50
            options = ("--spec-id", "as11-x7", "--embed-xml", xml) if is_x7 else ()
            master = wrap(name, mbps, rate, height, wav, options)
            donor = wrap(f"{name}-fix", mbps, rate, height, fixed_wav, fix=True)
            if mbps != 40:
                active_words(master, channels, height == 512 and mbps == 50)
                active_words(donor, channels, height == 512 and mbps == 50)
            data = master.read_bytes()
            items = elements(data, SOUND)
            counts = [(item.end - item.value - 4) // 32 for item in items]
            assert len(items) == FRAMES
            if height == 512:
                assert counts[:10] == [1602, 1601, 1602, 1602, 1601] * 2, counts
            else:
                assert counts == [1920] * FRAMES
            boundary = sum(counts[:3])
            # Overlap in two channels, route from different sources, and cross three audio units.
            length, other = sum(counts[3:5]) + 9, 29
            picture_ranges = [(0, 1, 7), (4, 8, 2), (11, 12, 5)]
            edits = [picture_fix(str(donor), *span) for span in picture_ranges]
            edits += [{"kind": "audio", "donor": str(fixed_wav), "at_sample": boundary - 3, "donor_first": 93,
                       "samples": length, "map": f"1.{channels}=1.2"},
                      {"kind": "audio", "donor": str(donor), "at": 3, "donor_first": 155,
                       "samples": other, "map": f"1.1=1.{channels}"}]
            fixes, plan, output = (WORK / f"{name}-{suffix}" for suffix in ("fixes.json", "plan.json", "out.mxf"))
            fixes.write_text(json.dumps(edits))
            plan.write_bytes(ok(CLI, "plan-many", master, fixes))
            preview = report("apply", "--dry-run", *CHECK, plan, output)
            assert preview["dry_run"] and not output.exists()
            result = report("apply", "--picture-check", "ffmpeg", plan, output)
            assert result["picture_check"]["status"] == "checked"
            checksum(output, result)
            checksum(output, report("verify", *CHECK, plan, output))

            expected, fix_pictures = shown(master), shown(donor)
            for start, end, source in picture_ranges:
                replacement = fix_pictures[source:source + end - start]
                assert all(x != y for x, y in zip(expected[start:end], replacement, strict=True))
                expected[start:end] = replacement
            assert shown(output) == expected
            expected_pcm = bytearray(wave_data(wav)[:sum(counts) * channels * width])
            patch_expected(expected_pcm, width, channels, boundary - 3, length, channels - 1,
                           wave_data(fixed_wav), 93, 1, channels)
            patch_expected(expected_pcm, width, channels, boundary, other, 0, wave_data(fixed_wav), 155, channels - 1, channels)
            extraction_agrees(output, width, expected_pcm)
            assert metadata(master) == metadata(output)
            if is_x7:
                picture_gate(master, donor)
                assert report("inspect", output)["mxf"]["broadcast"]["label"] == "AS-11 X7"
                assert XML in data and XML in output.read_bytes()
                check_dolby(WORK / "packed-dolby.mxf", master, mono)

                def wrong_parity(d):
                    at = sample_offset(d, boundary, 0)
                    d[at + 3] ^= 128
                mutant(plan, output, "aes3-parity", "wrong parity", wrong_parity)

                def wrong_samples(d, one, two):
                    a, b = (sample_offset(d, sample, channel) for sample, channel in (one, two))
                    va, vb = ((int.from_bytes(d[x:x + 4], "little") >> 4) & 0xFFFFFF for x in (a, b))
                    assert va != vb
                    changed_word(d, a, vb)
                    changed_word(d, b, va)
                mutant(plan, output, "aes3-swapped-channels", "sound differs from the request",
                        lambda d: wrong_samples(d, (boundary + 6, 0), (boundary + 6, channels - 1)))
                mutant(plan, output, "aes3-shifted-sample", "sound differs from the request",
                        lambda d: wrong_samples(d, (boundary + 6, 0), (boundary + 7, 0)))

                def wrong_field(d):
                    item = elements(d, PICTURE)[4]
                    code = d.index(bytes.fromhex("000001b58f"), item.value, item.end)
                    d[code + 7] ^= 128
                field = mutant(plan, output, "field-order", "top field first", wrong_field)

                def wrong_size(d):
                    for table in (item for item in klvs(d) if item.key[8:] == INDEX):
                        at = property_offset(d, table, 0x3F05)
                        d[at + 3] ^= 1
                size = mutant(plan, output, "edit-unit-size", "constant index byte count", wrong_size)
                for path, reason in ((field, b"wrong D-10 field order"), (size, b"seeking through the index")):
                    check = run(CHECKS, "bytes", master, donor, path, 4, 8, 2)
                    assert check.returncode == 1 and reason in check.stdout, check.stdout

                def changed_cadence(d):
                    first_item = elements(d, SOUND)[0]
                    d[first_item.value + 1] ^= 1
                mutant(plan, output, "invalid-aes3-count", "sample cadence", changed_cadence)
                direct = WORK / "direct-fade.mxf"
                result = report("-i", master, "-audio", mono, "-map-a", "1.1=1.1", "-at", 1,
                                "-from-sample", 2, "-samples", 19, "--fade", 5, direct)
                checksum(direct, result)
                original_pcm = extract(master, width)
                expected_fade = bytearray(original_pcm)
                source = wave_data(mono)
                for i in range(19):
                    pos = (1920 + i) * channels * width
                    src = (2 + i) * width
                    a = int.from_bytes(original_pcm[pos:pos + width], "little", signed=True)
                    b = int.from_bytes(source[src:src + width], "little", signed=True)
                    weight = min(4, i, 18 - i)
                    expected_fade[pos:pos + width] = round(Fraction(a * (4 - weight) + b * weight, 4)).to_bytes(
                        width, "little", signed=True)
                extraction_agrees(direct, width, expected_fade)
                assert shown(direct) == shown(master)
                print("PASS direct PCM with active parity and fade", flush=True)
            if height == 512:
                # Decode each repaired picture by direct seek to check the constant index independently.
                for frame in range(FRAMES):
                    assert shown(output, frame, 1, float(Fraction(rate))) == expected[frame:frame + 1]
            print(f"PASS {name} {width * 8}-bit {channels}ch picture, PCM, cadence, bmx metadata and plan verification", flush=True)


def real(samples):
    name = "as-11-ukdpp-imx-50mbps-pal"
    master = samples / f"{name}.mxf"
    donor = WORK / f"{name}-local-copy.mxf"
    shutil.copyfile(master, donor)
    plan, output = (WORK / f"{name}-{suffix}" for suffix in ("plan.json", "out.mxf"))
    plan.write_bytes(ok(CLI, "plan", master, donor, 10, 13, 22))
    result = report("apply", "--picture-check", "ffmpeg", plan, output)
    assert result["picture_check"]["status"] == "checked"
    before = shown(master)
    replacement = before[22:25]
    assert all(x != y for x, y in zip(before[10:13], replacement, strict=True))
    before[10:13] = replacement
    assert shown(output) == before
    assert extract(master, 3) == extract(output, 3)
    assert metadata(master) == metadata(output)
    assert report("inspect", output)["mxf"]["broadcast"]["label"] == "AS-11 UK DPP SD"
    print(f"PASS local {name} picture, retained sound and bmx metadata, MD5 {checksum(output, result)}", flush=True)

    master = samples / "IMX_XDCAM_50Mbit_SD.mxf"
    pcm = tones(WORK / "local-fix.wav", 1, 2, 707)
    output = WORK / "local-imx-sound.mxf"
    result = report("-i", master, "-audio", pcm, "-map-a", "1.4=1.1", "-at-sample", 1917, "-samples", 17, output)
    expected = bytearray(extract(master, 2))
    patch_expected(expected, 2, 8, 1917, 17, 3, wave_data(pcm), 0, 0, 1)
    extraction_agrees(output, 2, expected)
    assert shown(master) == shown(output) and metadata(master) == metadata(output)
    print(f"PASS local IMX 50 sound, retained picture, bmx reopen, MD5 {checksum(output, result)}", flush=True)

    ntsc = samples / "as-11-ukdpp-imx-50mbps-ntsc.mxf"
    copy = WORK / "ntsc-copy.mxf"
    shutil.copyfile(ntsc, copy)
    assert metadata(ntsc)
    refused("carry their own timecode", "plan", ntsc, copy, 10, 13, 22)
    for path in (samples / "as-11-ukdpp-imx-50mbps-pal.mxf", ntsc):
        mono = tones(WORK / f"{path.stem}.wav", 1, 3, 707)
        output = WORK / "refused-parity.mxf"
        for channel in range(1, 5):
            refused("invalid parity", "-i", path, "-audio", mono, "-map-a", f"1.{channel}=1.1", "-at-sample", 0,
                    "-samples", 9, output, output=output)
    no_rip = samples / "xdcamimx-30mbps-pal.mxf"
    refused("no list of its partitions (RIP)", "plan", no_rip, copy, 0, 1, 0)
    print("PASS local refusals for compound picture timecode, source AES3 parity and missing RIP", flush=True)


if __name__ == "__main__":
    WORK.mkdir(parents=True, exist_ok=False)
    if GROUP == "generated":
        generated()
    elif GROUP == "real":
        real(Path(sys.argv[5]).resolve())
    else:
        raise ValueError(GROUP)
