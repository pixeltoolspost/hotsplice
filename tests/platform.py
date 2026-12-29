# SPDX-License-Identifier: GPL-3.0-only
"""Standalone CLI qualification on a native filesystem, with no FFmpeg executable."""
from pathlib import Path
from hashlib import sha256
import os
import json
import shutil
import struct
import subprocess
import sys

binary, fixtures, work = (Path(arg).resolve() for arg in sys.argv[1:4])
work.mkdir()
master, donor = work / "Mástér render.mov", work / "Dónor render.mov"
for name, target in (("master.mov", master), ("donor.mov", donor)):
    shutil.copyfile(fixtures / name, target)
expected = (fixtures / "acceptance-final/patched.mov").read_bytes()
env = os.environ.copy()
for key in ("DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH", "LD_LIBRARY_PATH", "PATH"):
    env.pop(key, None)

def command(*args):
    return [str(binary), "--verbose", *map(str, args)]

def snapshot(path):
    info = path.stat()
    digest = sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.digest(), info.st_size, info.st_mtime_ns

def call(*args, fails=None, reports=None, **kw):
    result = subprocess.run(command(*args), env=env, capture_output=True, timeout=120, **kw)
    diagnostic = result.stderr.decode(errors="replace")
    if fails is None:
        assert result.returncode == 0, (args, diagnostic)
    else:
        assert result.returncode == 1 and fails in diagnostic, (args, result.returncode, diagnostic)
    if reports is not None:
        assert reports in diagnostic, (args, diagnostic)
    return result.stdout

def prepare_inputs():
    if sys.platform.startswith("linux"):
        os.setxattr(master, "user.media-patch.qc", bytes([0, 255, 1, 10]))
        os.setxattr(master, "user.media-patch.empty", b"")
    alias = work / "master-hardlink.mov"
    os.link(master, alias)
    call("plan", master, alias, 0, 1, 0, fails="master and donor alias")
    if os.name != "nt":
        link = work / "linked.mov"
        link.symlink_to(master)
        call("inspect", link, fails="open")
    print("PASS UTF-8 input paths and hard-link alias refusal")
    p = work / "patch.json"
    p.write_bytes(call("plan", master, donor, 72, 96, 0))
    return p

def packet_offset(data, frame):
    def boxes(first, last):
        while first < last:
            length, tag = struct.unpack_from(">I4s", data, first)
            header = 8
            if length == 1:
                length, = struct.unpack_from(">Q", data, first+8)
                header = 16
            assert header <= length <= last-first
            yield tag, first+header, first+length
            first += length

    def child(span, tag):
        return next((start,end) for kind,start,end in boxes(*span) if kind == tag)

    movie = child((0,len(data)), b"moov")
    for kind, start, end in boxes(*movie):
        if kind == b"trak":
            media = child((start,end), b"mdia")
            handler,_ = child(media, b"hdlr")
            if data[handler+8:handler+12] == b"vide":
                break
    table = child(child(media,b"minf"),b"stbl")
    offsets,end = child(table,b"co64")
    chunks = [value[0] for value in struct.iter_unpack(">Q", data[offsets+8:end])]
    sample_sizes,end = child(table,b"stsz")
    sizes = [value[0] for value in struct.iter_unpack(">I", data[sample_sizes+12:end])]
    runs,end = child(table,b"stsc")
    layout = list(struct.iter_unpack(">III", data[runs+8:end]))
    sample = 0
    queue = iter(layout)
    first, count, _ = next(queue)
    pending = next(queue,None)
    for i, offset in enumerate(chunks,first):
        if pending and pending[0] == i:
            _, count, _ = pending
            pending = next(queue,None)
        if sample <= frame < sample+count:
            return offset+sum(sizes[sample:frame])
        sample += count
    raise AssertionError("target packet not found")

source_snapshots = {path: snapshot(path) for path in (master, donor)}
p = prepare_inputs()
default = work / "séam output.mov"
full = work / "fúll output.mov"
for option, path, mode, frames in (([],default,"seam-decode",26),
                                    (["--full-decode"],full,"full-decode",240)):
    report = f"verification={mode} decoded_frames={frames}"
    options = {"umask":0o027} if os.name != "nt" else {}
    call("apply", *option, p, path, reports=report, **options)
    call("verify", *option, p, path, reports=report)
    assert path.read_bytes() == expected
    if os.name != "nt":
        assert path.stat().st_mode & 0o777 == 0o640
    print(f"PASS {mode} exact output, reported coverage and verification")

if sys.platform.startswith("linux"):
    key = "user.media-patch.qc"
    assert sorted(os.listxattr(master)) == sorted(os.listxattr(default))
    assert all(os.getxattr(master,name) == os.getxattr(full,name) == os.getxattr(default,name)
               for name in os.listxattr(master))
    os.setxattr(default,key,b"wrong")
    call("verify",p,default,fails=key)
    structured=subprocess.run(command("--json","verify",p,default),env=env,capture_output=True,timeout=120)
    receipt=json.loads(structured.stdout)
    assert structured.returncode==receipt["status"]==5
    assert receipt["result"]["media_verified"] and not receipt["result"]["extended_attributes_verified"]
    assert not receipt["result"]["native_file_flags_verified"]
    assert key in receipt["result"]["file_attribute_difference"]
    os.setxattr(default,key,os.getxattr(master,key))
    call("verify",p,default)
    print("PASS Linux native extended attributes, including zero-length value and tamper refusal")

    # Linux stores access ACLs as an xattr. A mask compatible with the normal
    # output mode must survive, and a conflicting mask must fail publication.
    acl_master = work / "master with ACL.mov"
    shutil.copy2(master, acl_master)
    entries = [(1,6,0xffffffff),(2,4,os.getuid()+1),(4,4,0xffffffff),
               (16,4,0xffffffff),(32,0,0xffffffff)]
    acl = struct.pack("<I",2) + b"".join(struct.pack("<HHI",*entry) for entry in entries)
    os.setxattr(acl_master, "system.posix_acl_access", acl)
    acl_plan, acl_output = work / "acl.json", work / "output with ACL.mov"
    acl_plan.write_bytes(call("plan",acl_master,donor,72,96,0))
    call("apply",acl_plan,acl_output,umask=0o027)
    call("verify",acl_plan,acl_output)
    assert os.getxattr(acl_output,"system.posix_acl_access") == acl
    assert acl_output.stat().st_mode & 0o777 == 0o640
    conflict = work / "acl conflict.mov"
    call("apply",acl_plan,conflict,umask=0o077,fails="access ACL conflicts")
    assert not conflict.exists() and not list(work.glob(".media-patch-*.tmp"))
    assert not list(work.glob(".media-patch-stage-*"))
    print("PASS Linux ACL preservation and fail-closed conflict with normal permissions")

corrupt=work / "corrupt outside seams.mov"
data=bytearray(default.read_bytes())
offset=packet_offset(data,120)+1000
data[offset] ^= 1
with corrupt.open("xb") as stream:
    stream.write(data)
shutil.copystat(default,corrupt)
for option in ([],["--full-decode"]):
    call("verify",*option,p,corrupt,fails="compressed ProRes bytes differ at frame 120")
print("PASS compressed-packet corruption outside seams refused by both modes")

occupied=work / "occupied.mov"
shutil.copyfile(default,occupied)
existing_snapshot=snapshot(occupied)
call("apply",p,occupied,fails="destination already exists")
assert snapshot(occupied) == existing_snapshot
for source in source_snapshots:
    call("apply",p,source,fails="destination already exists")
if os.name != "nt":
    dangling=work / "dangling.mov"
    target=work / "absent.mov"
    dangling.symlink_to(target)
    call("apply",p,dangling,fails="destination already exists")
    assert dangling.is_symlink() and not target.exists()

race = work / "shared name.mov"
children = [subprocess.Popen(command("apply",p,race),env=env,
                             stdout=subprocess.PIPE,stderr=subprocess.PIPE) for _ in range(2)]
for process in children:
    process.communicate(timeout=120)
assert sorted(c.returncode for c in children) == [0,1]
assert race.read_bytes() == expected
assert not list(work.glob(".media-patch-*.tmp"))
assert not list(work.glob(".media-patch-stage-*"))
print("PASS existing destination, concurrent publication, and temporary cleanup")

assert all(snapshot(path)==before for path,before in source_snapshots.items())
print("PASS master and donor bytes, sizes and mtimes unchanged after apply and refusal")

displaced=work / "previous master.mov"
master.rename(displaced)
with master.open("xb") as replacement:
    replacement.write(displaced.read_bytes()+struct.pack(">I4s",8,b"free"))
stale=work / "stale.mov"
call("apply",p,stale,fails="stale")
assert not stale.exists()
print("PASS stale input refusal before publication")
