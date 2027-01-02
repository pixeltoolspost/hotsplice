# SPDX-License-Identifier: GPL-3.0-only
"""Run strict milestone acceptance against the generated synthetic fixtures."""
from fractions import Fraction
from hashlib import sha256
import json
import os
from pathlib import Path
import random
import shutil
import shlex
import signal
import subprocess
import sys
import time

binary = Path(sys.argv[1]).resolve()
fixtures = Path(sys.argv[2]).resolve()
work = Path(sys.argv[3]).resolve()
flags = sys.argv[4:]
assert len(flags) == len(set(flags)) and set(flags) <= {"--full-decode", "--native-only"}
full_decode = "--full-decode" in flags
verification = "full-decode" if full_decode else "seam-decode"
option = ["--full-decode"] if full_decode else []
work.mkdir()
master, donor = fixtures / "master.mov", fixtures / "donor.mov"


def call(*args, fails=None, env=None, decoded_frames=None):
    command = list(map(str, args))
    if args[0] == binary and args[1] in ("apply", "verify"):
        command[2:2] = option
    if args[0] == binary:
        command.insert(1, "--verbose")
    result = subprocess.run(command, capture_output=True, env=env, timeout=120)
    error = result.stderr.decode(errors="replace")
    if fails is None:
        assert result.returncode == 0, (args, error)
    else:
        assert result.returncode != 0 and fails in error, (args, result.returncode, error)
    if decoded_frames is not None:
        assert f"verification={verification} decoded_frames={decoded_frames}" in error, (args, error)
    return result.stdout


def plan(name, start=72, end=96, donor_start=0, m=master, d=donor):
    path = work / f"{name}.json"
    path.write_bytes(call(binary, "plan", m, d, start, end, donor_start))
    return path


def probe(path, stream):
    data = call("ffprobe", "-v", "error", "-select_streams", stream,
                "-show_packets", "-show_entries", "packet=pos,size,pts,duration",
                "-of", "json", path)
    return json.loads(data)["packets"]


def hashes(path):
    dump = call("ffmpeg", "-nostdin", "-v", "error", "-i", path, "-map", "0:v:0",
                "-pix_fmt", "yuv422p10le", "-f", "framehash", "-")
    return [line.rsplit(b",", 1)[1].strip() for line in dump.splitlines()
            if line and not line.startswith(b"#")]


def seek(path, i):
    # Round down to the previous microsecond to request the exact 24 fps frame.
    stamp = int(Fraction(i, 24) * 1_000_000)
    raw = call("ffmpeg", "-nostdin", "-v", "error", "-ss", f"{stamp / 1e6:.6f}",
               "-i", path, "-map", "0:v:0", "-frames:v", "1", "-pix_fmt",
               "yuv422p10le", "-f", "rawvideo", "-")
    assert len(raw) == 1920 * 1080 * 4
    return sha256(raw).hexdigest().encode()


def modified(name, src, pos, new=None):
    path = work / f"{name}.mov"
    data = bytearray(src.read_bytes())
    if new is None:
        data[pos] ^= 1
    else:
        assert 0 <= pos <= len(data) - len(new)
        data[pos:pos+len(new)] = new
    with path.open("xb") as file:
        file.write(data)
    return path


def find_from_end(path, text):
    with path.open("rb") as f:
        f.seek(-65536, os.SEEK_END)
        base = f.tell()
        data = f.read()
    n = data.find(text)
    assert n >= 0, text
    return base + n


def staging_files():
    return [*work.glob(".media-patch-*.tmp"), *work.glob(".media-patch-stage-*/.media-patch-*.tmp")]


def clean():
    assert not staging_files()
    assert not list(work.glob(".media-patch-stage-*"))


p = plan("main")
out = work / "patched.mov"
call(binary, "apply", p, out, decoded_frames=240 if full_decode else 26)
call(binary, "verify", p, out, decoded_frames=240 if full_decode else 26)
m, d, o = map(hashes, (master, donor, out))
assert len(m) == len(set(m)) == 240
assert len(d) == len(set(d)) == 24 and not (set(m) & set(d))
assert o == m[:72] + d + m[96:]
extra_indices = [0, 71, 72, 73, 94, 95, 96, 97, 239]
for i in extra_indices + random.Random(532).sample(range(1, 239), 12):
    assert seek(out, i) == o[i], i
v = probe(out, "v:0")
a = probe(out, "a:0")
t = probe(out, "d:0")
assert len(v) == 240 and all(int(x["pts"]) == 512*i and int(x["duration"]) == 512
                             for i, x in enumerate(v))
assert sum(int(item["size"]) for item in a) == 480000*6
source_t = probe(master, "d:0")
def time_base(path):
    data = call("ffprobe", "-v", "error", "-select_streams", "d:0", "-show_entries",
                "stream=time_base", "-of", "json", path)
    return Fraction(json.loads(data)["streams"][0]["time_base"])
assert len(t) == len(source_t) == 1 and int(t[0]["size"]) == int(source_t[0]["size"]) == 4
assert int(t[0]["duration"]) * time_base(out) == int(source_t[0]["duration"]) * time_base(master) == 10
assert [x["size"] for x in v[72:96]] == [x["size"] for x in probe(donor, "v:0")]
assert [x["size"] for x in v[72:96]] != [x["size"] for x in probe(master, "v:0")[72:96]]
for f in v+a+t:
    assert 36 <= int(f["pos"]) < int(f["pos"])+int(f["size"]) <= out.stat().st_size
for channel in (0, 1):
    channel_bytes = []
    for movie in (master, out):
        channel_bytes.append(call("ffmpeg", "-nostdin", "-v", "error", "-i", movie,
                                  "-map", "0:a:0", "-af", f"pan=mono|c0=c{channel}",
                                  "-c:a", "pcm_s24le", "-f", "s24le", "-"))
    assert len(channel_bytes[0]) == 480000*3 and channel_bytes[0] == channel_bytes[1]
    if channel == 0:
        left = channel_bytes[0]
    else:
        assert left != channel_bytes[0]
print("PASS full decoded frame map, 21 seeks, 480000 PCM frames per channel, sizes, timing and offsets")

for name, first, end, start in (("first",0,1,3),("last",239,240,23),("middle",125,126,10)):
    edge = plan(name, first, end, start)
    edge_out = work / f"{name}.mov"
    decoded = 240 if full_decode else (3 if name == "middle" else 2)
    call(binary, "apply", edge, edge_out, decoded_frames=decoded)
    call(binary, "verify", edge, edge_out, decoded_frames=decoded)
    assert seek(edge_out, first) == d[start]
    for adjacent in (first-1,end):
        if 0 <= adjacent < 240:
            assert seek(edge_out, adjacent) == m[adjacent]
print("PASS first, last and single-frame half-open replacements with donor offsets")

crossing = plan("crossing",109,132,1)
crossing_out = work / "crossing.mov"
call(binary,"apply",crossing,crossing_out)
assert hashes(crossing_out) == m[:109] + d[1:24] + m[132:]
print("PASS independent frame map across the parallel range boundary inside a donor insert")

call(binary,"verify",p,modified("bad-frame",out,int(v[72]["pos"])+1000),
     fails="compressed ProRes bytes differ at frame 72")
call(binary,"verify",p,modified("bad-frame-outside-seams",out,int(v[120]["pos"])+1000),
     fails="compressed ProRes bytes differ at frame 120")
for channel in (0,1):
    call(binary,"verify",p,modified(f"bad-channel-{channel}",out,int(a[0]["pos"])+channel*3),
         fails=f"PCM differs at sample 0, channel {channel}")
call(binary,"verify",p,modified("bad-timecode",out,int(t[0]["pos"])+3),
     fails="timecode differ")
link = find_from_end(out,b"tref")
call(binary,"verify",p,modified("broken-timecode-link",out,link+12,b"\x00\x00\x00\x02"),
     fails="expected linked")
print("PASS compressed frame, left and right PCM, timecode payload and link corruption controls")

truncated = work / "truncated.mov"
with truncated.open("xb") as file:
    file.write(master.read_bytes()[:-91])
call(binary,"inspect",truncated,fails="invalid top-level atom extent")
call(binary,"inspect",modified("unknown-atom",master,4,b"abcd"),fails="unsupported top-level atom")
call(binary,"inspect",modified("fragment",master,4,b"moof"),fails="This is a fragmented movie")
ref = find_from_end(master,b"url \x00\x00\x00\x01")
call(binary,"inspect",modified("external-ref",master,ref+7),fails="external or unsupported")
co = find_from_end(master,b"stco")
call(binary,"inspect",modified("outside-media",master,co+12,b"\xff"*4),fails="chunk outside mdat")
colr = find_from_end(donor,b"colrnclc")
incompatible = modified("incompatible-color",donor,colr+9)
call(binary,"plan",master,incompatible,72,96,0,fails="Set the color primaries to Rec.")
for first,end,start in ((72,72,0),(72,241,0),(72,97,0),(72,96,1)):
    call(binary,"plan",master,donor,first,end,start,fails="invalid half-open range")
call(binary,"plan",master,master,72,96,0,fails="alias")
alias = work / "alias.mov"
os.link(master,alias)
call(binary,"plan",master,alias,72,96,0,fails="alias")
call(binary,"apply",p,alias,fails="destination already exists")
sym = work / "symlink.mov"
sym.symlink_to(work / "absent")
call(binary,"apply",p,sym,fails="destination already exists")
call(binary,"apply",p,out,fails="destination already exists")
call(binary,"verify",p,master,fails="output aliases input")
stale = work / "changed-input.mov"
shutil.copyfile(donor,stale)
stale_plan = plan("stale", d=stale)
byte_to_damage = int(probe(stale,"v:0")[0]["pos"])+1000
displaced = work / "previous-input.mov"
stale.rename(displaced)
modified("changed-input",displaced,byte_to_damage)
missing = work / "no-publication.mov"
call(binary,"apply",stale_plan,missing,fails="stale")
stale_identity = work / "stale-digest.json"
saved_plan = p.read_text()
original_digest = sha256(master.read_bytes()).hexdigest()
assert original_digest in saved_plan
stale_identity.write_text(saved_plan.replace(original_digest,"0"*64,1))
call(binary,"apply",stale_identity,missing,fails="stale")
noncanonical = work / "edited-plan.json"
noncanonical.write_text(p.read_text().replace('"output_end":96','"output_end":97'))
call(binary,"apply",noncanonical,missing,fails="edited")
assert not missing.exists()
clean()
print("PASS malformed, truncated, external, out-of-bounds, incompatible, stale, alias and existing-file cases")

if "--native-only" in flags:
    print("NOT RUN: fault injection requires macOS and shared-test dependencies.")
    sys.exit(0)

shim = work / "faults.dylib"
flags = shlex.split(call("pkg-config","--cflags","--libs","libavcodec","libavutil").decode())
call("cc","-Wall","-Wextra","-dynamiclib",Path(__file__).with_name("faults.c"),"-o",shim,*flags)


def fault_env(name, **extra):
    return dict(os.environ,DYLD_INSERT_LIBRARIES=str(shim),PATCH_TEST_FAULT=name,**extra)


for name, message in (("enospc","No space left on device"),("zero","zero-byte write"),
                      ("corrupt","compressed ProRes bytes differ at frame 120")):
    kwargs = {"PATCH_TEST_CORRUPT_OFFSET":str(int(v[120]["pos"])+1000)} if name=="corrupt" else {}
    call(binary,"apply",p,missing,fails=message,env=fault_env(name,**kwargs))
    assert not missing.exists()
    clean()
native_indices = (0,120,71,72,95,96) if full_decode else (71,72,95,96)
for index in native_indices:
    call(binary,"apply",p,missing,fails=f"native decoded plane differs at frame {index}",
         env=fault_env("native-plane",PATCH_TEST_WORK=str(work),
                       PATCH_TEST_OUTPUT_BYTES=str(out.stat().st_size),
                       PATCH_TEST_NATIVE_PTS=str(v[index]["pts"])))
    assert not missing.exists()
    clean()
if not full_decode:
    call(binary,"apply",p,missing,decoded_frames=26,
         env=fault_env("native-plane",PATCH_TEST_WORK=str(work),
                       PATCH_TEST_OUTPUT_BYTES=str(out.stat().st_size),
                       PATCH_TEST_NATIVE_PTS=str(v[120]["pts"])))
    assert hashes(missing) == o
    missing.unlink()
    clean()
print(f"PASS {verification} native-plane rejection at {native_indices} after packet equality and completed copy")


def attribute_env(on_master=None, on_output=None):
    values = {"PATCH_TEST_MASTER_ATTRIBUTE":on_master,"PATCH_TEST_OUTPUT_ATTRIBUTE":on_output}
    return fault_env("attributes",PATCH_TEST_ATTRIBUTE_MASTER=str(master),
                     **{name:value for name,value in values.items() if value})


provenance = "com.apple.provenance"
for on_master, on_output in ((None,f"{provenance}=output"),(f"{provenance}=master",None),
                             (f"{provenance}=master",f"{provenance}=output")):
    env = attribute_env(on_master,on_output)
    call(binary,"apply",p,missing,env=env)
    call(binary,"verify",p,missing,env=env)
    assert hashes(missing) == o
    missing.unlink()
    clean()
for name in (f"{provenance}.other","com.apple.provenanc","com.apple.quarantine","com.example.note"):
    call(binary,"apply",p,missing,env=attribute_env(on_output=f"{name}=output"),
         fails=f"The output has an extra file attribute: {name}")
    assert not missing.exists()
    clean()
    for values in ((None,f"{name}=output"),(f"{name}=master",None),(f"{name}=master",f"{name}=output")):
        call(binary,"verify",p,out,env=attribute_env(*values),fails="A file attribute differs from the master")
plain = subprocess.run([str(binary),"apply",*option,p,missing],capture_output=True,text=True,timeout=120,
                       env=attribute_env(on_output="com.example.note=output"))
assert plain.returncode and "Reason: The output has an extra file attribute: com.example.note. Check" in plain.stderr, plain
assert not missing.exists()
clean()
print("PASS the macOS provenance attribute may differ, and every other attribute must match")
call(binary,"apply",p,missing,env=fault_env("short"))
call(binary,"verify",p,missing)
missing.unlink()
clean()


def stopped(name):
    process = subprocess.Popen([binary,"apply",*option,p,missing],env=fault_env(name),
                               stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    until = time.monotonic()+30
    try:
        while time.monotonic() < until:
            pid,status = os.waitpid(process.pid,os.WNOHANG | os.WUNTRACED)
            if pid:
                if os.WIFSTOPPED(status):
                    return process
                process.returncode=os.waitstatus_to_exitcode(status)
                raise AssertionError(process.communicate())
            time.sleep(0.01)
        raise AssertionError("child did not stop")
    except BaseException:
        if process.returncode is None:
            process.kill()
            process.communicate()
        raise


process = stopped("stop")
assert any(f.stat().st_size>0 for f in staging_files())
assert all(f.stat().st_mode & 0o077 == 0 for f in staging_files())
process.kill()
process.communicate(timeout=5)
assert process.returncode == -signal.SIGKILL and not missing.exists()
orphans = staging_files()
assert len(orphans) == 1
call(binary,"apply",p,missing)
call(binary,"verify",p,missing)
assert orphans[0].exists()
orphans[0].unlink()
if orphans[0].parent != work:
    orphans[0].parent.rmdir()
missing.unlink()
for termination in (signal.SIGINT, signal.SIGHUP, signal.SIGTERM):
    process = stopped("stop")
    process.send_signal(termination)
    process.send_signal(signal.SIGCONT)
    _, error = process.communicate(timeout=5)
    assert process.returncode == 130 and b"operation cancelled" in error and not missing.exists()
    clean()
call(binary,"apply",p,missing)
call(binary,"verify",p,missing)
missing.unlink()
process = stopped("race")
missing.write_bytes(b"another writer")
process.send_signal(signal.SIGCONT)
_, error = process.communicate(timeout=10)
assert process.returncode and b"publish without overwrite" in error
assert missing.read_bytes() == b"another writer"
clean()
print("PASS short/zero writes, injected ENOSPC, prepublish corruption, SIGKILL fresh retry, SIGINT/SIGHUP/SIGTERM cleanup, and publication race")
