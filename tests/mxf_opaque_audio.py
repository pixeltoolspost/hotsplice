# SPDX-License-Identifier: GPL-3.0-only
"""Sound-only AVC MXF checks: BUILD NEW_WORK_DIRECTORY generated|real BMX_BIN [LOCAL_SAMPLES]."""
from pathlib import Path
import struct
import sys

from mxf_broadcast import ANC, caption_packets, checksum, picture_partition_counts, report
from mxf_coded import entry_place, index_entries
from mxf_reader import klvs, property_offset
from mxf_wide import BMX, CHECKS, CLI, GROUP, WORK, ok, refused, run, sound_values, wave, wave_data

FRAMES = 36
NOTE = "Picture copied unchanged, not checked."
PARTITION = bytes.fromhex("0d01020101")
PICTURE = bytes.fromhex("0d01030115")
FILL = bytes.fromhex("03010210010000")


def fixture(label, rate, size, *, interlaced=False):
    raw, master = WORK / f"{label}.h264", WORK / f"{label}.mxf"
    ok("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=s={size}:r={rate}",
       "-frames:v", FRAMES, "-threads:v", 2, "-c:v", "libx264", "-preset", "ultrafast", "-pix_fmt", "yuv422p",
       "-x264-params", "keyint=12:min-keyint=12:scenecut=0:bframes=2:open-gop=0" + (":tff=1" if interlaced else ""),
       "-f", "h264", raw)
    anc = caption_packets(rate) if interlaced else ()
    audio = wave(f"{label}-master.wav", 3, rate, FRAMES)
    ok(BMX / "raw2bmx", "-t", "as11op1a", "--spec-id", f"as11-{label}", "-f", rate,
       "-y", "10:00:00;00" if interlaced else "10:00:00:00", "--part", 12, "--dur", FRAMES,
       "--head-fill", 512, "--track-map", "0-1;2", "-o", master, "--avc_high_422", raw, "--wave", audio, *anc)
    return master


def expected_audio(data, track, channels, channel, first, patch):
    wanted = bytearray(data)
    width = 3 * channels
    offset = 0
    copied = 0
    for start, end in sound_values(data)[track]:
        items = (end - start) // width
        for sample in range(max(first, offset), min(first + len(patch) // 3, offset + items)):
            out = start + ((sample - offset) * channels + channel) * 3
            source = (sample - first) * 3
            wanted[out:out + 3] = patch[source:source + 3]
            copied += 3
        offset += items
    assert copied == len(patch)
    return wanted


def repair(master, donor, output, channels, first, *, audio_at=None):
    count, donor_first = 18, 7
    data = master.read_bytes()
    wanted = expected_audio(data, 0, channels, channels - 1, first,
                            wave_data(donor)[donor_first * 3:(donor_first + count) * 3])
    assert wanted != data
    args = ("-i", master, "-audio", donor, "-map-a", f"1.{channels}=1.1", "-from-sample", donor_first,
            "-samples", count, *(audio_at or ("-at-sample", first)))
    preview = report(*args, "--dry-run", output)
    assert preview["picture_note"] == NOTE and preview["verification"] == "retained-bytes", preview
    assert "output_md5" not in preview and not output.exists(), preview
    assert NOTE.encode() in ok(CLI, *args, "--dry-run", output)
    receipt = report(*args, output)
    assert receipt["picture_note"] == NOTE and receipt["decoded_frames"] == 0 and receipt["mxf_retained_bytes_verified"], receipt
    assert receipt["edits"][0]["first_sample"] == first, receipt
    assert master.read_bytes() == data and output.read_bytes() == wanted
    ok(BMX / "mxf2raw", "--check-complete", "--check-end", output)
    print(f"PASS {master.name} whole-file comparison, exact PCM and independent reopen, MD5 {checksum(output, receipt)}", flush=True)
    return receipt


def add_batch_item(data, item, tag, entry):
    """Extend a local-set batch into the reserved header fill, keeping all partition offsets."""
    at = property_offset(data, item, tag)
    count, stride = struct.unpack_from(">II", data, at)
    assert len(entry) == stride
    fill = next(k for k in klvs(data) if k.start > item.start and k.key[8:15] == FILL and k.end - k.value > 32)
    for klv, extra in ((item, stride), (fill, -stride)):
        assert klv.value - klv.start == 20  # raw2bmx's four-byte BER lengths
        data[klv.start + 17:klv.value] = (klv.end - klv.value + extra).to_bytes(3, "big")
    struct.pack_into(">I", data, at, count + 1)
    struct.pack_into(">H", data, at - 2, 8 + (count + 1) * stride)
    del data[fill.value:fill.value + stride]
    pos = at + 8 + count * stride
    data[pos:pos] = entry


def controls(master, output, donor, first):
    data = master.read_bytes()
    items = list(klvs(data))
    refused_output = WORK / "refused.mxf"
    args = ("-audio", donor, "-map-a", "1.2=1.1", "-at-sample", first, "-samples", 18)
    refused("AVC-Intra", "plan", master, master, 0, 1, 0)
    refused("AVC-Intra", "-i", master, "-patch", master, "-at", 0, refused_output, output=refused_output)
    refused("Full decode is unavailable", "-i", master, *args, "--full-decode", refused_output, output=refused_output)
    refused("unsupported operation flags", "-i", master, *args, "--pse-not-tested", refused_output, output=refused_output)

    footer = next(k for k in items if k.key[8:14] == PARTITION + b"\x04")
    body = next(k for k in items if k.key[8:14] == PARTITION + b"\x03")
    preface = next(k for k in items if k.key[14:] == b"\x2f\0" and k.key[8:14] == bytes.fromhex("0d0101010101"))
    picture_sequence = next(k for k in items if k.key[14:] == b"\x0f\0" and k.key[8:14] == bytes.fromhex("0d0101010101")
                            and data.startswith(b"\x02\x01", property_offset(data, k, 0x0201) + 11))
    component = property_offset(data, picture_sequence, 0x1001) + 8
    for name, reason, mutate in (
        ("truncated", "Incomplete MXF", lambda d: d.__delitem__(slice(footer.start, None))),
        ("incomplete-body", "requires complete partitions", lambda d: d.__setitem__(body.start + 14, 2)),
        ("bad-index", "index offset disagrees", lambda d: d.__setitem__(entry_place(d, 1) + 10, d[entry_place(d, 1) + 10] ^ 1)),
        ("encrypted", "is encrypted", lambda d: add_batch_item(d, preface, 0x3b0b, bytes.fromhex("060e2b34040101070d01040102010100"))),
        ("multi-clip", "programme joins several clips", lambda d: add_batch_item(d, picture_sequence, 0x1001, d[component:component + 16])),
    ):
        mutant = WORK / f"{name}.mxf"
        changed = bytearray(data)
        mutate(changed)
        mutant.write_bytes(changed)
        refused(reason, "-i", mutant, *args, refused_output, output=refused_output)
        print(f"PASS input refused {name}", flush=True)

    # Synthetic ST 337 Dolby E carrier near an edit-unit boundary, in a stereo PCM track.
    carrier = WORK / "dolby-e-preamble.mxf"
    marked = bytearray(data)
    spans = sound_values(data)[0]
    a, b = spans[0][1] - 6, spans[1][0]
    for offset, words in ((a, (0x96f872, 0xa54e1f)), (b, (0x5c00, 3648 * 24))):
        marked[offset:offset + 6] = b"".join(word.to_bytes(3, "little") for word in words)
    carrier.write_bytes(marked)
    refused("Master Dolby E", "-i", carrier, *args, refused_output, output=refused_output)
    print("PASS Dolby E repair refused, picture edits and decoded verification refused", flush=True)

    # The independent verifier should accept the valid output and reject each retained-byte alteration.
    check = (CHECKS, "opaque-audio", master, donor)
    selection = (first, first + 18, 1)
    ok(*check, output, *selection)
    made = output.read_bytes()
    for name, at in (("picture", next(k.value for k in items if k.key[8:13] == PICTURE)),
                     ("anc", next(k.value for k in items if k.key[8:13] == ANC)),
                     ("index-order", entry_place(data, 1)), ("untouched-channel", spans[0][0])):
        mutant = WORK / f"output-{name}.mxf"
        changed = bytearray(made)
        changed[at] ^= 1
        mutant.write_bytes(changed)
        verdict = run(*check, mutant, *selection)
        assert verdict.returncode == 1 and b"from the master" in verdict.stdout, (name, verdict.stdout, verdict.stderr)
        print(f"PASS independent checker refused changed {name}", flush=True)


def generated(donor):
    for label, rate, size in (("x1", "25", "3840x2160"), ("x3", "50", "1920x1080"),
                              ("x4", "24000/1001", "1920x1080"), ("x9", "30000/1001", "1920x1080")):
        master = fixture(label, rate, size, interlaced=label == "x9")
        data = master.read_bytes()
        assert any(temporal for temporal, *_ in index_entries(data)), "fixture must reorder pictures"
        counts = picture_partition_counts(master)
        assert len(counts) > 1
        output = WORK / f"{label}-repaired.mxf"
        samples = sound_values(data)[0]
        if label == "x3":
            repair(master, donor, output, 2, 2 * 960, audio_at=("-at", "10:00:00:02"))
            plain = WORK / "plain-audio.mxf"
            result = run(CLI, "-i", master, "-audio", donor, "-map-a", "1.2=1.1", "-at", "10:00:00:02",
                         "-from-sample", 7, "-samples", 18, plain)
            assert result.returncode == 0 and NOTE.encode() in result.stdout + result.stderr, result
            assert plain.read_bytes() == output.read_bytes()
        elif label == "x4":
            repair(master, donor, output, 2, sum((b - a) // 6 for a, b in samples) - 18)
        else:
            first = sum((b - a) // 6 for a, b in samples[:counts[0]]) - 5
            repair(master, donor, output, 2, first)
            if label == "x9":
                controls(master, output, donor, first)


def real(donor, samples):
    master = samples / "XAVC_001_4096P25@250MBPS.MXF"
    output = WORK / "xavc-repaired.mxf"
    first = 1915  # Cross the first edit-unit boundary.
    receipt = repair(master, donor, output, 1, first)
    assert any("captions" in warning for warning in receipt["broadcast_warnings"]), receipt
    extract = lambda path: ok("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:a:0", "-c:a", "copy", "-f", "s24le", "-")
    data = extract(master)
    assert extract(output) == data[:3 * first] + wave_data(donor)[21:75] + data[3 * (first + 18):]
    print("PASS FFmpeg independently extracted the expected Sony XAVC PCM samples", flush=True)


if __name__ == "__main__":
    WORK.mkdir(parents=True, exist_ok=False)
    donor = wave("mono-fix.wav", 1, "25", 1, seed=87)
    if GROUP == "generated":
        generated(donor)
    elif GROUP == "real":
        real(donor, Path(sys.argv[5]).resolve())
    else:
        raise ValueError(GROUP)
