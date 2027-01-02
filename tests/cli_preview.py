# SPDX-License-Identifier: GPL-3.0-only
import json
from pathlib import Path
import shutil
import subprocess
import sys

binary, fixtures, audio, work = (Path(arg).resolve() for arg in sys.argv[1:5])
work.mkdir()


def call(*args, status=0):
    process = subprocess.run([binary, *args], capture_output=True, timeout=60)
    assert process.returncode == status, (args, process.returncode, process.stdout, process.stderr)
    return process.stdout.replace(b"\r\n", b"\n")


def result(*args, status=0):
    envelope = json.loads(call("--json", *args, status=status))
    assert envelope["status"] == status and envelope["version"] == 1, envelope
    return envelope


notice = ("Hot/Splice is free and open source under the GNU GPL v3, provided as is, without warranty. "
          "Use at your own risk. Keep your original master and check every new file in your own editing and QC tools before delivery.")
repair_notice = "Earlier QC results, such as photosensitivity or loudness tests, and any sidecar checksum no longer describe the new file."
full_notice = b"Full notice, codecs, patents and trademarks: https://github.com/pixeltoolspost/hotsplice/blob/main/NOTICE\n"
advice = b"check the new file in your own editing and QC tools before delivery."
issues = b"Bugs and ideas: https://github.com/pixeltoolspost/hotsplice/issues/new/choose"
assert call("about") == call("--version") + full_notice + issues + b"\n"
assert call("--help").rstrip().endswith(issues)
assert notice.encode() in call("--version")
credit = "Developed by Jason Bowdach. Published by PixelTools."
assert result("--version")["result"] == {"version": "0.11.0", "notice": notice, "credit": credit}
assert result("about", status=0)["result"]["notice"] == notice
assert call() == call("--help")
assert len(call().decode().split("Examples\n")[1].split("\n\n")[0].splitlines()) == 3
for command in ("inspect", "describe", "check-donor", "timecode", "plan", "splice", "audio", "apply", "verify", "batch"):
    help_text = call(command, "--help").decode()
    assert f"{binary.stem} {command} " in help_text and "Example\n" in help_text
assert "preview" in result("help", "audio")["result"]["help"].lower()
mistyped = result("timecod", status=2)
assert mistyped["error_code"] == "invalid_argument" and "Did you mean timecode?" in mistyped["message"]

master = fixtures / "picture-only/numeric.mov"
donor = work / "same-length-donor.mov"
shutil.copyfile(master, donor)
destination = work / "unused.mov"
plan = work / "patch.json"
plan.write_bytes(call("plan", master, donor, "1", "4", "0"))
batch = work / "batch.json"
batch.write_text(json.dumps([{"master": str(master), "patch": str(donor), "at": "0", "output": str(destination)}]))
fixes = work / "fixes.json"
fixes.write_text(json.dumps([
    {"kind": "picture", "donor": str(donor), "first": first, "end": first+1, "donor_first": first}
    for first in (1, 3)
]))
many = work / "several.json"
many.write_bytes(call("plan-many", master, fixes))
files = set(work.iterdir())
for args in (
    ("splice", "-i", master, "-patch", donor, "--dry-run", destination),
    ("audio", "-i", audio/"short-clock-master.mov", "-audio", audio/"donor.wav",
     "-map-a", "1.2=1.1", "-at-sample", "1", "--dry-run", destination),
    ("splice-many", master, fixes, destination, "--dry-run"),
    ("apply", many, destination, "--dry-run"),
    ("batch", "--dry-run", batch),
):
    assert call(*args).count(notice.encode()) == 1, args
    envelope = result(*args)
    assert envelope["notice"] == notice and "repair_notice" not in envelope, args
assert not destination.exists()

preview = result("splice", "-i", master, "-patch", donor, "--dry-run", destination)["result"]
assert preview["dry_run"] and (preview["first_frame"], preview["end_frame_exclusive"]) == (0, 7)
saved = result("apply", plan, destination, "--dry-run", "--full-decode")["result"]
assert saved["dry_run"] and saved["first_frame"] == 1 and saved["end_frame_exclusive"] == 4
assert saved["verification"] == "full-decode"
assert result("batch", "--dry-run", batch)["result"]["jobs"][0]["dry_run"]
assert b"Preview only" in call("apply", plan, destination, "--dry-run")
bad = result("verify", "--dry-run", plan, destination, status=2)
assert bad["error_code"] == "invalid_argument"

wave = audio / "donor.wav"
audio_master = audio / "short-clock-master.mov"
preview = result("audio", "-i", audio_master, "-audio", wave, "-map-a", "1.2=1.1",
                 "-at", "01:00:00:22", "--dry-run", destination)["result"]
assert preview["dry_run"] and len(preview["edits"]) == 1
change = preview["edits"][0]
assert change["first_sample"] == 0 and change["end_sample_exclusive"] == 31
assert change["routes"][0]["master_channel"] == 2
assert change["first_timecode"] == "01:00:00:22", change
fade = result("audio", "-i", audio_master, "-audio", wave, "-map-a", "1.2=1.1",
              "-at-sample", "1", "--fade", "3", "--dry-run", destination)["result"]
assert fade["cut"] == "linear-fade" and "decoded_frames" not in fade
edit, = fade["edits"]
assert edit["fade_windows"] == [
    {"first_sample": 1, "end_sample_exclusive": 4},
    {"first_sample": 29, "end_sample_exclusive": 32},
]
assert 0 <= edit["fade_words_differing_from_master"] <= edit["processed_sample_words"]
assert "cancel each other" in fade["fade_caution"]
assert edit["programme_levels"]["sample_rate_hz"] == 48000
assert len(edit["programme_levels"]["output"]["true_peaks"]) == 2
mistyped = result("audio", "-i", audio_master, "-audio", wave, "-at-sampel", "0", destination, status=2)
assert "Did you mean -at-sample?" in mistyped["message"]
assert set(work.iterdir()) == files, list(work.iterdir())
print("PASS help, suggestions, defaults and picture, audio, saved-plan and batch previews without writes")

def repair_output(*args, status=0):
    completed = subprocess.run([binary, *args], capture_output=True, timeout=60)
    assert completed.returncode == status, completed
    return completed.stderr

plain_output = work / "repair-plain.mov"
assert repair_output("apply", plan, plain_output).count(repair_notice.encode()) == 1
assert repair_notice.encode() not in repair_output("verify", plan, plain_output)
assert repair_notice.encode() not in repair_output("apply", plan, plain_output, status=1)
many_output = work / "repair-many.mov"
assert result("splice-many", master, fixes, many_output)["repair_notice"] == repair_notice
assert many_output.is_file()
batch_output = work / "repair-batch.mov"
batch_entry = {"master": str(master), "patch": str(donor), "at": "0", "output": str(batch_output)}
batch.write_text(json.dumps([batch_entry]))
assert result("batch", batch)["repair_notice"] == repair_notice
batch_output.unlink()
batch.write_text(json.dumps([batch_entry, dict(batch_entry, output=str(plain_output))]))
partial = subprocess.run([binary, "--json", "batch", batch], capture_output=True, timeout=60)
assert partial.returncode and batch_output.is_file(), partial
receipt = json.loads(partial.stdout)
assert receipt["result"]["completed"] == 1 and receipt["repair_notice"] == repair_notice, receipt
print("PASS one QC notice per repair and batch, including a batch with published output before failure")

# A saved picture plan already checks the exact input binding before apply.
plan_donor = work / "plan-donor.mov"
shutil.copyfile(master, plan_donor)
saved_plan = work / "binding-plan.json"
saved_plan.write_bytes(call("plan", master, plan_donor, "0", "1", "0"))
result("apply", "--dry-run", saved_plan, destination)
data = bytearray(plan_donor.read_bytes())
frame = data.index(b"icpf")
data[frame + 8] ^= 1
plan_donor.write_bytes(data)
stale = result("apply", saved_plan, destination, status=3)
assert "stale" in stale["message"] and not destination.exists(), stale
print("PASS a saved plan refuses changed donor bytes after preview")

# Hidden editor jokes only run with one raw argument.
jokes = {
    "fixitinpost": "This is post. There is nowhere further to send it.",
    "final": "final.mov\nfinal_v2.mov\nfinal_v7_FINAL_USE_THIS (2).mov\nOne more can't hurt.",
    "leader": "8 7 6 5 4 3 2\n(pop)",
    "roomtone": "Quiet, please. Recording room tone.\n...\nThank you.",
    "sync": "It's two frames out. It was always two frames out.",
    "enhance": "Enhancing... no. We copy frames. We don't invent them.",
    "lut": "A LUT will not fix this. A splice might.",
    "blackframe": "86,399 good frames. One black one.\nGuess which one they saw.",
    "picturelock": "Picture lock: a hopeful name for a short pause.",
    "qc": "QC report: 1 issue.\nAfter the fix: 1 different issue.",
    "friday": "Delivery: Friday 6:00pm.\nNotes received: Friday 5:52pm.",
    "rerender": "Twelve hours of render for four frames?\nNo. Go home.",
    "splicer": "Scrape, cement, clamp, wait.\nOr just type the command.",
    "trimbin": "The frame you need is in the trim bin.\nAt the bottom.",
    "greasepencil": "Mark in. Mark out.\nSleeve wipes off both.",
    "gate": "Check the gate.\n...\nHair.",
    "onefoot": "One frame short.\nEverybody check the floor.",
    "negcutter": "The neg cutter would like to know who touched this.\nGloves, please."
}
existing_files = set(work.iterdir())
for word, line in jokes.items():
    reply = subprocess.run([binary, word], cwd=work, capture_output=True, timeout=10)
    assert reply.returncode == 0 and not reply.stderr, reply
    assert reply.stdout.decode().splitlines() == line.splitlines(), reply
    rejected = result("--json", word, status=2)
    assert rejected["error_code"] == "invalid_argument" and line not in json.dumps(rejected)
    assert line not in call("--help").decode()
assert set(work.iterdir()) == existing_files
shutil.copyfile(master, work / "leader")
shutil.copyfile(donor, work / "final")
repair = subprocess.run([binary, "-i", "leader", "-patch", "final", "wrap.mov"], cwd=work,
                        capture_output=True, timeout=60)
assert repair.returncode == 0 and (work / "wrap.mov").is_file(), repair
print("PASS hidden editor jokes are isolated from JSON and real file arguments")

if sys.platform != "win32":
    import errno
    import os
    import pty
    import select
    import shlex
    import signal
    import time
    import wave as wave_io

    readonly = work / "preview-read-only"
    readonly.mkdir()
    readonly.chmod(0o500)
    try:
        reply = result("apply", "--dry-run", plan, readonly / "out.mov", status=7)
        assert "destination write access" in reply["message"] and not list(readonly.iterdir()), reply
    finally:
        readonly.chmod(0o700)


    def guided(answer, name, master_path=master, donor_path=donor, position="",
               expected_preview=b"Would replace master frames 0 through 6", routes="", change=None, revised=None, reconfirm=False):
        output = work / name
        terminal, slave = pty.openpty()
        child = subprocess.Popen([binary], stdin=slave, stdout=slave, stderr=slave)
        os.close(slave)
        lines = [shlex.quote(str(master_path)), shlex.quote(str(donor_path))]
        is_wave = donor_path.suffix == ".wav"
        if not is_wave:
            lines.append("")
        lines.append(position)
        if is_wave:
            lines.append(routes)
        lines.append(shlex.quote(str(output)))
        os.write(terminal, ("\n".join(lines) + "\n").encode())
        transcript = b""
        deadline = time.monotonic() + 30

        def read():
            remaining = deadline - time.monotonic()
            assert remaining > 0 and select.select([terminal], [], [], remaining)[0], transcript
            try:
                return os.read(terminal, 65536)
            except OSError as exc:
                if exc.errno == errno.EIO:
                    return b""
                raise

        try:
            while b"Type yes to confirm." not in transcript:
                part = read()
                assert part, transcript
                transcript += part
            assert expected_preview in transcript, transcript
            assert transcript.count(notice.encode()) == 1, transcript
            assert transcript.index(notice.encode()) < transcript.index(b"Drop the finished master"), transcript
            assert not output.exists()
            if answer == "interrupt":
                child.send_signal(signal.SIGINT)
                assert child.wait(timeout=5) == -signal.SIGINT and not output.exists()
                return transcript
            if change:
                change()
            os.write(terminal, (answer + "\n").encode())
            if revised is not None:
                while transcript.count(b"Type yes to confirm.") < 2:
                    part = read()
                    assert part, transcript
                    transcript += part
                assert b"changed since the preview." in transcript and revised in transcript, transcript
                assert not output.exists(), transcript
                os.write(terminal, b"yes\n" if reconfirm else b"no\n")
            while (part := read()):
                transcript += part
            assert child.wait(timeout=10) == 0, transcript
            assert output.exists() == (answer == "yes" and (revised is None or reconfirm))
            assert b"verification=" not in transcript, transcript
            assert (advice in transcript) == output.exists(), transcript
            assert transcript.count(repair_notice.encode()) == int(output.exists()), transcript
            return transcript
        finally:
            os.close(terminal)
            if child.poll() is None:
                child.kill()
                child.wait()

    assert b"Cancelled." in guided("no", "guide-cancelled.mov")
    guided("interrupt", "guide-interrupted.mov")
    named_donor = work / "L'équipe [fix].mov"
    shutil.copyfile(donor, named_donor)
    assert b"Fixed 7 frames starting at frame 0." in guided("yes", "guided team's output.mov", donor_path=named_donor)
    assert b"Fixed the audio starting at 01:00:00:22." in guided(
        "yes", "guided sound.mov", audio_master, wave, "01:00:00:22", b"Channel 2 from donor track 1 channel 1", routes="1.2=1.1")
    guided("yes", "shorthand-marks.mov", position="in head+1 dur 2f source-in 1",
           expected_preview=b"Record frame 1 through frame 2, inclusive. Source frame 1 through frame 2, inclusive.")
    guided("no", "shorthand-audio.mov", audio_master, wave, "head+1", b"Picture frame 1",
           routes="A1.2=A1.1")
    guided("no", "audio-frame-placement.mov", audio_master, wave, "1",
           b"samples 2000 through 2030")
    guided("no", "audio-sample-placement.mov", audio_master, wave, "sample 1",
           b"samples 1 through 31")
    print("PASS terminal guide previews, cancels and confirms with a plain result")

    revised_wave = work / "changed-confirmation.wav"
    shutil.copyfile(wave, revised_wave)

    def replace_sample():
        data = bytearray(revised_wave.read_bytes())
        data[-1] ^= 1
        revised_wave.write_bytes(data)

    guided("yes", "stale-audio.mov", audio_master, revised_wave, "01:00:00:22",
           b"Would replace audio track 1", change=replace_sample, revised=b"Would replace audio track 1")
    print("PASS a changed audio donor requires a fresh confirmation")

    same_length_picture = work / "changed-picture-bytes.mov"
    shutil.copyfile(master, same_length_picture)
    guided("yes", "stale-picture.mov", donor_path=same_length_picture,
           change=lambda: same_length_picture.write_bytes(data),
           revised=b"Would replace master frames 0 through 6")

    short_picture = fixtures / "picture-only/donor.mov"
    revised_picture = work / "changed-confirmation.mov"
    for label, before, after, old_end, new_end in (
        ("longer-picture", short_picture, master, 0, 6),
        ("shorter-picture", master, short_picture, 6, 0),
    ):
        shutil.copyfile(before, revised_picture)
        guided("yes", label+".mov", donor_path=revised_picture, position="0",
               expected_preview=f"Would replace master frames 0 through {old_end}".encode(),
               change=lambda: shutil.copyfile(after, revised_picture),
               revised=f"Would replace master frames 0 through {new_end}".encode(), reconfirm=True)

    def resized_wave(source, target, samples):
        with wave_io.open(str(source), "rb") as reader:
            params = reader.getparams()
            original = reader.readframes(params.nframes)
        length = samples * params.nchannels * params.sampwidth
        with wave_io.open(str(target), "wb") as writer:
            writer.setparams(params)
            writer.writeframes((original + bytes(length))[:length])

    for label, before, after in (("longer-audio", 31, 34), ("shorter-audio", 34, 28)):
        resized_wave(wave, revised_wave, before)
        guided("yes", label+".mov", audio_master, revised_wave, "0",
               f"samples 0 through {before-1}".encode(),
               change=lambda: resized_wave(wave, revised_wave, after),
               revised=f"samples 0 through {after-1}".encode())

    changed_master = work / "changed-master.mov"
    shutil.copyfile(master, changed_master)
    replacement_master = work / "identical-replacement.mov"
    shutil.copyfile(master, replacement_master)
    guided("yes", "replaced-master-output.mov", master_path=changed_master,
           change=lambda: os.replace(replacement_master, changed_master),
           revised=b"Would replace master frames 0 through 6")

    parent = work / "output-directory"
    parent.mkdir()
    moved = work / "moved-output-directory"

    def replace_output_directory():
        parent.rename(moved)
        parent.mkdir()

    guided("yes", "output-directory/result.mov", change=replace_output_directory,
           revised=b"Would replace master frames 0 through 6")
    assert not (moved / "result.mov").exists()
    print("PASS longer and shorter fixes, replaced master and replaced output folder require fresh confirmation")
