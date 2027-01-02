# SPDX-License-Identifier: GPL-3.0-only
"""Read the native approval text for H.264 and H.265 plans. Never opens a prompt.

approval_text.py BINARY DEPENDENCIES
Builds agent/native/approval.cpp with approval_text.cpp in place of the system prompt.
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests"))
import h26x_splice as media

binary, dependencies = (Path(value).resolve() for value in sys.argv[1:3])
here = Path(__file__).resolve().parent
UNDECODED = "Every coded picture, its order and its time. Hot/Splice can't decode {}, so play both cuts yourself."


CHECKED = "Every coded picture, its order and its time. {} also decodes and compares every picture. Play both cuts yourself too."
APPLE = {"option": "apple", "decoder": "Apple's decoder", "version": "macOS 27.1"}
FFMPEG = {"option": "/bin/ffmpeg", "decoder": "FFmpeg", "version": "8.1", "sha256": "0" * 64}


def shown(helper, purpose, plan, check=None, **picture):
    plan = json.loads(json.dumps(plan))
    plan["picture"].update(picture)
    body = {"native": {"plan_text": json.dumps(plan)}, "destination": "/room/new.mp4", "cli": "/bin/hotsplice",
            "full_decode": False} | ({"picture_check": check} if check else {})
    statement = json.dumps({"purpose": purpose, "body": json.dumps(body)})
    result = subprocess.run([helper, "approve"], input=json.dumps({"statement": statement, "enrollment": "01"}),
                            capture_output=True, text=True, timeout=10)
    assert result.returncode in (0, 3), result
    return result.stderr if result.returncode == 0 else None


with tempfile.TemporaryDirectory(prefix="hotsplice-approval-text-") as scratch:
    work = Path(scratch).resolve()
    helper = work / "approval-text"
    media.call("c++", "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-isystem", dependencies / "include",
               here.parent / "native/approval.cpp", here / "approval_text.cpp", "-L", dependencies / "lib", "-ljson-c",
               f"-Wl,-rpath,{dependencies / 'lib'}", "-o", helper)
    for hevc in (False, True):
        media.HEVC = hevc
        codec = media.codec_name()
        for kind, container in (("mov", "QuickTime MOV"), ("mp4", "MP4")):
            master = media.encode(work / f"{codec}-master.{kind}", 72)
            fix = media.encode(work / f"{codec}-fix.{kind}", 24, fix=True)
            single = media.cli(binary, "plan", master, fix, 24, 36, 0)
            text = shown(helper, "HotSplice picture approval v1", single)
            assert f"Format\n{container}, {codec}, 4:2:0, 8-bit\n" in text, text
            assert text.endswith("Verify\n" + UNDECODED.format(codec)), text
            text = shown(helper, "HotSplice picture approval v1", single, APPLE)
            assert text.endswith(CHECKED.format("Apple's decoder") + "\n\nDecoder\nApple's decoder macOS 27.1"), text
            text = shown(helper, "HotSplice picture approval v1", single, FFMPEG)
            assert text.endswith(CHECKED.format("FFmpeg") + "\n\nDecoder\nFFmpeg 8.1\n/bin/ffmpeg"), text
            for check in (APPLE | {"sha256": "0" * 64}, APPLE | {"decoder": "FFmpeg"}, FFMPEG | {"version": "8.1\nVerify"},
                          FFMPEG | {"sha256": ""}, FFMPEG | {"decoder": "Hot/Splice"}, FFMPEG | {"option": "/bin/ff\nmpeg"}):
                assert shown(helper, "HotSplice picture approval v1", single, check) is None, check
            for change in ({"container": "MXF OP1a"}, {"codec": "ProRes 422"}, {"cid": 1272}, {"bit_depth": 16},
                           {"chroma": "4:1:1"}, {"alpha": True}, {"sample_entry": "avc3"}):
                assert shown(helper, "HotSplice picture approval v1", single, **change) is None, change

            recipe = work / f"{codec}-{kind}.json"
            recipe.write_text(json.dumps([{"kind": "picture", "donor": str(fix), "first": first, "end": first + 12,
                                           "donor_first": 0} for first in (12, 48)]))
            text = shown(helper, "HotSplice multi-fix approval v1", media.cli(binary, "plan-many", master, recipe))
            assert text.endswith("Verify\n" + UNDECODED.format(codec)), text
    # An MXF fix list names its format, and a changed term is refused.
    for name, frames in (("master", 6), ("fix", 3)):
        media.call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size=1920x1080:rate=25{',negate' if name == 'fix' else ''}",
                   "-frames:v", str(frames), "-c:v", "prores_ks", "-profile:v", "3", "-pix_fmt", "yuv422p10le", work / f"{name}.mxf")
    recipe = work / "mxf.json"
    recipe.write_text(json.dumps([{"kind": "picture", "donor": str(work / "fix.mxf"), "first": first, "end": first + 1, "donor_first": 0}
                                  for first in (1, 4)]))
    plan = media.cli(binary, "plan-many", work / "master.mxf", recipe)
    text = shown(helper, "HotSplice multi-fix approval v1", plan)
    assert "Master frames 4 to 4 | Donor frames 0 to 0" in text and "Format\nMXF OP1a, ProRes 422 HQ\n" in text, text
    for change in ({"container": "QuickTime MOV"}, {"codec": "ProRes 422 HQ\nVerify"}, {"wrapping": "clip"}):
        assert shown(helper, "HotSplice multi-fix approval v1", plan, **change) is None, change
    # XDCAM says that nothing was decoded, and names its format.
    for name, frames in (("xd-master", 24), ("xd-fix", 12)):
        media.call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size=1920x1080:rate=25{',negate' if name == 'xd-fix' else ''}",
                   "-frames:v", str(frames), "-c:v", "mpeg2video", "-pix_fmt", "yuv422p", "-profile:v", "0", "-level:v", "2", "-g", "12", "-bf", "0",
                   "-flags", "+cgop", "-sc_threshold", "1000000000", "-b:v", "50M", "-minrate", "50M", "-maxrate", "50M", "-bufsize", "36408333",
                   "-non_linear_quant", "1", "-intra_vlc", "1", "-qmax", "28", work / f"{name}.mxf")
    plan = media.cli(binary, "plan", work / "xd-master.mxf", work / "xd-fix.mxf", 12, 24, 0)
    text = shown(helper, "HotSplice picture approval v1", plan)
    assert "Format\nMXF OP1a, MPEG-2, 4:2:2, 8-bit\n" in text and text.endswith("Verify\n" + UNDECODED.format("MPEG-2")), text
    text = shown(helper, "HotSplice picture approval v1", plan, FFMPEG)
    assert text.endswith(CHECKED.format("FFmpeg") + "\n\nDecoder\nFFmpeg 8.1\n/bin/ffmpeg"), text
    for change in ({"container": "MXF OP-Atom"}, {"codec": "MPEG-2\nVerify"}, {"bit_depth": 10}, {"chroma": "4:4:4"}, {"alpha": True},
                   {"cid": 1272}, {"sample_entry": "avc1"}):
        assert shown(helper, "HotSplice picture approval v1", plan, **change) is None, change
    # The native review for D-10 requires the same FFmpeg check as the CLI.
    for rate in (30, 40, 50):
        codec = f"D-10 / IMX {rate}"
        assert shown(helper, "HotSplice picture approval v1", plan, codec=codec) is None
        assert shown(helper, "HotSplice picture approval v1", plan, APPLE, codec=codec) is None
        text = shown(helper, "HotSplice picture approval v1", plan, FFMPEG, codec=codec)
        assert f"Format\nMXF OP1a, {codec}, 4:2:2, 8-bit\n" in text, text
        assert text.endswith(CHECKED.format("FFmpeg") + "\n\nDecoder\nFFmpeg 8.1\n/bin/ffmpeg"), text
        assert shown(helper, "HotSplice picture approval v1", plan, FFMPEG, codec=codec, bit_depth=10) is None
    for name, frames in (("av-master", 6), ("av-fix", 3)):
        media.call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size=1920x1080:rate=25{',negate' if name == 'av-fix' else ''}",
                   "-frames:v", str(frames), "-c:v", "libx264", "-pix_fmt", "yuv422p10le", "-avcintra-class", "100", work / f"{name}.mxf")
    plan = media.cli(binary, "plan", work / "av-master.mxf", work / "av-fix.mxf", 2, 4, 0)
    text = shown(helper, "HotSplice picture approval v1", plan)
    assert "Format\nMXF OP1a, AVC-Intra 100, 4:2:2, 10-bit\n" in text and text.endswith("Verify\n" + UNDECODED.format("AVC-Intra 100")), text
    for change in ({"codec": "AVC-Intra 50"}, {"codec": "AVC-Intra"}, {"bit_depth": 8}, {"chroma": "4:2:0"}):
        assert shown(helper, "HotSplice picture approval v1", plan, **change) is None, change
    recipe.write_text(json.dumps([{"kind": "picture", "donor": str(work / "av-fix.mxf"), "first": first,
                                   "end": first + 1, "donor_first": 0} for first in (1, 4)]))
    av_many = media.cli(binary, "plan-many", work / "av-master.mxf", recipe)
    for codec in ("AVC-Intra 300", "AVC-Intra 480", "AVC-Intra (XAVC-I 250 Mb/s)"):
        for purpose, av_plan in (("HotSplice picture approval v1", plan), ("HotSplice multi-fix approval v1", av_many)):
            assert shown(helper, purpose, av_plan, codec=codec) is None
            assert shown(helper, purpose, av_plan, APPLE, codec=codec) is None
            text = shown(helper, purpose, av_plan, FFMPEG, codec=codec)
            assert f"Format\nMXF OP1a, {codec}, 4:2:2, 10-bit\n" in text, text
            assert text.endswith(CHECKED.format("FFmpeg") + "\n\nDecoder\nFFmpeg 8.1\n/bin/ffmpeg"), text
    for name, frames in (("jp-master", 6), ("jp-fix", 3)):
        media.call("ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i", f"testsrc2=size=1280x720:rate=25{',negate' if name == 'jp-fix' else ''}",
                   "-frames:v", str(frames), "-c:v", "jpeg2000", "-format", "j2k", "-pix_fmt", "yuv422p10le", work / f"{name}.mxf")
    plan = media.cli(binary, "plan", work / "jp-master.mxf", work / "jp-fix.mxf", 2, 4, 0)
    text = shown(helper, "HotSplice picture approval v1", plan)
    assert "Format\nMXF OP1a, JPEG 2000, 4:2:2, 10-bit\n" in text and text.endswith("Verify\n" + UNDECODED.format("JPEG 2000")), text
    for change in ({"codec": "JPEG"}, {"bit_depth": 9}, {"chroma": "4:4:4:4"}):
        assert shown(helper, "HotSplice picture approval v1", plan, **change) is None, change
print("PASS native approval text for H.264 and H.265 in MOV and MP4, ProRes, XDCAM, D-10, AVC-Intra and JPEG 2000 in MXF, and changed picture terms or decoders are refused")
