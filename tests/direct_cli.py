# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the direct splice and the retained scripting interface."""
import json
import os
from pathlib import Path
import json
import shutil
import subprocess
import sys

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
work.mkdir()
master, donor = work / "master original.mov", work / "fix.mov"
shutil.copyfile(fixtures / "master.mov", master)
shutil.copyfile(fixtures / "donor.mov", donor)
fixture = fixtures / "acceptance-final/patched.mov"


def call(*args, code=0, message=None, env=None):
    command = [str(binary), "--verbose", *map(str, args)]
    result = subprocess.run(command, capture_output=True, timeout=120, env=env)
    stderr = result.stderr.decode(errors="replace")
    assert result.returncode == code, (command, code, result.returncode, stderr)
    if message is not None:
        assert message in stderr, (command, stderr)
    return result.stdout


def direct(at, target, *rest, **kwargs):
    return call("-i", master, "-patch", donor, "-at", at, *rest, target, **kwargs)


tc, frame, full = (work / f"{name}.mov" for name in ("tc", "frame", "full"))
direct("01:00:03:00",tc,message="verification=seam-decode decoded_frames=26")
call("-at",72,"-patch",donor,"-i",master,frame,message="verification=seam-decode decoded_frames=26")
direct("72",full,"--full-decode",message="verification=full-decode decoded_frames=240")
for result in (tc,frame,full):
    assert result.read_bytes() == fixture.read_bytes()
assert set(work.iterdir()) == {master, donor, tc, frame, full}
print("PASS master timecode and zero-based frame positions produce identical verified output")

description=call("describe", master).decode()
assert "ProRes 422 HQ in MOV" in description and "240 picture frames" in description
assert "sha256" not in description and "01:00:00:00" in description
detail=json.loads(call("--json", "describe", master))["result"]
assert detail["picture"]["rate_numerator"] == 24 and detail["picture"]["rate_denominator"] == 1
assert detail["start_timecode"] == "01:00:00:00" and len(detail["tracks"]) == 3
assert call("timecode", master, "01:00:03:00").decode().strip() == "Frame 72 at 01:00:03:00."
for offset,frame,label in ((2,74,"01:00:03:02"),(-2,70,"01:00:02:22")):
    resolved=json.loads(call("--json", "timecode", master, "01:00:03:00", "--slate-offset", offset))["result"]
    assert resolved == {"frame":frame,"timecode":label,"slate_offset_frames":offset}
call("timecode", master, "72", code=2, message="Enter a timecode label")
print("PASS readable media description and timecode resolution with positive and negative slate offsets")

compatibility=json.loads(call("--json", "check-donor", master, donor))["result"]
assert compatibility["compatible"] and compatibility["render_settings"]["codec"]=="ProRes 422 HQ"
assert compatibility["earliest_start_frame"]==0 and compatibility["latest_start_frame"]==216
oversized=json.loads(call("--json", "check-donor", donor, master, code=3))["result"]
assert not oversized["compatible"] and oversized["reason_code"]=="donor_exceeds_master"
assert json.loads(call("--json", "check-donor", master, master, code=3))["result"]["reason_code"]=="same_input"
print("PASS compatible donor range and stable refusal codes")

start, end = work / "master-start.mov", work / "master-end.mov"
direct("01:00:00:00",start,message="verification=seam-decode decoded_frames=25")
direct(216,end,message="verification=seam-decode decoded_frames=25")
for pos, result in ((0,start),(216,end),(72,tc)):
    plan = work / f"verify-{pos}.json"
    plan.write_bytes(call("plan",master,donor,pos,pos+24,0))
    assert json.loads(plan.read_bytes())["version"]==2
    call("verify",plan,result,message="verification=seam-decode")
    if pos == 72:
        legacy = work / "scripted.mov"
        call("apply",plan,legacy,message="verification=seam-decode")
        call("verify","--full-decode",plan,legacy,message="verification=full-decode")
        assert legacy.read_bytes() == tc.read_bytes()
        saved=json.loads(plan.read_bytes())
        assert saved["edits"][0]["first_timecode"]=="01:00:03:00"
        assert saved["edits"][0]["last_timecode"]=="01:00:03:23"
        version_one=work / "old-plan.json"
        # Preserve canonical escaping and the original field order.
        text=plan.read_text(encoding="utf-8").split(',"edits":',1)[0]+'}'
        version_one.write_text(text.replace('"version":2','"version":1',1),encoding="utf-8")
        call("verify",version_one,legacy,message="verification=seam-decode")
print("PASS direct edge placement and retained plan/apply/verify scripting")

absent = work / "no-output.mov"
for bad in ("24:00:00:00","01:60:00:00","01:00:60:00","1:00:03:00","01:00:03:--"):
    direct(bad,absent,code=2,message="Enter timecode as")
for bad in ("01:00:00:24","01:00:03;00"):
    direct(bad,absent,code=2,message="24 fps non-drop timecode")
for bad in ("00:59:59:23","217","240","18446744073709551615","02:00:00:00"):
    direct(bad,absent,code=1,message="master")
for bad in ("-1","1.5","18446744073709551616"):
    direct(bad,absent,code=2,message="unsigned decimal")
call("-i",master,"-patch",donor,"-at","72","-at","73",absent,code=2,message="duplicate -at")
call("-i",master,"-patch",donor,"--unknown","72",absent,code=2,message="Unknown command or option")
call("-i",master,"-at","72",absent,code=2,message="a donor with -patch")
call("-i",master,"-patch",donor,"-at","72",absent,"extra.mov",code=2,message="Unknown command or option")
call("-i",master,"-patch",donor,"-at","72","--full-decode","--full-decode",absent,
     code=2,message="duplicate --full-decode")
call("-i",master,"-patch",master,"-at","72",absent,code=1,message="master and donor alias")
assert not absent.exists()
assert not list(work.glob(".media-patch-*.tmp"))
direct("72",tc,code=1,message="destination already exists")
assert tc.read_bytes() == fixture.read_bytes()
help_text = call("--help").decode()
assert f"{binary.stem} -i MASTER -patch DONOR [-at POSITION]" in help_text, help_text
assert "Hot/Splice™ (by PixelTools)" in help_text
print("PASS syntax, position, alias and destination refusals, with the configured name in help")

if len(sys.argv) == 5:
    probe = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_packets",
         "-show_entries", "packet=pts,pos", "-of", "json", tc],
        check=True, capture_output=True, timeout=120)
    packets = json.loads(probe.stdout)["packets"]
    shim = str(Path(sys.argv[4]).resolve())
    env = dict(os.environ, DYLD_INSERT_LIBRARIES=shim, PATCH_TEST_FAULT="corrupt",
               PATCH_TEST_CORRUPT_OFFSET=str(int(packets[120]["pos"]) + 1000))
    direct(72,absent,code=1,message="compressed ProRes bytes differ at frame 120",env=env)
    assert not absent.exists() and not list(work.glob(".media-patch-*.tmp"))
    env = dict(os.environ,DYLD_INSERT_LIBRARIES=shim,PATCH_TEST_FAULT="native-plane",
               PATCH_TEST_NATIVE_PTS=str(packets[71]["pts"]),PATCH_TEST_WORK=str(work),
               PATCH_TEST_OUTPUT_BYTES=str(tc.stat().st_size))
    direct(72,absent,code=1,message="native decoded plane differs at frame 71",env=env)
    assert not absent.exists() and not list(work.glob(".media-patch-*.tmp"))
    print("PASS direct command refuses packet corruption outside the seam and native seam corruption")
