# SPDX-License-Identifier: GPL-3.0-only
"""Damage H.264 or H.265 masters and fixes, and decode every output that Hot/Splice still accepts.

Most damage has to be refused. When it isn't, FFmpeg's decoder must show the damaged master's own pictures outside the
replaced range and the damaged fix's own pictures inside it. An accepted file that shows anything else is the worst bug
this feature can have, so nothing here trusts the product's report.
"""
import argparse
import collections
from concurrent.futures import ThreadPoolExecutor
import itertools
import random
import re
import struct
import subprocess
import sys
from pathlib import Path
from unittest import mock

from dnx_mov import boxes, call, child, video_chain
import h26x_splice
from h26x_splice import encode, sample_offsets, units

FIRST, END, FRAMES = 12, 24, 36
UNRESOLVED = ("WRONG", "CRASH", "REVIEW")  # these fail the run and keep their files


def pictures(path):
    """Decoded pictures in display order, and whether the decoder complained."""
    result = subprocess.run(["ffmpeg", "-nostdin", "-v", "info", "-threads", "1", "-i", path, "-map", "0:v:0", "-fps_mode", "passthrough",
                             "-pix_fmt", "yuv420p", "-f", "framemd5", "-"], capture_output=True, timeout=60)
    rows = [row.split(b",") for row in result.stdout.splitlines() if row and not row.startswith(b"#")]
    log = result.stderr.decode(errors="replace")
    # FFmpeg reports a hole that it painted over as information, not as an error.
    return [row[5].strip() for row in rows], bool(result.returncode or re.search(r"conceal|error|invalid|missing|damaged|corrupt|\[(h264|hevc) @", log, re.I))


def stored(path):
    rows = call("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:v:0", "-c", "copy", "-f", "framemd5", "-").splitlines()
    return [row.split(b",")[-1].strip() for row in rows if row and not row.startswith(b"#")]


def who_varies(master, fix, output, start, wrong):
    """FFmpeg can show one damaged picture differently on every run, without a word about it.

    "input" excuses a difference: the output stores exactly the right pictures, and the input alone is seen changing at every
    picture that differs. "output" doesn't. The pictures stored are right and only the output changes, and someone has to find
    out why. It leaves the part it couldn't decode as it found the memory, so a damaged first picture can look steady alone."""
    old, new = stored(master), stored(fix)
    if stored(output) != old[:FIRST] + new[start:start + END - FIRST] + old[END:]:
        return None
    seen = collections.defaultdict(set)
    for _ in range(300):
        for path in (master, fix, output):
            for index, picture in enumerate(pictures(path)[0]):
                seen[path, index].add(picture)
        if all(len(seen[(fix, start + i - FIRST) if FIRST <= i < END else (master, i)]) > 1 for i in wrong):
            return "input"
    return "output" if all(len(seen[output, i]) > 1 for i in wrong) else None


def check_blame():
    """A steady master and fix can't be blamed for an output that changes, even when it stores the right pictures."""
    turns = itertools.count()
    names = [str(i) for i in range(FRAMES)]

    def shows(unsteady):
        def picture(path):
            return [f"{name}-{next(turns)}" if path == unsteady and name == "15" else name for name in names], False
        return picture

    for unsteady, wanted in (("output", "output"), ("fix", "input"), (None, None)):
        with mock.patch.multiple(sys.modules[__name__], stored=lambda path: names, pictures=shows(unsteady)):
            found = who_varies("master", "fix", "output", FIRST, [15])
            assert found == wanted, (unsteady, found)


def damage(data, rng):
    """One plausible lie in a table or a coded header. Returns its name."""
    table = video_chain(data)[4]
    kinds = {kind for kind, *_ in boxes(data, *table[2:])}
    samples = sample_offsets(data)
    config = data.index(b"hvcC" if h26x_splice.HEVC else b"avcC")
    config_size, = struct.unpack_from(">I", data, config - 4)
    choice = rng.choice(["ctts", "ctts-swap", "stss", "stts", "sizes", "type", "reference", "slice", "slice", "slice", "header", "message", "elst",
                         "swap-samples", "sdtp"])
    if choice.startswith("ctts") and b"ctts" in kinds:
        at = child(data, table, b"ctts")[2]
        rows, = struct.unpack_from(">I", data, at + 4)
        i, j = rng.randrange(rows), rng.randrange(rows)
        if choice == "ctts":
            old, = struct.unpack_from(">I", data, at + 12 + 8 * i)
            struct.pack_into(">I", data, at + 12 + 8 * i, max(0, old + rng.choice([-1024, -512, 512, 1024, 1, 2 ** 31 - 1 - old])))
        else:
            a, b = data[at + 12 + 8 * i:at + 16 + 8 * i], data[at + 12 + 8 * j:at + 16 + 8 * j]
            data[at + 12 + 8 * i:at + 16 + 8 * i], data[at + 12 + 8 * j:at + 16 + 8 * j] = b, a
    elif choice == "stss" and b"stss" in kinds:
        at = child(data, table, b"stss")[2]
        rows, = struct.unpack_from(">I", data, at + 4)
        struct.pack_into(">I", data, at + 8 + 4 * rng.randrange(rows), rng.randrange(1, len(samples) + 1))
    elif choice == "stts":
        at = child(data, table, b"stts")[2]
        struct.pack_into(">I", data, at + 12, rng.choice([256, 511, 513, 1024]))
    elif choice == "sizes":
        at = child(data, table, b"stsz")[2]
        i = rng.randrange(len(samples) - 1)
        shift = rng.choice([-4, -1, 1, 4, 5])
        struct.pack_into(">II", data, at + 12 + 4 * i, samples[i][1] + shift, samples[i + 1][1] - shift)
    elif choice in ("type", "reference", "slice", "message"):
        found = [(kind, at, size) for kind, at, size in units(data, rng.choice(samples))]
        kind, at, size = rng.choice(found)
        if choice == "type":
            if h26x_splice.HEVC:
                data[at] = data[at] & 0x81 | rng.choice([0, 1, 6, 8, 9, 16, 19, 20, 21, 35, 36, 38, 39, 40]) << 1
            else:
                data[at] = data[at] & 0xE0 | rng.choice([1, 5, 6, 9, 10, 12, 14, 20])
        elif choice == "reference":
            data[at] ^= rng.choice([0x20, 0x40, 0x60] if not h26x_splice.HEVC else [2, 4, 16])
        else:
            data[at + 1 + rng.randrange(min(size - 1, 12 if h26x_splice.HEVC else 8))] ^= 1 << rng.randrange(8)
    elif choice == "header":
        data[config + 4 + rng.randrange(config_size - 8)] ^= 1 << rng.randrange(8)
    elif choice == "elst":
        at = data.find(b"elst")
        if at > 0:
            struct.pack_into(">I", data, at + 16, rng.choice([0, 512, 1024, 1536, 2048, 6144]))
    elif choice == "swap-samples":
        # Two stored pictures trade places in the tables.
        at = child(data, table, b"stsz")[2]
        i = rng.randrange(len(samples) - 1)
        (a, m), (b, n) = samples[i:i + 2]
        if a + m == b:
            data[a:b + n] = data[b:b + n] + data[a:a + m]
            struct.pack_into(">II", data, at + 12 + 4 * i, n, m)
    return choice


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--cases", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--codec", choices=("h264", "h265"), default="h264")
    args = parser.parse_args()
    h26x_splice.HEVC = args.codec == "h265"
    check_blame()
    args.work.mkdir(parents=True)
    binary = args.binary.resolve()
    seeds = []
    for suffix in (".mov", ".mp4"):
        for name, params in (("b", "bframes=3"), ("p", "bframes=0")):
            settings = f"keyint=12:min-keyint=12:scenecut=0:open-gop=0:{params}"
            master = encode(args.work / f"{name}-m{suffix}", FRAMES, params=settings, size="96x64")
            fix = encode(args.work / f"{name}-f{suffix}", FRAMES, fix=True, params=settings, size="96x64")
            seeds.append((suffix, master.read_bytes(), fix.read_bytes()))

    def run(number):
        rng = random.Random(args.seed * 1000003 + number)
        suffix, master, fix = rng.choice(seeds)
        side = rng.choice(["master", "fix", "both"])
        files, names = [], []
        for role, clean in (("master", master), ("fix", fix)):
            data = bytearray(clean)
            if side in (role, "both"):
                # The same damage to both headers can make the two agree with each other and lie together.
                source = random.Random(number) if side == "both" else rng
                names += [damage(data, source) for _ in range(source.choice([1, 1, 2]))]
            path = args.work / f"{number}-{role}{suffix}"
            path.write_bytes(data)
            files.append(path)
        output = args.work / f"{number}-out{suffix}"
        start = rng.choice([0, FIRST, FIRST])
        plan = subprocess.run([binary, "plan", *files, str(FIRST), str(END), str(start)], capture_output=True, timeout=60)
        outcome = "refused"
        if plan.returncode not in (0, 1):
            outcome = f"CRASH plan {plan.returncode} {plan.stderr[-300:]!r}"
        elif not plan.returncode:
            recipe = args.work / f"{number}.json"
            recipe.write_bytes(plan.stdout)
            made = subprocess.run([binary, "apply", recipe, output], capture_output=True, timeout=60)
            recipe.unlink()
            if made.returncode:
                # A plan that can't be carried out is safe, but it should have been refused earlier.
                outcome = "refused late" if made.returncode == 1 else f"CRASH apply {made.returncode} {made.stderr[-300:]!r}"
                if outcome == "refused late":
                    outcome += ": " + made.stderr.decode()[:160].replace("\n", " ")
            else:
                (old, bad_old), (new, bad_new), (result, bad) = map(pictures, (*files, output))
                expected = old[:FIRST] + new[start:start + END - FIRST] + old[END:]
                if result == expected:
                    outcome = "right" + (" (damaged pictures kept)" if bad else "")
                else:
                    varies = "input" if bad_old or bad_new else len(result) == len(expected) and who_varies(
                        *files, output, start, [i for i, pair in enumerate(zip(result, expected)) if pair[0] != pair[1]])
                    outcome = ("input doesn't decode cleanly" if varies == "input" else
                               f"{'REVIEW only the output varies,' if varies else 'WRONG'} {side} {names} from {start}")
        keep = outcome.startswith(UNRESOLVED)
        for path in (*files, output):
            if not keep:
                path.unlink(missing_ok=True)
        return outcome + (f" case {number}" if keep else ""), tuple(sorted(set(names)))

    with ThreadPoolExecutor(args.jobs) as pool:
        results = list(pool.map(run, range(args.cases)))
    totals = collections.Counter(outcome for outcome, _ in results)
    for outcome, count in totals.most_common():
        print(count, outcome)
    doubtful = collections.Counter(name for outcome, names in results if outcome.startswith("input doesn't") for name in names)
    print("accepted inputs that don't decode cleanly, by damage:", dict(doubtful))
    failed = [outcome for outcome in totals if outcome.startswith(UNRESOLVED)]
    assert totals["right"] > args.cases // 50, "too few accepted cases to prove anything"
    return bool(failed)


if __name__ == "__main__":
    raise SystemExit(main())
