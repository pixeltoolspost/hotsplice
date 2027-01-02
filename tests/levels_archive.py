# SPDX-License-Identifier: GPL-3.0-only
"""Exercise exhaustive repair levels and read-only archive verification through the CLI and MCP tools."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]


def run(*args, status=0):
    reply = subprocess.run(list(map(str, args)), capture_output=True, timeout=180)
    assert reply.returncode == status, (args, status, reply)
    return reply.stdout


def cli(binary, *args, status=0):
    result = json.loads(run(binary, "--json", *args, status=status))
    assert result["status"] == status, result
    return result


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def bars(path, count, changed=None):
    filters = "format=yuv422p10le,"
    if changed is not None:
        filters += ("lutyuv=y='(val-64)*1023/876':u='(val-512)*1023/896+512':v='(val-512)*1023/896+512'"
                    f":enable='eq(n,{changed})',")
    filters += "setparams=color_primaries=bt709:color_trc=bt709:colorspace=bt709"
    run("ffmpeg", "-nostdin", "-v", "error", "-n", "-f", "lavfi", "-i", "smptehdbars=s=640x360:r=24",
        "-vf", filters, "-frames:v", count, "-c:v", "prores_ks", "-profile:v", 3, "-pix_fmt", "yuv422p10le",
        "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+write_colr",
        "-timecode", "01:00:00:00", "-use_editlist", 0, path)
    if changed is not None:
        hashes = run("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:v", "-f", "framehash", "-")
        frames = [row.rsplit(b",", 1)[1].strip() for row in hashes.splitlines() if not row.startswith(b"#")]
        assert len(frames) == count and [i for i, digest in enumerate(frames) if digest != frames[0]] == [changed]
    return path


def fix(donor, first, end):
    return dict(kind="picture", donor=str(donor), first=first, end=end, donor_first=0)


def coverage(result, checked, inserted, mode):
    assert result["levels_check"] == {"checked": checked, "inserted": inserted, "coverage": mode}, result


def levels(binary, work, baseline):
    master = bars(work / "master.mov", 140)
    output = work / "fixed.mov"
    for frame in (11, 10):
        donor = bars(work / f"short-{frame}.mov", 24, frame)
        plan = work / "short.json"
        reply = cli(binary, "plan", master, donor, 12, 36, 0)
        coverage(reply["findings"], 24, 24, "all")
        assert "levels_check" not in reply["result"], reply
        plan.write_text(reply["plan_text"] + "\n", encoding="utf-8")
        refused = cli(binary, "apply", "--full-decode", plan, output, status=3)["result"]
        coverage(refused, 24, 24, "all")
        assert f"Donor frame {frame} at master frame {frame + 12}." in refused["levels_warning"], refused
        assert not output.exists()
        if baseline:
            earlier = cli(baseline, "plan", master, donor, 12, 36, 0)
            assert earlier["plan_text"] == reply["plan_text"]
            if frame == 11:
                cli(baseline, "apply", "--full-decode", plan, output)
                before = sha(output)
                output.unlink()
                accepted = cli(binary, "apply", "--accept-levels", "--full-decode", plan, output)["result"]
                coverage(accepted, 24, 24, "all")
                assert accepted["levels_accepted"] and sha(output) == before
                output.unlink()
    donor = bars(work / "long.mov", 101, 11)
    for frames, checked in ((100, 100), (101, 12)):
        finding = cli(binary, "plan", master, donor, 12, 12 + frames, 0)["findings"]
        coverage(finding, checked, frames, "all" if frames == checked else "sample")
        assert ("levels_warning" in finding) == (frames == 100), finding
    direct = ("-i", master, "-patch", donor, "-at", 12)
    sampled = cli(binary, *direct, output)["result"]
    coverage(sampled, 12, 101, "sample")
    byte_digest = sha(output)
    output.unlink()
    exhaustive = cli(binary, *direct, "--all-levels", output, status=3)["result"]
    coverage(exhaustive, 101, 101, "all")
    assert not output.exists() and "Donor frame 11 at master frame 23." in exhaustive["levels_warning"]
    accepted = cli(binary, *direct, "--all-levels", "--accept-levels", output)["result"]
    assert accepted["levels_accepted"] and sha(output) == byte_digest
    output.unlink()

    short = master.parent / "short-11.mov"
    manifest = work / "many.json"
    manifest.write_text(json.dumps([fix(donor, 0, 101), fix(short, 110, 134)]), encoding="utf-8")
    planned = cli(binary, "plan-many", "--all-levels", master, manifest)
    coverage(planned["findings"], 125, 125, "all")
    refused = cli(binary, "splice-many", master, manifest, output, status=3)["result"]
    coverage(refused, 36, 125, "sample")
    assert "Donor frame 11 at master frame 121." in refused["levels_warning"] and not output.exists()

    batch = work / "batch.json"
    batch.write_text(json.dumps([dict(master=str(master), patch=str(donor), at="12", output=str(output))]),
                     encoding="utf-8")
    preview = cli(binary, "batch", "--dry-run", batch)["result"]
    coverage(preview["jobs"][0], 12, 101, "sample")
    refused = cli(binary, "batch", "--all-levels", batch, status=3)["result"]
    coverage(refused["failed_result"], 101, 101, "all")
    assert refused["completed"] == 0 and not output.exists()
    print("PASS levels at the reported frames, threshold, multi-fix, batch and byte identity")


def change_byte(path):
    damaged = bytearray(path.read_bytes())
    damaged[4096] ^= 1
    path.write_bytes(damaged)


def archive(binary, work, baseline, legacy):
    master, donor = bars(work / "master.mov", 48), bars(work / "donor.mov", 24)
    manifest = work / "list.json"
    manifest.write_text(json.dumps([fix(donor, 2, 7), fix(donor, 10, 15)]), encoding="utf-8")
    plan, output = work / "recipe.json", work / "output.mov"
    restored, old = work / "restored", work / "original-donor.mov"
    restored.mkdir()
    copied_master, copied_donor, copied_output = (restored / p.name for p in (master, donor, output))
    map_file = work / "sources.json"
    planners = [(baseline or binary, False), (baseline or binary, True)]
    if legacy:
        planners.extend(((legacy, False), (legacy, True)))
    for planner, many in planners:
        args = ("plan-many", master, manifest) if many else ("plan", master, donor, 12, 36, 0)
        plan.write_bytes(run(planner, *args))
        cli(binary, "apply", plan, output)
        cli(binary, "verify", plan, output)
        plan_sha, output_sha = sha(plan), sha(output)
        archive_args = ("verify", "--archive", plan_sha, output_sha, "--full-decode")

        donor.rename(old)
        shutil.copyfile(old, donor)
        assert old.stat().st_ino != donor.stat().st_ino and sha(old) == sha(donor)
        failed = cli(binary, "verify", plan, output, status=3)
        assert "stale, edited or noncanonical plan" in failed["message"]
        if baseline:
            failed = cli(baseline, "verify", plan, output, status=3)
            assert "stale, edited or noncanonical plan" in failed["message"]
        cli(binary, "apply", plan, work / "must-not-write.mov", status=3)
        cli(binary, *archive_args, plan, output)

        master.rename(copied_master)
        donor.rename(copied_donor)
        output.rename(copied_output)
        map_file.write_text(json.dumps({str(master): str(copied_master), str(donor): str(copied_donor)}), encoding="utf-8")
        mapped_args = (*archive_args, "--source-map", map_file)
        receipt = cli(binary, *mapped_args, plan, copied_output)["result"]
        proof = receipt["archive_verification"]
        assert proof["mode"] == "verified_copy_by_content" and receipt["media_verified"]
        assert proof["output"]["sha256"] == output_sha and proof["output"]["bytes"] == copied_output.stat().st_size
        assert {Path(item["path"]) for item in proof["sources"]} == {copied_master, copied_donor}
        assert "Verified the archive copy by content" in subprocess.run(
            [str(binary), *map(str, (*mapped_args, plan, copied_output))], capture_output=True, text=True, check=True,
            timeout=120).stderr
        cli(binary, "apply", *mapped_args[1:], plan, work / "must-not-write.mov", status=2)

        altered = work / "edited.json"
        data = json.loads(plan.read_bytes())
        data["edits"][0]["first"] += 1
        altered.write_text(json.dumps(data), encoding="utf-8")
        assert "plan SHA-256" in cli(binary, *mapped_args, altered, copied_output, status=3)["message"]
        assert "stale, edited or noncanonical" in cli(
            binary, "verify", "--archive", sha(altered), output_sha, "--source-map", map_file, altered, copied_output,
            status=3)["message"]
        before = copied_donor.read_bytes()
        change_byte(copied_donor)
        assert "Archive source size or SHA-256" in cli(binary, *mapped_args, plan, copied_output, status=3)["message"]
        copied_donor.write_bytes(before)
        change_byte(copied_output)
        assert "Archive output SHA-256" in cli(binary, *mapped_args, plan, copied_output, status=5)["message"]
        assert not (work / "must-not-write.mov").exists()
        copied_master.rename(master)
        copied_donor.unlink()
        old.rename(donor)
        copied_output.unlink()
        print(f"PASS archive copy and refusals for {'multi-fix' if many else 'single'} plan from {planner}")


def legacy_mxf(binary, legacy, work):
    work.mkdir()
    for name, frames, flip in (("master", 8, ""), ("donor", 2, "hflip,")):
        graph = f"testsrc2=s=1920x1080:r=24,{flip}setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709"
        run("ffmpeg", "-nostdin", "-v", "error", "-n", "-f", "lavfi", "-i", graph,
            "-frames:v", frames, "-c:v", "dnxhd", "-profile:v", "dnxhr_hqx", "-pix_fmt", "yuv422p10le",
            "-threads:v", 2, "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
            "-color_range", "tv", "-chroma_sample_location", "left", "-timecode", "01:00:00:00", work / f"{name}.mxf")
    master, donor, output = (work / f"{name}.mxf" for name in ("master", "donor", "output"))
    plan = work / "legacy.json"
    plan.write_bytes(run(legacy, "plan", master, donor, 2, 4, 0))
    cli(binary, "apply", "--all-levels", plan, output)
    assert cli(binary, "verify", plan, output)["result"]["media_verified"]
    receipt = cli(binary, "verify", "--archive", sha(plan), sha(output), "--full-decode", plan, output)["result"]
    assert receipt["archive_verification"]["output"]["sha256"] == sha(output)
    assert receipt["media_verified"] and "pse_not_tested" not in receipt
    print("PASS saved MXF plan from 0.10.2, apply and normal and archive verification")


def companion(binary, work):
    # Keep tests/platform.py from shadowing the platform module imported by uuid.
    if sys.path and Path(sys.path[0]).resolve() == ROOT / "tests":
        sys.path.pop(0)
    sys.path.insert(0, str(ROOT / "agent"))
    from hotsplice_agent import invoke
    from workflow import Workflow, worker_lock

    media = work / "media"
    media.mkdir()
    master, donor = bars(media / "master.mov", 128), bars(media / "fix.mov", 101, 11)
    flow = Workflow(media, binary, work / "state")

    def finish(name, **arguments):
        job = invoke(flow, name, arguments)["job_id"]
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            reply = invoke(flow, "job_status", {"job_id": job})
            if reply["state"] in ("succeeded", "failed"):
                # The worker commits its result before closing the lock file.
                # Windows cannot remove the temporary state while it is open.
                with worker_lock(flow.state / f"{job}.lock") as released:
                    if released:
                        return reply
            time.sleep(0.05)
        raise AssertionError(reply)

    args = dict(master=master.name, donor=donor.name, first=12, end=113, donor_first=0, destination="output.mov")
    paused = finish("plan", **args, all_levels=True)
    assert paused["state"] == "failed" and paused["error"]["code"] == "levels_warning", paused
    planned = finish("plan", **args)
    assert planned["state"] == "succeeded", planned
    coverage(planned["result"], 12, 101, "sample")
    # Produce the reference movie without using or modifying the companion approval.
    output = media / "output.mov"
    run(binary, "-i", master, "-patch", donor, "-at", 12, output)
    digest = sha(output)
    moved = media / "moved"
    moved.mkdir()
    donor.rename(moved / donor.name)
    output.rename(moved / output.name)
    reply = finish("verify_archive", plan_id=planned["result"]["plan_id"], output="moved/output.mov",
                   output_sha256=digest, source_map={"fix.mov": "moved/fix.mov"})
    assert reply["state"] == "succeeded", reply
    proof = reply["result"]["native"]["result"]["archive_verification"]
    assert proof["mode"] == "verified_copy_by_content"
    assert {Path(item["path"]) for item in proof["sources"]} == {Path("master.mov"), Path("moved/fix.mov")}
    print("PASS companion all-levels refusal and archive verification")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("groups", nargs="*", choices=("levels", "archive", "companion"))
    parser.add_argument("--baseline", type=Path, help="0.11.0 before these fixes, for plan and output comparison")
    parser.add_argument("--legacy", type=Path, help="Released 0.10.2, for saved plan compatibility")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="hotsplice-levels-archive-") as temporary:
        for group in options.groups:
            work = Path(temporary) / group
            work.mkdir()
            if group == "levels":
                levels(options.binary.resolve(), work, options.baseline)
            elif group == "archive":
                archive(options.binary.resolve(), work, options.baseline, options.legacy)
                if options.legacy:
                    legacy_mxf(options.binary.resolve(), options.legacy, work / "mxf")
            else:
                companion(options.binary.resolve(), work)
