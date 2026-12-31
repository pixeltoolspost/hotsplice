# SPDX-License-Identifier: GPL-3.0-only
"""Exercise QuickTime flags through the reader, picture/audio writers and verifier."""
import json
from pathlib import Path
import subprocess
import sys

from qc_mov import atoms


def track_flags(data):
    moov = next((a, b) for kind, a, b in atoms(data, 0, len(data)) if kind == "moov")
    result = {}
    for kind, start, end in atoms(data, *moov):
        if kind != "trak":
            continue
        mdia = next((a, b) for name, a, b in atoms(data, start, end) if name == "mdia")
        handler = next(a for name, a, _ in atoms(data, *mdia) if name == "hdlr")
        flag_byte = next(a + 3 for name, a, _ in atoms(data, start, end) if name == "tkhd")
        result[bytes(data[handler+8:handler+12])] = flag_byte
    return result


def check(binary, master, donor, work):
    work.mkdir()

    def cli(*args, status=0):
        command = [binary, "--json", *map(str, args)]
        print(*command, flush=True)
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        reply = json.loads(result.stdout)
        assert result.returncode == reply["status"] == status, (command, result.stdout, result.stderr)
        return reply

    original = master.read_bytes()
    offsets = track_flags(original)
    assert {b"vide", b"soun"} <= offsets.keys()

    def fixture(name, add=0, remove=0, track_kinds=(b"vide", b"soun")):
        data = bytearray(original)
        for kind in track_kinds:
            offset = offsets[kind]
            data[offset] = (data[offset] | add) & ~remove
        path = work / f"{name}.mov"
        path.write_bytes(data)
        return path

    def same_flags(path, source):
        def values(movie):
            data = movie.read_bytes()
            return {kind: data[at-3:at+1] for kind, at in track_flags(data).items()}
        assert values(path) == values(source)

    disabled = fixture("disabled", remove=1)
    cli("inspect", disabled)
    disabled_out = work / "disabled-out.mov"
    cli("-i", disabled, "-patch", donor, "--in", 0, "--duration", 1, disabled_out)
    same_flags(disabled_out, disabled)

    for kind in (b"soun", b"vide"):
        invalid = fixture(f"reserved-{kind.decode()}", add=0x10, track_kinds=(kind,))
        assert "unsupported track header" in cli("inspect", invalid, status=3)["message"]
        absent = work / "refused.mov"
        failure = cli("-i", invalid, "-patch", donor, "--in", 0, "--duration", 1, absent, status=3)
        assert "unsupported track header" in failure["message"]
        assert not absent.exists() and not list(work.glob(".media-patch-*"))

    flagged = fixture("preview-and-poster", add=0x0c)
    cli("inspect", flagged)
    picture = work / "picture.mov"
    cli("-i", flagged, "-patch", donor, "--in", 0, "--duration", 2, "--full-decode", picture)
    same_flags(picture, flagged)
    plan = work / "picture-plan.json"
    planned = subprocess.run([binary, "plan", flagged, donor, "0", "2", "0"],
                             capture_output=True, check=True, timeout=120)
    plan.write_bytes(planned.stdout)
    cli("verify", "--full-decode", plan, picture)
    tampered = work / "picture-flag-tampered.mov"
    altered = bytearray(picture.read_bytes())
    altered[track_flags(altered)[b"vide"]] ^= 4
    tampered.write_bytes(altered)
    assert "metadata differs in tkhd" in cli("verify", plan, tampered, status=5)["message"]
    audio = work / "sound.mov"
    cli("-i", flagged, "-audio", donor, "-at-sample", 24, "-samples", 153, audio)
    same_flags(audio, flagged)
    print("PASS disabled behavior, reserved flag refusal, preview/poster preservation and verifier control")


if __name__ == "__main__":
    check(*map(Path, sys.argv[1:]))
