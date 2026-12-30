# SPDX-License-Identifier: GPL-3.0-only
"""Exercise actual MOV input and output offsets above 4 GiB with bounded fixture allocation."""

import argparse
import json
from pathlib import Path
import struct

from qc_mov import atoms
from qc_raster import box, check_free, command, usage

OFFSET32 = 1 << 32
PACKET_LIMIT = 1 << 30
SAMPLE_WIDTH = 6
PCM_CHUNK_SAMPLES = 65536
SAMPLES = OFFSET32 // SAMPLE_WIDTH + 32768
PATCH_SAMPLE = OFFSET32 // SAMPLE_WIDTH + 512


def child(data, start, end, wanted):
    return next((lo,hi) for kind,lo,hi in atoms(data,start,end) if kind == wanted)


def make_large(template, path, *, oversized=False, bad_offset=False):
    data = template.read_bytes()
    tops = {kind:(start,end) for kind,start,end in atoms(data,0,len(data))}
    ftyp = box(b"ftyp",data[slice(*tops["ftyp"])])
    movie_start,movie_end = tops["moov"]
    pcm_start = len(ftyp)+16
    media_end = pcm_start + SAMPLES*SAMPLE_WIDTH
    pcm_offsets = [pcm_start+sample*SAMPLE_WIDTH for sample in range(0,SAMPLES,PCM_CHUNK_SAMPLES)]
    assert pcm_offsets[-1] > OFFSET32
    sample_data = []
    max_picture_pos = 0

    def rewrite(kind, start, end, track=""):
        nonlocal media_end, max_picture_pos
        payload = bytearray(data[start:end])
        if kind == "trak":
            lo,hi = child(data,start,end,"mdia")
            handler,_ = child(data,lo,hi,"hdlr")
            track = data[handler+8:handler+12].decode("ascii")
            assert track in ("soun","vide","tmcd"), track
        if kind in ("moov","trak","mdia","minf","stbl"):
            payload = b"".join(rewrite(*item,track) for item in atoms(data,start,end))
        elif kind == "mvhd":
            assert int.from_bytes(payload[12:16],"big") == 120000
            struct.pack_into(">I",payload,16,SAMPLES*5//2)
        elif kind in ("stco","stsz","stsc","stts","tkhd","mdhd") and track == "soun":
            if kind == "stco":
                offsets = struct.pack(f">{len(pcm_offsets)}Q",*pcm_offsets)
                return box(b"co64",struct.pack(">II",0,len(pcm_offsets))+offsets)
            if kind == "stsz":
                payload = struct.pack(">III",0,SAMPLE_WIDTH,SAMPLES)
            elif kind == "stsc":
                payload = struct.pack(">8I",0,2,1,PCM_CHUNK_SAMPLES,1,
                                      len(pcm_offsets),SAMPLES%PCM_CHUNK_SAMPLES,1)
            elif kind == "stts":
                payload = struct.pack(">IIII",0,1,SAMPLES,1)
            elif kind == "tkhd":
                struct.pack_into(">I",payload,20,SAMPLES*5//2)
            elif kind == "mdhd":
                assert int.from_bytes(payload[12:16],"big") == 48000
                struct.pack_into(">I",payload,16,SAMPLES)
        elif kind == "stco":
            # The template has one picture per chunk and one timecode chunk.
            offsets = [x[0] for x in struct.iter_unpack(">I",payload[8:])]
            out = []
            for i,offset in enumerate(offsets):
                size = struct.unpack_from(">I",data,offset)[0] if track == "vide" else 4
                out.append(1 << 63 if bad_offset and track == "vide" and i == 0 else media_end)
                sample_data.append((media_end,data[offset:offset+size]))
                if track == "vide":
                    max_picture_pos = media_end
                media_end += PACKET_LIMIT+1 if oversized and track == "vide" and i == 0 else size
            return box(b"co64",struct.pack(">II",0,len(out))+b"".join(struct.pack(">Q",x) for x in out))
        elif kind == "stsz" and track == "vide" and oversized:
            assert int.from_bytes(payload[4:8],"big") == 0
            struct.pack_into(">I",payload,12,PACKET_LIMIT+1)
        return box(kind.encode("ascii"),payload)

    metadata = rewrite("moov",movie_start,movie_end)
    assert max_picture_pos > OFFSET32
    with path.open("xb") as stream:
        stream.write(ftyp)
        stream.write(struct.pack(">I4sQ",1,b"mdat",media_end-len(ftyp)))
        for offset,payload in sample_data:
            stream.seek(offset)
            stream.write(payload)
        stream.seek(media_end)
        stream.write(metadata)
    return usage(path)


def field_at_end(path, expected):
    with path.open("rb") as stream:
        size,kind = struct.unpack(">I4s",stream.read(8))
        assert (size,kind) == (20,b"ftyp")
        stream.seek(size)
        head,kind,extent = struct.unpack(">I4sQ",stream.read(16))
        assert (head,kind) == (1,b"mdat") and extent > OFFSET32
        stream.seek(size+extent)
        data = stream.read(256*1024)
        assert not stream.read(1)
        movie = child(data,0,len(data),"moov")
        sizes = []
        for kind,start,end in atoms(data,*movie):
            if kind != "trak":
                continue
            media = child(data,start,end,"mdia")
            handler,_ = child(data,*media,"hdlr")
            if data[handler+8:handler+12] != b"vide":
                continue
            table = child(data,*child(data,*media,"minf"),"stbl")
            offsets,limit = child(data,*table,"co64")
            positions = [x[0] for x in struct.iter_unpack(">Q",data[offsets+8:limit])]
            assert all(pos > OFFSET32 for pos in positions), positions
            for pos in positions:
                stream.seek(pos)
                sizes.append(struct.unpack(">I",stream.read(4))[0])
        assert sizes == expected, sizes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("binary","template","donor","wav","work"):
        parser.add_argument(name,type=Path)
    options = parser.parse_args()
    binary,template,donor,wav,work = (getattr(options,name).resolve() for name in
                                       ("binary","template","donor","wav","work"))
    work.mkdir()
    check_free(work,OFFSET32+16*1024**2)
    master = work/"master.mov"
    data = {"master":make_large(template,master)}
    oversized = work/"oversized-packet.mov"
    data["oversized_control"] = make_large(template,oversized,oversized=True)
    invalid_offset = work/"co64-outside-file.mov"
    data["invalid_offset_control"] = make_large(template,invalid_offset,bad_offset=True)
    reply = json.loads(command(binary,"--json","describe",invalid_offset,status=3)[0])
    assert "chunk outside mdat" in reply["message"],reply
    metadata = work/"oversized-metadata.mov"
    with template.open("rb") as stream:
        ftyp = stream.read(20)
    with metadata.open("xb") as stream:
        length = (256 << 20)+1
        stream.write(ftyp+struct.pack(">I4s",length,b"moov"))
        stream.truncate(len(ftyp)+length)
    reply = json.loads(command(binary,"--json","describe",metadata,status=3)[0])
    assert "metadata size limit" in reply["message"],reply
    refusal = json.loads(command(binary,"--json","describe",oversized,status=3)[0])
    assert "invalid ProRes sample extent" in refusal["message"],refusal
    edits = work/"fixes.json"
    edits.write_text(json.dumps([
        dict(kind="picture",donor=str(donor),first=1,end=3,donor_first=1),
        dict(kind="audio",donor=str(wav),at_sample=PATCH_SAMPLE,donor_first=12,samples=48,map="1.2=1.1")
    ]))
    plan = work/"plan.json"
    text,data["plan"] = command(binary,"plan-many",master,edits,time_child=True)
    plan.write_bytes(text)
    output = work/"output.mov"
    response = json.loads(command(binary,"--json","apply","--dry-run",plan,output)[0])["result"]
    assert response["output_bytes"] > OFFSET32 and not output.exists(), response
    check_free(work,response["output_bytes"])
    response,data["apply_full"] = command(binary,"--json","apply","--full-decode",plan,output,time_child=True)
    assert json.loads(response)["result"]["media_verified"]
    response,data["verify_full"] = command(binary,"--json","verify","--full-decode",plan,output,time_child=True)
    assert json.loads(response)["result"]["media_verified"]
    data["output"] = usage(output)
    def packets(path):
        raw = command("ffprobe","-v","error","-select_streams","v:0","-show_packets","-show_data_hash","sha256",
                      "-show_entries","packet=size,data_hash","-of","json",path)[0]
        return json.loads(raw)["packets"]

    expected = packets(template)
    expected[1:3] = packets(donor)[1:3]
    assert packets(output) == expected
    field_at_end(output,[int(packet["size"]) for packet in expected])
    with output.open("rb") as stream:
        stream.seek(36+PATCH_SAMPLE*SAMPLE_WIDTH)
        assert stream.read(48*SAMPLE_WIDTH) == bytes((0,0,0,1,2,3))*48
    (work/"metrics.json").write_text(json.dumps(data,indent=2))
    print("PASS co64 picture offsets and selected PCM beyond 4 GiB; invalid extents, oversized picture and metadata refused",flush=True)


if __name__ == "__main__":
    main()
