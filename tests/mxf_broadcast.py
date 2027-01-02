# SPDX-License-Identifier: GPL-3.0-only
"""Broadcast MXF repair with generated FFmpeg/bmx 1.6 fixtures.

    mxf_broadcast.py BUILD_DIRECTORY NEW_WORK_DIRECTORY GROUP BMX_BIN [LOCAL_BROADCAST_DIRECTORY]

Groups: avc, mpeg, real. The real group uses local samples and never acquires media.
"""
from fractions import Fraction
import hashlib
import json
import shutil
from pathlib import Path
import struct
import sys

from mxf_coded import BMX, CLI, GROUP, WORK, XDCAM, entry_place, mpeg, shown
from mxf_reader import klvs, property_offset
from mxf_wide import ok, picture_fix, refused, run, sound_fix, sound_values, wave, wave_data

FRAMES = 36
ANC = bytes.fromhex("0d01030117")
PSE = bytes.fromhex("060e2b34010101010d0c010101010d00")
SEGMENT = bytes.fromhex("060e2b34025301010d0107010b020100")
XML = '<?xml version="1.0" encoding="UTF-8"?><test xml:lang="en">Broadcast fixture</test>'


def report(*args):
    return json.loads(ok(CLI, "--json", *args))["result"]



def checksum(path, receipt):
    with path.open("rb") as stream:
        digest = hashlib.md5(usedforsecurity=False)
        while block := stream.read(1024 * 1024):
            digest.update(block)
    assert receipt["output_md5"] == digest.hexdigest(), (path, receipt)
    return digest.hexdigest()

def wrap(name, kind, rate, coding, video, tracks, *options, timecode="10:00:00:00", frames=FRAMES, fix=False, picture=(), ancillary=()):
    path = WORK / f"{name}.mxf"
    audio = [part for i, channels in enumerate(tracks) for part in
             ("--wave", wave(f"{name}-{i}.wav", channels, "25", frames, seed=i + 1 + 50 * fix))]
    ok(BMX / "raw2bmx", "-t", kind, "-f", rate, "-y", timecode, "--dur", frames,
       *options, "-o", path, *picture, coding, video, *audio, *ancillary)
    return path


def avci(name, rate, height, fix):
    path = WORK / f"{name}.h264"
    width = 1920 if height == 1080 else 1280
    graph = (f"testsrc2=size={width}x{height}:rate={rate},noise=alls=5:allf=t"
             + (",negate" if fix else "") + (",setfield=tff" if height == 1080 else "")
             + ",setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709")
    params = "stitchable=1:tff=1" if height == 1080 else "stitchable=1"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", graph, "-frames:v", FRAMES,
       "-threads:v", 4, "-c:v", "libx264", "-avcintra-class", 100, "-pix_fmt", "yuv422p10le",
       "-x264-params", params, "-f", "h264", path, timeout=90)
    return path


def caption_packets(rate, fix=False):
    """One ST 436 8-bit VANC line per frame, with a CEA-708 CDP and 608 compatibility pairs."""
    path = WORK / f"captions-{rate.replace('/', '-')}-{fix}.bin"
    # Rate codes and triplets per frame for 29.97 and 59.94.
    code, count = {"30000/1001": (4, 20), "60000/1001": (7, 10)}[rate]
    packets = []
    for frame in range(FRAMES):
        offset = frame + 100 * fix
        # EOC control pair alternates with odd parity caption text.
        pair = bytes.fromhex("942f" if frame % 2 else ("c849" if fix else "49c8"))
        triplets = b"\xfc" + pair + b"\xfa\0\0" * (count - 1)
        cdp = bytearray(b"\x96\x69" + bytes((0, code << 4 | 15, 0x43))
                        + struct.pack(">H", offset) + bytes((0x72, 0xe0 | count)) + triplets
                        + b"\x74" + struct.pack(">H", offset))
        # CDP length includes the footer and checksum byte.
        cdp[2] = len(cdp) + 1
        cdp.append(-sum(cdp) % 256)
        payload = bytes((0x61, 0x01, len(cdp))) + cdp
        packets.append(struct.pack(">HHBBHII", 1, 9, 1, 4, len(payload), len(payload), 1) + payload)
    path.write_bytes(b"".join(packets))
    return ("--anc-const", len(packets[0]), "--anc", path)


def data_essence(path):
    data = path.read_bytes()
    return [data[k.value:k.end] for k in klvs(data) if k.key[8:13] == ANC]


def picture_partition_counts(path):
    counts = []
    for k in klvs(path.read_bytes()):
        if k.key[:13] == bytes.fromhex("060e2b34020501010d01020101") and k.key[13] in (2, 3, 4):
            counts.append(0)
        if k.key[8:13] == bytes.fromhex("0d01030115"):
            counts[-1] += 1
    return [count for count in counts if count]


def metadata(path):
    """Independent bmx dump of the AS-11 or AS-10 block, without container paths."""
    info = ok(BMX / "mxf2raw", "--info", "--as11", "--as10", "--check-complete", "--check-end", path)
    _, sep, block = info.partition(b"  AS11:")
    return sep + block if sep else info.partition(b"  AS10:")[2]


def pcm(path):
    data = path.read_bytes()
    return [b"".join(data[a:b] for a, b in spans) for spans in sound_values(data)]


def mixed(name, master, donor, rate, channels, ranges, *, label=None, anc=False, frames=FRAMES):
    before = report("inspect", master)["mxf"]
    if label:
        assert before["broadcast"]["label"] == label, before
        assert f"Labelled {label}" in ok(CLI, "describe", master).decode()
    output, plan, fixes = (WORK / f"{name}-{suffix}" for suffix in ("out.mxf", "plan.json", "fixes.json"))
    audio = wave(f"{name}-patch.wav", 1, "25", 1, seed=189)
    first, middle, last = 0, int(Fraction(48000, 1) / Fraction(rate) * 12) - 16, len(pcm(master)[0]) // (3 * channels) - 32
    edits = [picture_fix(str(donor), start, end, source) for start, end, source in ranges]
    edits += [sound_fix(str(audio), place, 32, f"1.{channels}=1.1", None, donor_first=i * 32)
              for i, place in enumerate((first, middle, last))]
    fixes.write_text(json.dumps([{k: v for k, v in edit.items() if k != "layout"} for edit in edits]))
    plan.write_bytes(ok(CLI, "plan-many", master, fixes))
    preview = report("--dry-run", "apply", plan, output)
    assert preview["dry_run"] and "output_md5" not in preview and not output.exists(), preview
    result = report("apply", plan, output)
    assert result["media_verified"] and result["mxf_retained_bytes_verified"], result
    if label:
        assert preview["broadcast"] == result["broadcast"] == before["broadcast"]
        assert preview.get("broadcast_warnings") == result.get("broadcast_warnings")
    if anc:
        info = ok(BMX / "mxf2raw", "--info", "--st436-mf", 5, output)
        assert b"EIA 708B Data mapping into VANC space" in info
        assert len(set(data_essence(master))) == frames
        assert data_essence(master) == data_essence(output)
        assert any("captions" in s for s in result["broadcast_warnings"]), result
    expected, donor_frames = shown(master), shown(donor)
    for start, end, source in ranges:
        assert all(a != b for a, b in zip(expected[start:end], donor_frames[source:source + end - start]))
        expected[start:end] = donor_frames[source:source + end - start]
    assert shown(output) == expected, name
    expected_pcm = pcm(master)
    words = bytearray(expected_pcm[0])
    new = wave_data(audio)
    for i, place in enumerate((first, middle, last)):
        for sample in range(32):
            dest = ((place + sample) * channels + channels - 1) * 3
            at = (i * 32 + sample) * 3
            words[dest:dest + 3] = new[at:at + 3]
    expected_pcm[0] = words
    assert pcm(output) == expected_pcm, name
    assert metadata(master) == metadata(output), name
    assert picture_partition_counts(master) == picture_partition_counts(output), name
    checksum(output, result)
    checksum(output, report("verify", plan, output))
    print(f"PASS {name} exact decoded picture, exact PCM, bmx metadata, saved-plan checker", flush=True)
    return plan, output, before


def corrupt(plan, path, name, mutate):
    data = bytearray(path.read_bytes())
    mutate(data)
    changed = WORK / f"mutant-{name}.mxf"
    changed.write_bytes(data)
    result = run(CLI, "--json", "verify", plan, changed)
    assert result.returncode > 0, (name, result.stdout, result.stderr)
    print(f"PASS checker refused {name}", flush=True)


def primer_tags(data):
    primer = next(klv for klv in klvs(data) if klv.key.hex().endswith("01050100"))
    return {bytes(data[i + 2:i + 18]): struct.unpack_from(">H", data, i)[0]
            for i in range(primer.value + 8, primer.end, 18)}


def pse_offset(data):
    tag = primer_tags(data)[PSE]
    dpp = next(k for k in klvs(data) if k.key.hex().endswith("0d0c010101010000"))
    return property_offset(data, dpp, tag)



def assert_reset(result):
    assert result["pse_not_tested"]
    assert "PSE: not tested" in result["broadcast_label"], result
    assert (result["broadcast"]["pse"], result["broadcast"]["pse_code"]) == ("not tested", 2), result


def plain_reset(*args):
    result = run(CLI, *args)
    text = result.stdout + result.stderr
    assert result.returncode == 0 and b"PSE: not tested" in text and b"PSE: passed" not in text, text


def archived_repair(plan, master, donor, output):
    restored = WORK / (plan.stem + "-restored")
    restored.mkdir()
    remapped = {}
    for source in (master, donor):
        copy = restored / source.name
        shutil.copyfile(source, copy)
        remapped[str(source)] = str(copy)
    restored_output = restored / output.name
    shutil.copyfile(output, restored_output)
    paths = restored / "sources.json"
    paths.write_text(json.dumps(remapped), encoding="utf-8")

    plan_sha = hashlib.sha256(plan.read_bytes()).hexdigest()
    output_sha = hashlib.sha256(output.read_bytes()).hexdigest()
    options = ("--archive", plan_sha, output_sha, "--source-map", paths)
    result = report("verify", *options, plan, restored_output)
    assert_reset(result)
    checksum(restored_output, result)
    receipt = result["archive_verification"]
    assert receipt["output"]["sha256"] == output_sha and result["media_verified"], result
    assert {item["saved_path"]: item["path"] for item in receipt["sources"]} == remapped, receipt
    assert result["extended_attributes_verified"] is False and result["native_file_flags_verified"] is False
    plain_reset("verify", *options, plan, restored_output)

    # A matching archive digest is insufficient if the picture or metadata proof fails.
    data = bytearray(restored_output.read_bytes())
    tag = primer_tags(data)[PSE]
    for item in klvs(data):
        if item.key.hex().endswith("0d0c010101010000"):
            data[property_offset(data, item, tag)] = 0
    restored_output.write_bytes(data)
    edited_options = ("--archive", plan_sha, hashlib.sha256(data).hexdigest(), "--source-map", paths)
    many = json.loads(plan.read_bytes())["version"] == 4
    why = "Output bytes differ from the intended source" if many else "expected only the UK DPP PSE result"
    refused(why, "verify", *edited_options, plan, restored_output)
    shutil.rmtree(restored)
    print(f"PASS {plan.stem} restored-copy receipt and PSE proof", flush=True)


def companion_pse(master, donor, manifest):
    agent = Path(__file__).resolve().parents[1] / "agent/hotsplice_agent.py"
    media = WORK / "agent-media"
    media.mkdir()
    for source in (master, donor):
        shutil.copyfile(source, media / source.name)
    command = [sys.executable, "-I", agent, "--root", media, "--state", WORK / "pse-agent-state",
               "--hotsplice", CLI.with_suffix(".exe") if sys.platform == "win32" else CLI]
    single = ("plan", master.name, donor.name, 0, FRAMES, 0, "agent-single.mxf")
    recipe = media / "agent-fixes.json"
    edits = json.loads(manifest.read_bytes())
    for edit in edits:
        edit["donor"] = donor.name
    recipe.write_text(json.dumps(edits), encoding="utf-8")
    many = ("plan-many", master.name, recipe.name, "agent-many.mxf")
    for args, frames in ((single, FRAMES), (many, 3)):
        reply = json.loads(ok(*command, "--json", *args, "--wait", "--all-levels", "--pse-not-tested"))
        assert reply["state"] == "approval_required" and not (media / args[-1]).exists(), reply
        assert reply["native"]["result"]["pse_not_tested"] is True, reply
        assert reply["levels_check"] == {"coverage": "none", "checked": 0, "inserted": frames}, reply
    print("PASS companion PSE reset and levels coverage for single and multi-fix plans", flush=True)


def delivery_controls(master, donor, plain_picture, pcm_donor):
    reset = WORK / "dpp-pse-reset.mxf"
    plan = WORK / "dpp-pse-reset.json"
    planned = json.loads(ok(CLI, "--json", "plan", "--all-levels", master, donor, 0, FRAMES, 0, "--pse-not-tested"))
    assert planned["findings"]["levels_check"] == {"coverage": "none", "checked": 0, "inserted": FRAMES}, planned
    plan.write_bytes(ok(CLI, "plan", master, donor, 0, FRAMES, 0, "--pse-not-tested"))
    assert json.loads(plan.read_bytes()) == planned["result"], planned
    assert json.loads(plan.read_bytes())["pse_not_tested"] is True
    preview = report("--dry-run", "apply", "--all-levels", plan, reset)
    assert preview["levels_check"] == planned["findings"]["levels_check"], preview
    assert preview["pse_not_tested"] and "output_md5" not in preview and not reset.exists()
    result = report("apply", plan, reset)
    assert_reset(preview)
    assert_reset(result)
    plain_reset("apply", plan, WORK / "dpp-plain-receipt.mxf")
    checksum(reset, result)
    checksum(reset, report("verify", plan, reset))
    archived_repair(plan, master, donor, reset)
    assert report("inspect", reset)["mxf"]["broadcast"]["pse"] == "not tested"
    before, after = metadata(plain_picture), metadata(reset)
    assert b"pse_pass" in before and b"pse_pass" in after
    differing = [(a, b) for a, b in zip(before.splitlines(), after.splitlines(), strict=True) if a != b]
    assert len(differing) == 1 and all(b"pse_pass" in line for line in differing[0]), differing
    expected = bytearray(plain_picture.read_bytes())
    expected[pse_offset(expected)] = 2
    assert expected == reset.read_bytes()

    corrupt(plan, reset, "stale-pse-after-reset", lambda data: data.__setitem__(pse_offset(data), 1))
    def altered_loudness(data):
        tag = primer_tags(data)[bytes.fromhex("060e2b34010101010d0c010101011300")]
        dpp = next(k for k in klvs(data) if k.key.hex().endswith("0d0c010101010000"))
        at = property_offset(data, dpp, tag)
        data[at] ^= 1
    corrupt(plan, reset, "loudness-with-pse-reset", altered_loudness)
    direct = WORK / "dpp-direct-pse-reset.mxf"
    checksum(direct, report("--pse-not-tested", "-i", master, "-patch", donor, "-at", 0, direct))
    assert direct.read_bytes() == reset.read_bytes()
    print("PASS PSE default preserved, opt-in changed one byte and one bmx field, verifier refused mutants", flush=True)

    # Duplicate the complete closed header metadata in the footer (KAG 1).
    repeated = bytearray(master.read_bytes())
    items = list(klvs(bytes(repeated)))
    header = items[0]
    footer = next(k for k in items if k.key.hex().startswith("060e2b34020501010d010201010404"))
    size = struct.unpack_from(">Q", repeated, header.value + 32)[0]
    assert struct.unpack_from(">Q", repeated, footer.value + 32)[0] == 0
    struct.pack_into(">Q", repeated, footer.value + 32, size)
    repeated[footer.end:footer.end] = repeated[header.end:header.end + size]
    repeated_master = WORK / "dpp-repeated-master.mxf"
    repeated_master.write_bytes(repeated)
    repeated_manifest = WORK / "dpp-repeated-fixes.json"
    repeated_manifest.write_text(json.dumps([picture_fix(str(donor), 0, 2, 0),
                                             picture_fix(str(donor), FRAMES - 1, FRAMES, FRAMES - 1)]))
    repeated_plan = WORK / "dpp-repeated-plan.json"
    repeated_plan.write_bytes(ok(CLI, "plan-many", repeated_master, repeated_manifest, "--pse-not-tested"))
    repeated_reset = WORK / "dpp-repeated-reset.mxf"
    result = report("apply", repeated_plan, repeated_reset)
    assert_reset(result)
    checksum(repeated_reset, result)
    plain_reset("apply", repeated_plan, WORK / "dpp-repeated-plain.mxf")

    batch = WORK / "dpp-batch.json"
    batch_output = WORK / "dpp-batch.mxf"
    batch.write_text(json.dumps([{"master": str(master), "patch": str(donor), "at": "0", "output": str(batch_output)}]))
    batch_result = report("batch", "--pse-not-tested", batch)
    assert batch_result["completed"] == 1
    assert_reset(batch_result["jobs"][0])
    assert batch_output.read_bytes() == reset.read_bytes()
    batch.write_text(batch.read_text().replace(batch_output.name, "dpp-batch-plain.mxf"))
    plain_reset("batch", "--pse-not-tested", batch)
    checksum(repeated_reset, report("verify", repeated_plan, repeated_reset))
    archived_repair(repeated_plan, repeated_master, donor, repeated_reset)
    companion_pse(repeated_master, donor, repeated_manifest)
    data = repeated_reset.read_bytes()
    tag = primer_tags(data)[PSE]
    copies = [property_offset(data, k, tag) for k in klvs(data) if k.key.hex().endswith("0d0c010101010000")]
    assert len(copies) == 2 and all(data[at] == 2 for at in copies)
    corrupt(repeated_plan, repeated_reset, "stale-pse-footer", lambda data: data.__setitem__(copies[-1], 0))
    print("PASS multi-fix PSE reset of both header and footer copies", flush=True)


    # Frame-mode ST 337 with Pa/Pb and Pc/Pd in different MXF edit units and mono tracks.
    packed = bytearray(master.read_bytes())
    tracks = sound_values(bytes(packed))
    word_count = (tracks[0][0][1] - tracks[0][0][0]) // 3
    for channel, words in enumerate(((0x96f872, 0x5c00), (0xa54e1f, 3648 * 24))):
        _, end = tracks[channel][0]
        packed[end - 3:end] = words[0].to_bytes(3, "little")
        first, _ = tracks[channel][1]
        packed[first:first + 3] = words[1].to_bytes(3, "little")
    carrier = WORK / "dpp-dolby-e-markers.mxf"
    carrier.write_bytes(packed)
    refused("Dolby E", "-i", carrier, "-audio", pcm_donor, "-map-a", "2.1=1.1",
            "-at-sample", word_count + 5, WORK / "dpp-refused.mxf", output=WORK / "dpp-refused.mxf")
    edits = WORK / "dpp-carrier-edits.json"
    edits.write_text(json.dumps([picture_fix(str(donor), 0, 1, 0),
                               {"kind": "audio", "donor": str(pcm_donor), "at_sample": word_count + 5,
                                "donor_first": 0, "samples": 10, "map": "2.1=1.1"}]))
    refused("Dolby E", "plan-many", carrier, edits)
    unaffected = WORK / "dpp-unaffected-channel.mxf"
    checksum(unaffected, report("-i", carrier, "-audio", pcm_donor, "-map-a", "3.1=1.1", "-at-sample", 7, unaffected))
    assert pcm(unaffected)[:2] == pcm(carrier)[:2]
    print("PASS ST 337 split mono across edit units, mixed plan refusal and unaffected channel repair", flush=True)

def avc():
    rate = "25"
    video, fix = [avci(f"dpp-{replace}", rate, 1080, replace) for replace in (False, True)]
    coding = "--avci100_1080i"
    seg = WORK / "parts.txt"
    seg.write_text("1/2 10:00:00:00 00:00:00:12\n2/2 10:00:00:14 00:00:00:22\n")
    dpp = ("--dm", "as11", "ProgrammeTitle", "Generated programme",
           "--dm", "as11", "SeriesTitle", "Generated series",
           "--dm", "as11", "EpisodeTitleNumber", "1",
           "--dm", "as11", "ShimName", "UK DPP HD",
           "--dm", "as11", "ShimVersion", "1.1",
           "--dm", "as11", "AudioTrackLayout", "3",
           "--dm", "as11", "PrimaryAudioLanguage", "eng",
           "--dm", "as11", "ClosedCaptionsPresent", "false",
           "--dm", "dpp", "ProductionNumber", "TEST/0001/01",
           "--dm", "dpp", "Synopsis", "Generated test",
           "--dm", "dpp", "Originator", "Test",
           "--dm", "dpp", "CopyrightYear", "2027",
           "--dm", "dpp", "ThreeD", "false",
           "--dm", "dpp", "SecondaryAudioLanguage", "zxx",
           "--dm", "dpp", "TertiaryAudioLanguage", "zxx",
           "--dm", "dpp", "LineUpStart", "0",
           "--dm", "dpp", "IdentClockStart", "0",
           "--dm", "dpp", "AudioDescriptionPresent", "false",
           "--dm", "dpp", "OpenCaptionsPresent", "false",
           "--dm", "dpp", "SigningPresent", "1",
           "--dm", "dpp", "CompletionDate", "2027-01-01",
           "--dm", "dpp", "ContactEmail", "test@example.com",
           "--dm", "dpp", "ContactTelephoneNumber", "0",
           "--dm", "dpp", "PSEPass", "0",
           "--dm", "dpp", "AudioLoudnessStandard", "1", "--seg", seg)
    master = wrap("dpp", "as11op1a", rate, coding, video, (1,) * 4, *dpp, picture=("--afd", 10))
    donor = wrap("dpp-fix", "op1a", rate, coding, fix, (1,) * 4, picture=("--afd", 10), fix=True)
    ranges = [(0, 1, 0), (10, 16, 3), (35, 36, 12)]
    plan, output, facts = mixed("dpp", master, donor, rate, 1, ranges, label="AS-11 UK DPP HD")
    assert facts["sound_tracks"] == 4 and facts["broadcast"]["pse"] == "passed", facts
    assert [(p["first_frame"], p["end_frame_exclusive"]) for p in facts["broadcast"]["parts"]] == [(0, 12), (14, 36)]
    assert "2 parts, PSE: passed" in ok(CLI, "describe", master).decode()
    preview = report("--dry-run", "apply", plan, WORK / "dpp-preview.mxf")
    assert all(any(word in line for line in preview["broadcast_warnings"])
               for word in ("PSE", "loudness", "filler")), preview
    corrupt(plan, output, "pse", lambda data: data.__setitem__(pse_offset(data), 2))

    def moved_part(data):
        keys = [k for k in klvs(data) if k.key == SEGMENT]
        segment_uid = data[property_offset(data, keys[0], 0x3c0a):][:16]
        dm_segments = [k for k in klvs(data) if k.key.hex().endswith("01014100")]
        part = next(k for k in dm_segments if data[property_offset(data, k, 0x6101):][:16] == segment_uid)
        data[property_offset(data, part, 0x0202) + 7] -= 1
    corrupt(plan, output, "moved-part-boundary", moved_part)

    picture_only = WORK / "dpp-picture-only.mxf"
    p = run(CLI, "-i", master, "-patch", donor, "-at", 0, picture_only)
    assert p.returncode == 0 and b"Run PSE" in p.stderr, (p.stdout, p.stderr)
    assert pcm(picture_only) == pcm(master) and metadata(picture_only) == metadata(master)
    assert shown(picture_only) == shown(donor)
    sound_only = WORK / "dpp-sound-only.mxf"
    sound_args = ("-i", master, "-audio", WORK / "dpp-patch.wav", "-map-a", "1.1=1.1", "-at-sample", 7)
    preview = report(*sound_args, "--dry-run", sound_only)
    assert any("loudness" in warning for warning in preview["broadcast_warnings"])
    assert not any("PSE" in warning for warning in preview["broadcast_warnings"])
    p = run(CLI, *sound_args, sound_only)
    assert p.returncode == 0 and b"Measure the repaired programme mix" in p.stderr, (p.stdout, p.stderr)
    assert shown(sound_only) == shown(master) and metadata(sound_only) == metadata(master)
    before = pcm(master)
    words = wave_data(WORK / "dpp-patch.wav")
    assert pcm(sound_only) == [before[0][:21] + words + before[0][21 + len(words):], *before[1:]]

    # Relabel only the synthetic picture so the same PCM edit takes the opaque AVC route.
    opaque = bytearray(master.read_bytes())
    descriptor = next(k for k in klvs(opaque) if k.key[8:14] == bytes.fromhex("0d0101010101") and k.key[14] in (0x28, 0x29, 0x51))
    coding_at = property_offset(opaque, descriptor, 0x3201)
    opaque[coding_at + 14] = 0x30
    opaque_master, opaque_output = WORK / "dpp-opaque.mxf", WORK / "dpp-opaque-sound.mxf"
    opaque_master.write_bytes(opaque)
    result = report("-i", opaque_master, *sound_args[2:], opaque_output)
    assert result["verification"] == "retained-bytes" and result["broadcast"]["pse"] == "passed", result
    assert any("loudness" in warning for warning in result["broadcast_warnings"]), result
    assert not any("PSE" in warning for warning in result["broadcast_warnings"]), result
    expected = bytearray(sound_only.read_bytes())
    expected[coding_at + 14] = 0x30
    assert opaque_output.read_bytes() == expected
    print("PASS opaque AVC sound repair preserves the PSE declaration and other retained bytes", flush=True)

    delivery_controls(master, donor, picture_only, WORK / "dpp-patch.wav")

    plain = wrap("dpp-plain", "op1a", rate, coding, fix, (), fix=True)
    refused("active format descriptor (AFD)", "check-donor", master, plain)
    xml = WORK / "shim.xml"
    xml.write_text(XML)
    mca = WORK / "mca.txt"
    mca.write_text("0\nchL, chan=0\nchR, chan=1\nsgST\n")
    for spec in ("x2", "x6"):
        master = wrap(spec, "as11op1a", rate, coding, video, (2,), "--spec-id", f"as11-{spec}",
                      "--part", 12, "--track-map", "0-1", "--track-mca-labels", "as11", mca, "--xml-scheme-id", "as11", "--embed-xml", xml)
        # Embedded XML and MCA descriptors must survive the variable sample replacements.
        info = ok(BMX / "mxf2raw", "--info", "--as11", "--mca-detail", master)
        assert b"chL" in info and b"chR" in info, info
        assert XML.encode() in master.read_bytes()
        _, made, _ = mixed(spec, master, plain, rate, 2, ranges, label=f"AS-11 {spec.upper()}")
        assert XML.encode() in made.read_bytes()

    xml = WORK / "generic.xml"
    xml.write_text(XML.replace("Broadcast fixture", "x" * 70_000))
    generic = wrap("generic", "op1a", rate, coding, video, (), "--embed-xml", xml)
    assert "generic stream partition" in ok(CLI, "describe", generic).decode()
    refused("generic stream partition", "plan", generic, plain, 0, 1, 0)
    for height, fps, tracks in ((1080, "25", 8), (720, "50", 16)):
        name = f"hdf-avci-{height}"
        coding = f"--avci100_{height}{'i' if height == 1080 else 'p'}"
        src, dst = (video, fix) if height == 1080 else [avci(f"{name}-{v}", fps, height, v) for v in (False, True)]
        master = wrap(name, "op1a", fps, coding, src, (1,) * tracks, "--ard-zdf-hdf")
        donor = wrap(f"{name}-fix", "op1a", fps, coding, dst, (1,) * tracks, "--ard-zdf-hdf", fix=True)
        _, _, facts = mixed(name, master, donor, fps, 1, ranges)
        assert facts["sound_tracks"] == tracks, facts


def mpeg_profiles():
    xml = WORK / "broadcast.xml"
    xml.write_text(XML)
    for name, profile, kind, args, label in (
        ("x8-2997", "1080i2997", "as11op1a", ("--spec-id", "as11-x8", "--embed-xml", xml), "AS-11 X8"),
        ("x8-5994", "720p5994", "as11op1a", ("--spec-id", "as11-x8"), "AS-11 X8"),
        ("rdd9", "1080i25", "rdd9", (), None),
        ("hdf-mpeg", "1080i25", "op1a", ("--ard-zdf-hdf",), None),
        ("as10", "1080i25", "as10", ("--shim-name", "HIGH_HD_2014", "--loose-checks"), None),
    ):
        rate, coding = XDCAM[profile][1], XDCAM[profile][5]
        timecode = "10:00:00;00" if "/" in rate else "10:00:00:00"
        streams = []
        for fix in (False, True):
            raw = WORK / f"{name}-{fix}.m2v"
            source, encode = mpeg(profile, FRAMES, fix, group=12)
            ok("ffmpeg", "-nostdin", "-v", "error", *source, *encode, "-f", "mpeg2video", raw, timeout=90)
            streams.append(raw)
        anc = "/" in rate
        extra = ("--part", 12)
        master = wrap(name, kind, rate, coding, streams[0], (1,) * (8 if name == "hdf-mpeg" else 4),
                      *extra, *args, ancillary=caption_packets(rate) if anc else (), timecode=timecode)
        donor = wrap(f"{name}-fix", kind, rate, coding, streams[1], (1,) * (8 if name == "hdf-mpeg" else 4),
                     *extra, *args, ancillary=caption_packets(rate, True) if anc else (), timecode=timecode, fix=True)
        inspected = report("inspect", master)
        cuts = inspected["cut_points"]
        assert len(cuts) >= 3 and cuts == report("inspect", donor)["cut_points"]
        assert "range_end_points" not in inspected
        end = cuts[-1]
        plan, output, facts = mixed(name, master, donor, rate, 1, [(0, end, 0), (end, FRAMES, end)],
                                    label=label, anc=anc)
        if kind == "as10":
            assert b"HIGH_HD_2014" in metadata(master)
        if not anc and kind != "rdd9":
            continue
        assert facts["drop_frame"] == anc and facts["partitions"] > 3
        assert picture_partition_counts(master)[0] < end, "picture edit must cross a partition"
        data = output.read_bytes()
        partitions = [k for k in klvs(data) if k.key.hex().startswith("060e2b34020501010d0102010103")]
        if kind == "rdd9":
            assert all(struct.unpack_from(">I", data, k.value + 4)[0] == 512 for k in partitions)
            assert len(data) != master.stat().st_size, "KAG test must rebuild the layout"
        assert any(struct.unpack_from(">Q", data, k.value + 52)[0] > 0 for k in partitions)
        corrupt(plan, output, f"{name}-index", lambda d: d.__setitem__(entry_place(d, 12) + 10, d[entry_place(d, 12) + 10] ^ 1))
        body = next(k.value + 52 for k in partitions if struct.unpack_from(">Q", data, k.value + 52)[0] > 0)
        corrupt(plan, output, f"{name}-body-offset", lambda d: d.__setitem__(body + 7, d[body + 7] ^ 1))

        def swap_caption(d):
            first, second = [k for k in klvs(d) if k.key[8:13] == ANC][:2]
            d[first.value:first.end], d[second.value:second.end] = d[second.value:second.end], d[first.value:first.end]
        if anc:
            corrupt(plan, output, f"{name}-swapped-caption", swap_caption)


def real(samples):
    for suffix in ("1080i50", "1080i5994"):
        master = samples / f"as-11-ukdpp-avc-intra-100mbps-{suffix}.mxf"
        output, plan = WORK / f"real-{suffix}.mxf", WORK / f"real-{suffix}.json"
        facts = report("inspect", master)["mxf"]["broadcast"]
        assert facts["pse"] == "not tested" and facts["parts"], facts
        donor = WORK / f"real-{suffix}-donor.mxf"
        shutil.copyfile(master, donor)
        plan.write_bytes(ok(CLI, "plan", master, donor, 0, 10, 20))
        checksum(output, report("apply", plan, output))
        md5 = checksum(output, report("verify", plan, output))
        expected = shown(master)
        expected[:10] = expected[20:30]
        assert shown(output) == expected
        assert pcm(output) == pcm(master)
        assert metadata(master) == metadata(output)
        print(f"PASS local DPP picture repair {suffix}, MD5 {md5}", flush=True)

    # This XDCAM sample has open GOPs. Verify a PCM splice while preserving all pictures.
    master = samples / "xdcamhd-50mbps-1080i50.mxf"
    output = WORK / "real-xdcam-audio.mxf"
    before = pcm(master)
    fix = wave("real-xdcam-audio.wav", 1, "25", 1)
    md5 = checksum(output, report("-i", master, "-audio", fix, "-map-a", "1.1=1.1", "-at-sample", 500, output))
    expected = before.copy()
    words = wave_data(fix)
    expected[0] = before[0][:1500] + words + before[0][1500 + len(words):]
    assert pcm(output) == expected
    assert shown(output) == shown(master)
    metadata(output)
    print(f"PASS local XDCAM exact PCM repair and preserved picture, MD5 {md5}", flush=True)


if __name__ == "__main__":
    WORK.mkdir(parents=True, exist_ok=False)
    if GROUP == "real":
        real(Path(sys.argv[5]).resolve())
    else:
        {"avc": avc, "mpeg": mpeg_profiles}[GROUP]()
