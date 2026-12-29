# SPDX-License-Identifier: GPL-3.0-only
"""Five alternating warm-input streaming-copy and verified patch trials (macOS)."""
import ctypes
import errno
import fcntl
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import time

BLOCK = 1024 * 1024
AT_FDCWD = -2
RENAME_EXCL = 4


def baseline(source, destination, full_sync=False):
    start = time.monotonic()
    fd, temp = tempfile.mkstemp(prefix=".stream-copy-", dir=destination.parent)
    try:
        with open(source, "rb", buffering=0) as src, os.fdopen(fd, "wb", buffering=0) as out:
            count = 0
            while block := src.read(BLOCK):
                pending = memoryview(block)
                while pending:
                    n = out.write(pending)
                    if not n:
                        raise OSError("short baseline write")
                    pending = pending[n:]
                count += len(block)
            copied = time.monotonic()
            if full_sync:
                try:
                    fcntl.fcntl(out.fileno(), fcntl.F_FULLFSYNC)
                except OSError as error:
                    if error.errno not in (errno.ENOTSUP, errno.EOPNOTSUPP, errno.ENOTTY,
                                           errno.EINVAL, errno.ENOSYS):
                        raise
                    os.fsync(out.fileno())
            else:
                os.fsync(out.fileno())
            libc = ctypes.CDLL(None, use_errno=True)
            result = libc.renameatx_np(AT_FDCWD, os.fsencode(temp), AT_FDCWD,
                                       os.fsencode(destination), RENAME_EXCL)
            if result:
                err = ctypes.get_errno()
                raise OSError(err, os.strerror(err))
            directory = os.open(destination.parent, os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(directory)
            finally:
                os.close(directory)
        finish = time.monotonic()
        flush = f" flush_publish_s={finish-copied:.9f}" if full_sync else ""
        print(f"copy_s={copied-start:.9f} total_s={finish-start:.9f} "
              f"read_bytes={count} output_bytes={count}{flush}")
    finally:
        Path(temp).unlink(missing_ok=True)


def warm(*paths):
    for path in paths:
        with open(path, "rb", buffering=0) as stream:
            while stream.read(BLOCK):
                pass


def benchmark(binary, evidence, compare_modes=False):
    master, donor = evidence / "long.mov", evidence / "donor.mov"
    plan = evidence / "benchmark.json"
    with plan.open("xb") as stream:
        subprocess.run([binary, "plan", master, donor, "7200", "7224", "0"],
                       stdout=stream, check=True)
    kinds = ("baseline", "seam-decode", "full-decode") if compare_modes else ("baseline", "patch")
    rates = {kind: [] for kind in kinds}
    copy_rates = {kind: [] for kind in kinds[1:]}
    rss = {kind: [] for kind in kinds[1:]}
    for trial in range(1, 6):
        start = (trial - 1) % len(kinds)
        order = kinds[start:] + kinds[:start]
        for kind in order:
            result = evidence / f"benchmark-{kind}-{trial}.mov"
            warm(master, donor)
            if kind != "baseline":
                options = ["--full-decode"] if kind == "full-decode" else []
                args = [binary, "apply", *options, plan, result]
            else:
                mode = "--baseline-full-sync" if compare_modes else "--baseline"
                args = [sys.executable, __file__, mode, master, result]
            receipt = subprocess.run(["/usr/bin/time", "-l", *args], capture_output=True,
                                     text=True, timeout=300)
            log = receipt.stdout + receipt.stderr
            (evidence / f"benchmark-{kind}-{trial}.log").write_text(log)
            print(f"{kind} {trial}\n{log}", flush=True)
            receipt.check_returncode()
            phase = next(line for line in log.splitlines() if "copy_s=" in line)
            fields = dict(pair.split("=", 1) for pair in phase.split())
            rates[kind].append(int(fields["output_bytes"]) / float(fields["total_s"]))
            if kind != "baseline":
                if compare_modes:
                    assert fields["verification"] == kind, fields
                    assert int(fields["decoded_frames"]) == (26 if kind == "seam-decode" else 14400), fields
                copy_rates[kind].append(int(fields["output_bytes"]) / float(fields["copy_s"]))
                rss[kind].append(int(next(line.split()[0] for line in log.splitlines()
                                          if "maximum resident set size" in line)))
            result.unlink()
    for key, values in rates.items():
        print(f"{key} median MiB/s={median(values) / 2**20:.3f}")
    if not compare_modes:
        print(f"copy_phase median MiB/s={median(copy_rates['patch'])/2**20:.3f}")
        print(f"verified throughput ratio={median(rates['patch'])/median(rates['baseline']):.4%}")
        print(f"copy phase throughput ratio={median(copy_rates['patch'])/median(rates['baseline']):.4%}")
        print(f"maximum patch RSS MiB={max(rss['patch'])/2**20:.3f}")
        return
    for kind in kinds[1:]:
        print(f"{kind} verified throughput ratio={median(rates[kind])/median(rates['baseline']):.4%}")
        print(f"{kind} copy phase throughput ratio={median(copy_rates[kind])/median(rates['baseline']):.4%}")
        print(f"maximum {kind} RSS MiB={max(rss[kind])/2**20:.3f}")


if sys.argv[1] in ("--baseline", "--baseline-full-sync"):
    baseline(Path(sys.argv[2]), Path(sys.argv[3]), full_sync=sys.argv[1] == "--baseline-full-sync")
else:
    options = sys.argv[3:]
    assert not options or options == ["--compare-modes"]
    benchmark(str(Path(sys.argv[1]).resolve()), Path(sys.argv[2]).resolve(), compare_modes=bool(options))
