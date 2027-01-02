# SPDX-License-Identifier: GPL-3.0-only
"""The optional picture check with FFmpeg or Apple's decoder. Any doubt has to fail the job and leave no new movie.

picture_check.py BUILD DEPENDENCIES WORK FIXTURES
"""
import json
import os
import io
from pathlib import Path
import shutil
import signal
import stat
import subprocess
import sys
import time
import zipfile

import h26x_splice as media

build, dependencies, work, fixtures = (Path(value).resolve() for value in sys.argv[1:5])
binary = build / "hotsplice"
work.mkdir(parents=True)
MAC, WINDOWS = sys.platform == "darwin", os.name == "nt"
DECODERS = ("ffmpeg", "apple") if MAC else ("ffmpeg",)
FFMPEG = shutil.which("ffmpeg")

# Stands in for FFmpeg. Run 1 asks for the version, 2 tries the fix, then 3 is the master, 4 the fix and 5 the new movie.
FAKE = f'''import os, subprocess, sys, time
count = {str(work / "count")!r}
run = int(open(count).read()) + 1
open(count, "w").write(str(run))
fault, wanted = os.environ.get("FAULT", ""), int(os.environ.get("FAULT_RUN", "5"))
if run == wanted and fault == "hang":
    open(count + ".pid", "w").write(str(os.getpid()))
    time.sleep(600)
if run == wanted and fault == "stall":  # finished, by the look of it, but it never stops
    if os.name == "nt":  # the launcher that started this script holds the pipe too
        import ctypes
        api = ctypes.WinDLL("kernel32", use_last_error=True)
        api.GetCurrentProcess.restype = api.OpenProcess.restype = ctypes.c_void_p
        launcher, own = ctypes.c_void_p(api.OpenProcess(0x40, False, os.getppid())), ctypes.c_void_p(api.GetCurrentProcess())
        for value in range(4, 4096, 4):
            copy = ctypes.c_void_p()
            if api.DuplicateHandle(launcher, ctypes.c_void_p(value), own, ctypes.byref(copy), 0, False, 2):
                if api.GetFileType(copy) == 3:
                    api.DuplicateHandle(launcher, ctypes.c_void_p(value), None, None, 0, False, 1)
                api.CloseHandle(copy)
    os.close(1), os.close(2)
    open(count + ".pid", "w").write(str(os.getpid()))
    time.sleep(600)
if run == wanted and fault == "late":
    os.close(1), os.close(2)
    time.sleep(0.5)
    os.kill(os.getppid(), 2)
    os._exit(3)
result = subprocess.run([{FFMPEG!r}, *sys.argv[1:]], stdin=sys.stdin, capture_output=True, text=True)
rows = result.stdout.splitlines()
if run == wanted and fault:
    last = rows[-1]
    if fault == "picture": rows[-1] = last[:-1] + ("0" if last[-1] != "0" else "1")
    if fault == "swap": rows[-1], rows[-2] = rows[-2].split(",")[0] + "," + ",".join(last.split(",")[1:4] + rows[-2].split(",")[4:]), rows[-1]
    if fault == "missing": rows.pop()
    if fault == "extra": rows.append(last)
    if fault == "empty": rows = []
    if fault == "time": rows[-1] = ",".join(last.split(",")[:2] + ["   9999"] + last.split(",")[3:])
    if fault == "warning": rows.insert(4, "[h264 @ 0x1] error while decoding MB 3 4")
    if fault == "garbage": rows[-1] = "0, 1, 2"
sys.stdout.reconfigure(newline="\\n")
print("\\n".join(rows), flush=True)
if run == wanted and fault in ("flood", "chatter"):  # more pictures, or only words, for as long as anyone listens
    open(count + ".pid", "w").write(str(os.getpid()))
    while True:
        print("\\n".join([last] * 100) if fault == "flood" else "# still waiting", flush=True)
        time.sleep(0.01)
sys.stderr.write(result.stderr)
sys.exit(3 if run == wanted and fault == "status" else result.returncode)
'''


def program(path, code):
    """A program that runs this Python code. Windows starts only real programs, so it gets pip's script launcher."""
    if WINDOWS:
        from pip._vendor import distlib
        held = io.BytesIO()
        with zipfile.ZipFile(held, "w") as archive:
            archive.writestr("__main__.py", code)
        path = path.with_suffix(".exe")
        path.write_bytes(Path(distlib.__file__).with_name("t64.exe").read_bytes() + f'#!"{sys.executable}"\r\n'.encode() + held.getvalue())
    else:
        path.write_text(f"#!{sys.executable}\n{code}")
        path.chmod(path.stat().st_mode | stat.S_IXUSR)
    return path


# Ctrl+C reaches every program in a Windows console, so the cancelled job gets a console of its own.
CANCEL = '''import ctypes, pathlib, subprocess, sys, time
ctypes.windll.kernel32.SetConsoleCtrlHandler(None, False)  # a program started over SSH can inherit Ctrl+C switched off
job = subprocess.Popen(sys.argv[2:], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
while not pathlib.Path(sys.argv[1]).exists() or not pathlib.Path(sys.argv[1]).read_text():
    if job.poll() is not None: sys.exit(99)
    time.sleep(0.05)
ctypes.windll.kernel32.SetConsoleCtrlHandler(None, True)
ctypes.windll.kernel32.GenerateConsoleCtrlEvent(0, 0)
sys.exit(job.wait(20))
'''


def is_running(process):
    if WINDOWS:
        listed = subprocess.run(["tasklist", "/NH", "/FI", f"PID eq {process}"], capture_output=True, text=True, check=True).stdout
        return str(process) in listed.split()
    try:
        os.kill(process, 0)
    except ProcessLookupError:
        return False
    return True


def hotsplice(*args, code=0, env=None):
    result = subprocess.run([binary, "--json", *map(str, args)], capture_output=True, text=True, timeout=120,
                            env=os.environ | (env or {}))
    assert result.returncode == code, (args, result.returncode, result.stdout, result.stderr)
    return json.loads(result.stdout)


def clean(folder, *names):
    left = sorted(path.name for path in folder.iterdir())
    assert left == sorted(names), left


def refuse(reason, *args, folder, code, env=None):
    before = sorted(path.name for path in folder.iterdir())
    reply = hotsplice(*args, code=code, env=env)
    assert reason in reply["message"] and not (reply["result"] or {}).get("picture_check"), reply
    clean(folder, *before)
    return reply


def pair(codec, kind, **options):
    media.HEVC = codec == "h265"
    folder = work / f"{codec}-{kind}"
    folder.mkdir()
    return (folder, media.encode(folder / f"m.{kind}", 72, sound="pcm_s24le" if kind == "mov" else None, **options),
            media.encode(folder / f"f.{kind}", 24, fix=True, **options))


def every_command(codec, kind):
    folder, master, fix = pair(codec, kind)
    out = work / f"{codec}-{kind}-out"
    out.mkdir()
    splice = ("-i", master, "-patch", fix, "-at", "24")
    plan = work / f"{codec}-{kind}.json"
    plan.write_text(hotsplice("plan", master, fix, 24, 48, 0)["plan_text"])
    recipe = work / f"{codec}-{kind}-many.json"
    recipe.write_text(json.dumps([{"kind": "picture", "donor": str(fix), "first": first, "end": first + 12, "donor_first": 0}
                                  for first in (12, 48)]))
    for decoder in DECODERS:
        jobs = work / f"{codec}-{kind}-{decoder}-jobs.json"
        jobs.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": at, "output": str(out / f"{decoder}-{at}.{kind}")}
                                    for at in ("0", "48")]))
        check = ("--picture-check", decoder)
        for name, args in {"splice": (*splice, *check, out / f"{decoder}-one.{kind}"),
                           "apply": ("apply", *check, plan, out / f"{decoder}-plan.{kind}"),
                           "splice-many": ("splice-many", *check, master, recipe, out / f"{decoder}-many.{kind}"),
                           "verify": ("verify", *check, plan, out / f"{decoder}-plan.{kind}"),
                           "batch": ("batch", *check, jobs)}.items():
            result = hotsplice(*args)["result"]
            for receipt in result.get("jobs", [result]):
                found = receipt["picture_check"]
                assert found["status"] == "checked" and found["pictures"] == 72 and found["version"], (name, found)
                assert found["decoder"] == ("FFmpeg" if decoder == "ffmpeg" else "Apple's decoder"), found
                assert ("program" in found) == (decoder == "ffmpeg") and receipt["decoded_frames"] == 0, receipt
        preview = hotsplice("--dry-run", *splice, *check, out / f"no.{kind}")["result"]["picture_check"]
        assert preview["status"] == "requested" and "pictures" not in preview, preview
    for args in ((*splice, out / f"plain.{kind}"), ("verify", plan, out / f"ffmpeg-plan.{kind}")):
        found = hotsplice(*args)["result"]["picture_check"]
        assert found["status"] == "not_checked" and found["reason"] and "decoder" not in found, found
    shown = subprocess.run([binary, *map(str, splice), out / f"words.{kind}"], capture_output=True, text=True, check=True)
    assert "Picture check: not done. No decoder has looked at these pictures." in shown.stderr, shown
    print(f"PASS {codec} {kind}: splice, apply, splice-many, verify and batch with {' and '.join(DECODERS)}, and unchecked receipts")
    return folder, master, fix, plan, out / f"ffmpeg-plan.{kind}"


def lying_ffmpeg(master, fix, plan, finished):
    fake = program(work / "fake-ffmpeg", FAKE)
    folder = work / "faults"
    folder.mkdir()
    args = ("-i", master, "-patch", fix, "-at", "24", "--picture-check", fake, folder / f"new{master.suffix}")

    def fault(name, run):
        (work / "count").write_text("0")
        return {"FAULT": name, "FAULT_RUN": str(run)}

    assert hotsplice(*args, env=fault("", 0))["result"]["picture_check"]["status"] == "checked", "the stand-in passes unchanged"
    (folder / f"new{master.suffix}").unlink()
    for name in ("picture", "swap", "missing", "extra", "empty", "time", "warning", "garbage", "status"):
        for run in (3, 4, 5):
            if run == 4 and name == "time":
                continue  # A fix starts its own clock.
            refuse("The picture check failed.", *args, folder=folder, code=5, env=fault(name, run))
        # An existing movie fails the same way.
        refuse("The picture check failed.", "verify", "--picture-check", fake, plan, finished, folder=folder, code=5, env=fault(name, 5))
    for name in ("missing", "warning", "garbage", "status"):
        refuse("nothing was started", *args, folder=folder, code=2, env=fault(name, 2))
    refuse("nothing was started", *args, folder=folder, code=2, env=fault("empty", 1))
    jobs = work / "fault-jobs.json"
    jobs.write_text(json.dumps([{"master": str(master), "patch": str(fix), "at": at, "output": str(folder / f"job{at}{master.suffix}")}
                                for at in ("0", "48")]))
    reply = hotsplice("batch", "--picture-check", fake, jobs, code=5, env=fault("picture", 10))
    assert reply["result"]["completed"] == 1 and reply["result"]["failed_index"] == 1, reply
    clean(folder, f"job0{master.suffix}")
    (folder / f"job0{master.suffix}").unlink()

    # Ctrl+C in a terminal reaches the decoder too, and it may stop first. That is still a cancelled job.
    if not WINDOWS:  # There, the decoder has no console to be interrupted from.
        late = subprocess.run([binary, *map(str, args)], capture_output=True, text=True, timeout=60, env=os.environ | fault("late", 5))
        assert late.returncode == 130 and "failed" not in late.stderr, late
        clean(folder)
    # A decoder that closes its output and never stops can't hold the job forever.
    started = time.monotonic()
    refuse("The picture check failed.", *args, folder=folder, code=5, env=fault("stall", 5))
    assert time.monotonic() - started < 30 and not is_running(int((work / "count.pid").read_text())), "still running"
    refuse("nothing was started", *args, folder=folder, code=2, env=fault("stall", 1))
    # Neither can one that shows pictures without end.
    for run in (3, 4, 5):
        started = time.monotonic()
        refuse("more pictures than", *args, folder=folder, code=5, env=fault("flood", run))
        assert time.monotonic() - started < 30 and not is_running(int((work / "count.pid").read_text())), "still running"
    # Hot/Splice waits for a stopped decoder. Otherwise Windows would still show the unfinished file for a moment.
    for _ in range(20 if WINDOWS else 3):
        refuse("more pictures than", *args, folder=folder, code=5, env=fault("flood", 5))
        assert not is_running(int((work / "count.pid").read_text())), "still running"
    refuse("nothing was started", *args, folder=folder, code=2, env=fault("flood", 2))
    for name, everyone in (("hang", False), ("hang", True), ("stall", False), ("chatter", False)):
        note = work / "count.pid"
        note.unlink(missing_ok=True)
        env = os.environ | fault(name, 5)
        if WINDOWS:
            cancelled = subprocess.run([sys.executable, "-c", CANCEL, note, binary.with_suffix(".exe"), *map(str, args)], env=env,
                                       timeout=60, creationflags=subprocess.CREATE_NEW_CONSOLE).returncode
        else:
            process = subprocess.Popen([binary, *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                                       start_new_session=True)
            deadline = time.monotonic() + 30
            while not note.exists() or not note.read_text():
                assert time.monotonic() < deadline and process.poll() is None
                time.sleep(0.05)
            assert len(list(folder.iterdir())) == 1, "an unfinished file only, under its temporary name"
            if everyone:
                os.kill(int(note.read_text()), signal.SIGINT)
                os.killpg(process.pid, signal.SIGINT)
            else:
                process.send_signal(signal.SIGINT)
            _, errors = process.communicate(timeout=3)
            cancelled = process.returncode
            assert b"failed" not in errors, errors
        assert cancelled == 130, cancelled
        clean(folder)
        assert not is_running(int(note.read_text())), "the decoder is still running"
    print("PASS nine kinds of wrong answer from FFmpeg, a failed batch job, decoders that never stop and a cancelled check leave no new movie")


def failing_apple(master, fix):
    shim = work / "decoder-faults.dylib"
    media.call("cc", "-Wall", "-Wextra", "-dynamiclib", Path(__file__).with_name("picture_check_faults.c"), "-o", shim,
               "-framework", "VideoToolbox", "-framework", "CoreMedia", "-framework", "CoreFoundation")
    folder = work / "apple-faults"
    folder.mkdir()
    args = ("-i", master, "-patch", fix, "-at", "24", "--picture-check", "apple", folder / f"new{master.suffix}")
    # One picture is tried first, then 72 from the master, 24 from the fix and 72 from the new movie.
    for name in ("picture", "skip", "error"):
        for at in (2 + 30, 2 + 72 + 5, 2 + 96 + 13, 2 + 96 + 40):
            refuse("The picture check failed.", *args, folder=folder, code=5,
                   env={"DYLD_INSERT_LIBRARIES": str(shim), "DECODER_FAULT": name, "DECODER_FAULT_AT": str(at)})
    refuse("nothing was started", *args, folder=folder, code=2,
           env={"DYLD_INSERT_LIBRARIES": str(shim), "DECODER_FAULT": "error", "DECODER_FAULT_AT": "1"})
    print("PASS a wrong, missing or failed picture from Apple's decoder leaves no new movie")


def refusals(master, fix):
    folder = work / "refusals"
    folder.mkdir()
    new = folder / f"new{master.suffix}"
    args = ("-i", master, "-patch", fix, "-at", "24")
    refuse("Choose apple, ffmpeg", *args, "--picture-check", "vlc", new, folder=folder, code=2)
    refuse("There is no program at", *args, "--picture-check", folder / "none", new, folder=folder, code=2)
    refuse("doesn't answer like FFmpeg", *args, "--picture-check", r"C:\Windows\System32\hostname.exe" if WINDOWS else "/bin/echo", new, folder=folder, code=2)
    bare = work / "bare"  # Linux keeps its own FFmpeg in /usr/bin.
    bare.mkdir()
    refuse("isn't on this computer's PATH", *args, "--picture-check", "ffmpeg", new, folder=folder, code=2, env={"PATH": str(bare)})
    # A program beside the media must never run because of its name.
    planted = work / "planted"
    planted.mkdir()
    program(planted / "ffmpeg", f"open({str(planted / 'ran')!r}, 'w').close()")
    result = subprocess.run([binary, "--json", *map(str, args), "--picture-check", "ffmpeg", new], cwd=planted, capture_output=True,
                            text=True, env=os.environ | {"PATH": os.pathsep.join((".", "", str(bare)))})
    assert result.returncode == 2 and not (planted / "ran").exists(), result
    refuse("Put the name of the new movie last", *args, "--picture-check", folder=folder, code=2)
    refuse("no " + ("H.265" if "h265" in str(master) else "H.264") + " decoder", *args, "--full-decode", new, folder=folder, code=2)
    ordinary = ("-i", fixtures / "master.mov", "-patch", fixtures / "donor.mov", "-at", "72")
    refuse("Hot/Splice decodes this master's pictures itself", *ordinary, "--picture-check", "ffmpeg", folder / "p.mov", folder=folder, code=2)
    assert "picture_check" not in hotsplice(*ordinary, folder / "p.mov")["result"], "other formats keep their receipts"
    print("PASS a decoder that can't be used is refused before anything is written")


def formats():
    """Apple returns the planes as they were coded. Any conversion would differ from FFmpeg's."""
    helper = work / "hashes"
    archives = [dependencies / f"lib/lib{name}.dylib" for name in ("avformat", "avcodec", "avutil", "json-c")]
    media.call("c++", "-std=c++20", *os.environ.get("CXXFLAGS", "").split(), "-I", Path(__file__).resolve().parents[1] / "include", "-isystem", dependencies / "include",
               Path(__file__).with_name("picture_check_hashes.cpp"), build / "libhotsplice.a", *archives,
               f"-Wl,-rpath,{dependencies / 'lib'}", *(word for name in ("CoreFoundation", "CoreMedia", "CoreVideo", "VideoToolbox")
                                                      for word in ("-framework", name)), "-o", helper)
    cases = [(codec, pixel, plain, wide) for codec in ("h264", "h265") for pixel, plain in (
        ("yuv420p", "nv12"), ("yuv420p10le", "p010le"), ("yuv422p", "nv16"), ("yuv422p10le", "p210le"), ("yuv444p", "nv24"),
        ("yuv444p10le", "p410le")) for wide in (False, True)] + [("h265", "yuv420p12le", None, False)]
    same = refused = 0
    for codec, pixel, plain, wide in cases:
        media.HEVC = codec == "h265"
        name = f"{codec}-{pixel}-{'full' if wide else 'video'}"
        folder = work / name
        folder.mkdir()
        options = {"pixel": pixel, "options": ("-color_range", "pc" if wide else "tv"),
                   "filters": ",scale=out_range=" + ("full" if wide else "tv")}
        master = media.encode(folder / "m.mp4", 24, **options)
        fix = media.encode(folder / "f.mp4", 12, fix=True, **options)
        args = ("-i", master, "-patch", fix, "-at", "12", "--picture-check")
        assert hotsplice(*args, "ffmpeg", folder / "ffmpeg.mp4")["result"]["picture_check"]["pictures"] == 24
        found = subprocess.run([helper, master], capture_output=True, text=True)
        if found.returncode:
            refuse("nothing was started", *args, "apple", folder / "apple.mp4", folder=folder, code=2)
            refused += 1
            print(f"  {name}: Apple's decoder refused before writing: {found.stderr.strip()}")
            continue
        rows = media.call("ffmpeg", "-v", "error", "-i", master, "-pix_fmt", plain, "-f", "framehash", "-hash", "sha256", "-").decode()
        expected = [row.rsplit(",", 1)[1].strip() for row in rows.splitlines() if not row.startswith("#")]
        assert found.stdout.split() == expected, (name, "Apple's planes differ from FFmpeg's")
        assert hotsplice(*args, "apple", folder / "apple.mp4")["result"]["picture_check"]["pictures"] == 24
        same += 1
    assert same >= 8, "too few formats were compared to mean anything"
    print(f"PASS Apple's planes equal FFmpeg's in {same} formats, and {refused} more are refused before writing")


kept = [every_command(codec, kind) for codec in ("h264", "h265") for kind in ("mov", "mp4")]
_, master, fix, plan, finished = kept[1]
lying_ffmpeg(master, fix, plan, finished)
if MAC:
    failing_apple(master, fix)
refusals(kept[3][1], kept[3][2])
if MAC:
    formats()
