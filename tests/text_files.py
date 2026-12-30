# SPDX-License-Identifier: GPL-3.0-only
"""Plans, fix lists and batch lists saved by different shells, and text in a real Windows console.

text_files.py BINARY MASTER DONOR NEW_WORK_DIRECTORY
"""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

binary, master_source, donor_source, work = (Path(value).resolve() for value in sys.argv[1:5])
work.mkdir()
media = work / "R\u00e9el \U0001f3ac 1"
media.mkdir()
master, donor = media / "master.mov", media / "donor.mov"
shutil.copy2(master_source, master)
shutil.copy2(donor_source, donor)


def call(*arguments, code=0):
    result = subprocess.run([str(binary), *map(str, arguments)], capture_output=True, timeout=300)
    assert result.returncode == code, (arguments, result.returncode, result.stdout[-500:], result.stderr[-500:])
    return result


def ascii_form(text):
    return re.sub(r"[^\x00-\x7f]", lambda found: json.dumps(found[0])[1:-1], text)


def encodings(text):
    """Every form the readers accept."""
    yield "utf8", text.encode()
    yield "utf8-bom", b"\xef\xbb\xbf" + text.encode()
    yield "utf16-le", b"\xff\xfe" + text.replace("\n", "\r\n").encode("utf-16-le")
    yield "utf16-be", b"\xfe\xff" + text.encode("utf-16-be")
    yield "escaped", ascii_form(text).encode()


def refused(name, data, *command):
    path, output = work / f"{name}.json", work / f"{name}.mov"
    path.write_bytes(data)
    result = subprocess.run([str(binary), *command, *([str(master)] if command[0] == "splice-many" else []), str(path),
                             *([str(output)] if command[0] != "batch" else [])], capture_output=True, timeout=300)
    assert result.returncode and result.stderr.strip() and not output.exists(), (name, result)


raw = call("plan", master, donor, 2, 5, 0).stdout.decode()
plan = json.loads(call("plan", master, donor, 2, 5, 0, "--json").stdout)["plan_text"]
assert raw.strip() in (plan, ascii_form(plan)), "the printed plan is the plan"
assert str(media.name) in plan
finished = None
for name, data in encodings(plan + "\n"):
    path, output = work / f"plan-{name}.json", work / f"plan-{name}.mov"
    path.write_bytes(data)
    call("apply", path, output)
    call("verify", path, output)
    finished = finished or output.read_bytes()
    assert output.read_bytes() == finished, name

wide = plan.encode("utf-16-le")
edited = plan.replace('"first":2', '"first":1')
assert edited != plan
for name, data in {"odd": b"\xff\xfe" + wide + b"\n", "surrogate": b"\xff\xfe" + wide + b"\x00\xd8", "only-bom": b"\xff\xfe",
                   "no-bom": wide, "edited": b"\xff\xfe" + edited.encode("utf-16-le"), "edited-escaped": ascii_form(edited).encode(),
                   "upper-escape": ascii_form(plan).replace("\\u00e9", "\\u00E9").encode(), "two-boms": b"\xff\xfe\xff\xfe" + wide,
                   "nul": b"\xff\xfe" + wide + b"\x00\x00", "spaced": b"\xff\xfe" + plan.replace(",", ", ", 1).encode("utf-16-le"),
                   "long": b"\xff\xfe" + (plan + " " * 65536).encode("utf-16-le")}.items():
    refused("bad-" + name, data, "apply")

duplicate_plan = work / "duplicate-plan.json"
duplicate_plan.write_text(plan.replace('"first":2', r'"first":2,"\u0066irst":2', 1), encoding="utf-8")
for operation in ("apply", "verify"):
    result = call("--json", operation, duplicate_plan, work / "duplicate-plan.mov", code=3)
    assert "duplicate JSON field 'first'" in json.loads(result.stdout)["message"]
assert not (work / "duplicate-plan.mov").exists()

fixes = json.dumps([{"kind": "picture", "donor": str(donor), "first": first, "end": first + 1, "donor_first": 0}
                    for first in (2, 5)], ensure_ascii=False)
batch = json.dumps([{"master": str(master), "patch": str(donor), "at": "2", "output": "OUTPUT"}], ensure_ascii=False)
for name, data in encodings(fixes):
    path, output = work / f"fixes-{name}.json", work / f"fixes-{name}.mov"
    path.write_bytes(data)
    many = json.loads(call("plan-many", master, path, "--json").stdout)["plan_text"]
    (work / f"many-{name}.json").write_bytes(b"\xff\xfe" + many.encode("utf-16-le"))
    call("apply", work / f"many-{name}.json", output)
    output = work / f"batch-{name}.mov"
    path = work / f"batch-{name}.json"
    path.write_bytes(dict(encodings(batch.replace('"OUTPUT"', json.dumps(str(output), ensure_ascii=False))))[name])
    call("batch", path)
    assert output.exists(), name
refused("bad-fixes", b"\xff\xfe" + fixes.encode("utf-16-le") + b"]", "splice-many")
refused("bad-batch", b"\xff\xfe" + batch.encode("utf-16-le") + b"\x00\xdc", "batch")

# Validate the whole batch before running even the first, unambiguous job.
for name, key in (("literal", '"at"'), ("escaped", r'"\u0061t"')):
    before, after = (work / f"duplicate-{name}-{part}.mov" for part in ("first", "second"))
    first = batch[1:-1].replace('"OUTPUT"', json.dumps(str(before)))
    second = first.replace(json.dumps(str(before)), json.dumps(str(after)))
    duplicate = second.replace('"at": "2"', f'"at": "2", {key}: "5"')
    path = work / f"duplicate-{name}.json"
    text = f"[{first}, {duplicate}]"
    path.write_bytes(text.encode() if name == "literal" else b"\xff\xfe" + text.encode("utf-16-le"))
    result = call("--json", "batch", path, code=2)
    assert "duplicate JSON field" in json.loads(result.stdout)["message"]
    assert not before.exists() and not after.exists()

# Only standard JSON is read, so the duplicate check sees every field the parser does.
nonstandard = {
    "single-duplicate": ('"KEY": VALUE', "\"KEY\": VALUE, 'KEY': OTHER"),
    "single-first": ('"KEY": VALUE', "'KEY': OTHER, \"KEY\": VALUE"),
    "single-key": ('"KEY"', "'KEY'"), "bare-key": ('"KEY"', "KEY"), "comment": ('"KEY"', '/* note */ "KEY"'),
    "line-comment": ('"KEY"', '// note\n"KEY"'), "trailing-field": ("}", ",}"), "trailing-item": ("]", ",]"),
    "vertical-tab": ('"KEY"', '\v"KEY"'), "no-break-space": ('"KEY"', '\u00a0"KEY"'), "missing-comma": (", ", " "),
    "second-list": ("]", "] []")}
values = {"single-value": "'2'", "nan": "NaN", "infinity": "Infinity", "minus-infinity": "-Infinity", "leading-zero": "02",
          "plus": "+2", "bare-point": "2.", "hex": "0x2", "capital": "True", "undefined": "undefined"}
nonstandard |= {name: ("VALUE", value) for name, value in values.items()}
target = work / "nonstandard.mov"
job = batch.replace('"OUTPUT"', json.dumps(str(target)))
for kind, text, key, value, other in (("batch", job, "at", '"2"', '"5"'), ("fixes", fixes, "first", "2", "4")):
    for name, (old, new) in nonstandard.items():
        old, new = (part.replace("KEY", key).replace("VALUE", value).replace("OTHER", other)
                    for part in (old, new))
        if name in values:
            old, new = f'"{key}": {value}', f'"{key}": {new}'
        assert text.count(old), (kind, name)
        path = work / f"nonstandard-{kind}-{name}.json"
        path.write_text(text.replace(old, new, 1), encoding="utf-8")
        result = subprocess.run([str(binary), "--json", *(["batch", str(path)] if kind == "batch" else
                                 ["splice-many", str(master), str(path), str(target)])], capture_output=True, timeout=300)
        assert result.returncode in (2, 3) and not target.exists(), (kind, name, result)
    # Spacing and escapes that standard JSON allows, including the layout Windows PowerShell writes.
    standard = json.dumps(json.loads(text), indent=4, ensure_ascii=False).replace("\n", "\r\n").replace(": ", ":  \t")
    standard = standard.replace(f'"{key}"', f'"\\u{ord(key[0]):04X}{key[1:]}"').replace("/", r"\/")
    path = work / f"standard-{kind}.json"
    path.write_bytes(b"\xff\xfe" + (standard + "\r\n").encode("utf-16-le"))
    call(*(("batch", path) if kind == "batch" else ("splice-many", master, path, target)))
    assert target.exists()
    target.unlink()

if os.name == "nt":
    # The commands in the guides, typed in each shell.
    for shell, start in (("powershell", ["powershell.exe", "-NoProfile", "-Command"]), ("cmd", None)):
        saved, output = work / f"{shell}.json", work / f"{shell}.mov"
        line = f'"{binary}" plan "{master}" "{donor}" 2 5 0 > "{saved}"'
        subprocess.run([*start, "& " + line.replace('"', "'")] if start else f'cmd.exe /d /s /c "{line}"', check=True, timeout=300)
        assert saved.read_bytes()[:2] == (b"\xff\xfe" if start else b'{"'), shell
        call("apply", saved, output)
        assert output.read_bytes() == finished, shell

    # A console window on the old United States code page.
    probe, seen = work / "console.py", work / "console.txt"
    probe.write_text('''import ctypes, subprocess, sys
from ctypes import wintypes
kernel = ctypes.WinDLL("kernel32", use_last_error=True)
kernel.CreateFileW.restype = wintypes.HANDLE
assert kernel.SetConsoleOutputCP(437)
subprocess.run(sys.argv[2:], timeout=60)
assert kernel.GetConsoleOutputCP() == 437
screen = kernel.CreateFileW("CONOUT$", 0xC0000000, 3, None, 3, 0, None)
text, read = ctypes.create_unicode_buffer(40000), wintypes.DWORD()
assert kernel.ReadConsoleOutputCharacterW(wintypes.HANDLE(screen), text, 39999, wintypes.DWORD(0), ctypes.byref(read))
open(sys.argv[1], "w", encoding="utf-8").write(text.value)
''', encoding="utf-8")
    hidden = subprocess.STARTUPINFO()
    hidden.dwFlags, hidden.wShowWindow = subprocess.STARTF_USESHOWWINDOW, 0
    for arguments, expected in ((["--help"], "Hot/Splice\u2122 (by PixelTools)"), (["describe", str(master)], " \u00d7 ")):
        subprocess.run([sys.executable, str(probe), str(seen), str(binary), *arguments], check=True, timeout=120,
                       startupinfo=hidden, creationflags=subprocess.CREATE_NEW_CONSOLE)
        text = seen.read_text(encoding="utf-8")
        assert expected in text and "\u0393" not in text and "\u251c" not in text, text[:600]
print("PASS plans and lists saved as UTF-8 or UTF-16, exact and escaped forms only, and Windows console text")
