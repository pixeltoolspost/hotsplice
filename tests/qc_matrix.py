# SPDX-License-Identifier: GPL-3.0-only
"""Collect the retained qualification fixtures and optionally produce multi-fix comparators."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import subprocess


def edit(donor, first, length, channel, source_channel, source_first=0, track=1, source_track=1, fade=0):
    return dict(donor=str(donor), first=first, end=first+length, channel=channel,
                source_channel=source_channel, source_first=source_first, track=track,
                source_track=source_track, fade=fade)


def saved(path):
    plan = json.loads(path.read_text())
    if plan["version"] != 4:
        return (plan["master"]["path"],
                [dict(donor=plan["donor"]["path"], first=plan["first"], end=plan["end"],
                      source_first=plan["donor_first"])], [])
    picture, audio = [], []
    for fix in plan["edits"]:
        donor = fix["donor"]["path"]
        if fix["kind"] == "picture":
            picture.append(dict(donor=donor, first=fix["first"], end=fix["end"], source_first=fix["donor_first"]))
        else:
            for track in fix["tracks"]:
                for route in track["routes"]:
                    audio.append(edit(donor, track["first_sample"],
                                      track["end_sample_exclusive"]-track["first_sample"],
                                      route["master_channel"], route["donor_channel"], track["donor_first_sample"],
                                      track["master_track"], route["donor_track"]))
    return plan["master"]["path"], picture, audio


def case(name, source, output, picture=(), audio=(), origin="synthetic", native_export=False, operation=None):
    for path in (source, output, *(fix["donor"] for fix in [*picture, *audio])):
        if not Path(path).is_file():
            raise FileNotFoundError(f"{name}: {path}")
    return dict(name=name, source=origin, master=str(source), output=str(output),
                operation=operation or ("picture" if picture else "audio"),
                picture=list(picture), audio=list(audio), native_export=native_export)


def qualification_matrix(root):
    result = []

    def add_plan(group, folder, plan, output, origin="synthetic", native_export=False, operation=None):
        source, picture, audio = saved(folder / plan)
        result.append(case(f"{group}/{Path(output).stem}", source, folder/output, picture, audio,
                           origin, native_export, operation))

    for directory in sorted((root/"broadcast-fixtures").iterdir()):
        name = directory.name
        add_plan("prores-profile", root/"broadcast-verified", name+".json", name+".mov", native_export=True)
    for plan in sorted((root/"timing").glob("*.json")):
        if plan.name != "sha256.json":
            add_plan("timing", plan.parent, plan.name, plan.with_suffix(".mov").name, operation="picture-direct")
    for group, paths in (
        ("dnx", [p for p in (root/"dnx").glob("*.json") if (p.parent/(p.stem+"-full.mov")).is_file()]),
        ("cineform", [p for p in (root/"cineform").glob("*.json") if (p.parent/(p.stem+"-full.mov")).is_file()]),
        ("pcm-retained", sorted((root/"pcm-passthrough").glob("*.json"))),
    ):
        for plan in sorted(paths):
            add_plan(group, plan.parent, plan.name, plan.stem+"-full.mov",
                     native_export=group=="cineform" or plan.stem in ("1272-24","1235-24"))
    for plan in sorted((root/"metadata").glob("*.json")):
        if (plan.parent/(plan.stem+"-output.mov")).is_file():
            add_plan("metadata", plan.parent, plan.name, plan.stem+"-output.mov", native_export=True)
    for plan in sorted((root/"prores-committed").glob("*.json")):
        _, picture, _ = saved(plan)
        source, _, _ = saved(plan)
        labels = [str(source), *(edit["donor"] for edit in picture)]
        origin = ("stored encoder export" if any("/resolve-masters-" in label or
                   "/real-masters-" in label for label in labels) else "synthetic")
        add_plan("prores-input", plan.parent, plan.name, plan.with_suffix(".mov").name, origin, True)
    proof = root/"receipt-check-proof"
    for plan in ("plan", "dnxhd", "dnxhr", "cineform", "cineform-trimmed"):
        add_plan("several-fixes", proof, plan+".json", ("traced" if plan=="plan" else plan)+".mov",
                 native_export=True, operation="multi-plan")
    source, picture, audio = saved(proof/"plan.json")
    result.append(case("several-fixes/direct", source, proof/"direct.mov", picture, audio,
                       native_export=True, operation="multi-direct"))
    result.append(case("several-fixes/audio-only", proof/"ndf.mov", proof/"audio-only.mov",
                       audio=[edit(proof/"audio.wav",2000,20,2,1,4),edit(proof/"audio.wav",2000,20,1,1,12)],
                       native_export=True, operation="multi-audio"))
    for fade in (0, 16):
        result.append(case(f"pcm-single/single-channel-fade-{fade}", proof/"ndf.mov",
                           proof/("new-2.mov" if fade else "new-0.mov"),
                           audio=[edit(proof/"audio.wav",2000,128,2,1,12,fade=fade)], native_export=True,
                           operation="fade" if fade else "audio"))
    folder = root/"audio"
    for output in sorted(folder.glob("*-output.mov")):
        label = output.name.removesuffix("-output.mov")
        spec = re.fullmatch(r"(\d+)-(?:s(?:16|24|32)|f32)(?:le|be)",label)
        if not spec:
            continue
        channels = int(spec[1])
        first, count = (7,2) if channels == 16 else (32,1) if channels == 32 else (1,channels)
        result.append(case(f"pcm-matrix/{label}", folder/(label+"-source.mov"), output,
                           audio=[edit(folder/(label+"-donor.mov"),17,31,first+i,1+i,3)
                                  for i in range(count)]))
    for count in (1,2,6):
        result.append(case(f"pcm-single/whole-{count}",folder/f"{count}-s24le-source.mov",folder/f"whole-{count}.mov",
                           audio=[edit(folder/f"{count}-s24le-donor.mov",0,125,i,i) for i in range(1,count+1)]))
    for label, donor in (("fractional","donor.wav"),("extensible","extensible.wav"),("named","named.wav"),
                         ("RF64","donor-RF64.wav"),("BW64","donor-BW64.wav")):
        result.append(case(f"pcm-single/{label}",folder/"fractional-source.mov",folder/(label+"-output.mov"),
                           audio=[edit(folder/donor,1602,31,2,1)]))
    for frame, sample in [(2,3203),(3,4805),(4,6406)]:
        result.append(case(f"pcm-single/fractional-{frame}",folder/"fractional-source.mov",
                           folder/f"fractional-frame-{frame}.mov",audio=[edit(folder/"donor.wav",sample,31,2,1)]))
    for label, start in (("inside",25),("outside",2100)):
        result.append(case(f"pcm-single/bwf-{label}",folder/"short-clock-master.mov",folder/f"bwf-{label}.mov",
                           audio=[edit(folder/f"bwf-{label}.wav",start,31,2,1)]))
    for rate in (44100,96000):
        label = f"rate-{rate}"
        result.append(case(f"pcm-single/{label}",folder/(label+"-master.mov"),folder/(label+"-output.mov"),
                           audio=[edit(folder/(label+"-donor.mov"),3,31,i,i) for i in (1,2)]))
    for label, track in (("multitrack",2),("8-tracks",8),("16-tracks",16)):
        result.append(case(f"pcm-single/{label}",folder/(label+".mov"),folder/(label+"-output.mov"),
                           audio=[edit(folder/"donor.wav",7,31,1,2,track=track)]))
    return result


def command(*args):
    reply=subprocess.run(args,capture_output=True,text=True,timeout=180)
    if reply.returncode:
        raise ValueError(f"{args}: {reply.stderr} {reply.stdout}")
    return reply.stdout


def several(row, binary, outputs):
    name = "generated/" + row["name"]
    basename = row["name"].replace("/", "-")
    if shutil.disk_usage(outputs).free < 40 * (1 << 30):
        raise OSError("Free space fell below 40 GiB before writing a QC output")
    source = row["master"]
    if row["picture"]:
        picture = row["picture"][0]
        # Choose two non-adjacent targets where possible. The only two-frame
        # master layouts still support two adjacent independent repair ranges.
        count = json.loads(command(binary,"--json","inspect",source))["result"]["frames"]
        if count < 2:
            raise ValueError(f"{name}: two distinct targets require two displayed frames")
        targets = [0,count-1]
        fixes = [dict(kind="picture",donor=picture["donor"],first=i,end=i+1,donor_first=picture["source_first"])
                 for i in targets]
    else:
        audio = row["audio"][0]
        mapping = f"{audio['track']}.{audio['channel']}={audio['source_track']}.{audio['source_channel']}"
        fixes = [dict(kind="audio",donor=audio["donor"],at_sample=first,donor_first=audio["source_first"]+offset,
                      samples=9,map=mapping) for offset, first in [(0,17),(10,63)]]
    manifest, plan, output = (outputs/(basename+suffix) for suffix in ("-list.json",".json",".mov"))
    manifest.write_text(json.dumps(fixes))
    plan.write_text(command(binary,"plan-many",source,manifest))
    command(binary,"apply","--full-decode",plan,output)
    command(binary,"verify",plan,output)
    original,picture,audio = saved(plan)
    print("MADE",name,flush=True)
    return case(name,original,output,picture,audio,row["source"],row["native_export"],"generated-multi-plan")


def negative_controls(root):
    folder = root/"metadata"
    source, picture, _ = saved(folder/"hdr.json")
    result = []
    for material in ("colour","metadata","clock"):
        item = case(f"control/{material}",source,folder/f"altered-output-{material}.mov",picture,
                    operation="negative-control")
        item["expected_findings"] = ["atoms: Retained MOV atom payloads differ"]
        result.append(item)
    folder = root/"receipt-check-proof"
    source,picture,audio = saved(folder/"plan.json")
    item = case("control/pcm-corruption",source,folder/"bad-result.mov",picture,audio,
                operation="negative-control")
    item["expected_findings"] = ["ffprobe: PCM track"]
    result.append(item)
    item = case("control/absent-pcm-track",source,source,
                audio=[audio[0] | {"track": 99}],operation="negative-control")
    item["expected_findings"] = ["ffprobe: PCM plan targets an absent track"]
    return result+[item]


def batch_qualification(root, binary, output_dir):
    prores = root/"broadcast-fixtures/2997-df-interlaced"
    dnx = root/"dnx"
    cineform = root/"cineform"
    catalog = [
        ("prores",prores/"master.mov",prores/"patch.mov",5),
        ("dnx",dnx/"1272-24-master.mov",dnx/"1272-24-fix.mov",1),
        ("cineform",cineform/"master.mov",cineform/"fix.mov",3),
    ]
    rows, cases = [], []
    for label, master, donor, count in catalog:
        outfile = output_dir/f"batch-{label}.mov"
        rows.append(dict(master=str(master),patch=str(donor),at="1",output=str(outfile)))
        cases.append((label,master,donor,outfile,count))
    job = output_dir/"batch-list.json"
    job.write_text(json.dumps(rows))
    command(binary,"batch","--full-decode",job)
    return [case(f"batch/{label}",master,outfile,
                 [dict(donor=str(donor),first=1,end=1+count,source_first=0)],operation="batch")
            for label,master,donor,outfile,count in cases]


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qualification_evidence",type=Path)
    parser.add_argument("matrix",type=Path)
    parser.add_argument("--with-controls",action="store_true")
    parser.add_argument("--generate-many",nargs=2,type=Path,metavar=("HOT_SPLICE","NEW_OUTPUT_DIRECTORY"))
    args=parser.parse_args()
    cases=qualification_matrix(args.qualification_evidence.resolve())
    if args.generate_many:
        binary, outputs = (path.resolve() for path in args.generate_many)
        outputs.mkdir()
        groups=("prores-profile/","timing/","pcm-matrix/","metadata/")
        selected=[row for row in cases if row["name"].startswith(groups) or
                  re.match(r"^dnx/\d{4}-(24|25|24000_1001|30000_1001)-full$",row["name"]) or
                  row["name"] in ("cineform/middle-full","cineform/trimmed-master-full")]
        with ThreadPoolExecutor(max_workers=2) as executor:
            cases.extend(executor.map(lambda row: several(row,binary,outputs),selected))
        cases.extend(batch_qualification(args.qualification_evidence.resolve(),binary,outputs))
    if args.with_controls:
        cases.extend(negative_controls(args.qualification_evidence.resolve()))
    with args.matrix.open("x") as handle:
        json.dump(cases,handle,indent=2)


if __name__ == "__main__":
    main()
