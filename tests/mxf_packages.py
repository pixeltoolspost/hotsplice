# SPDX-License-Identifier: GPL-3.0-only
"""Check retained package refusals and a damaged ordinary master.

Usage: mxf_packages.py HOTSPLICE INTEROP SMPTE IMF ORDINARY PRORES SCRATCH
"""
import json
from pathlib import Path
import shutil
import subprocess
import sys

from mxf_reader import klvs


def inspect(binary, path):
    run = subprocess.run([str(binary), '--json', 'inspect', str(path)], capture_output=True, text=True, timeout=60)
    reply = json.loads(run.stdout)
    assert reply['status'] == run.returncode, reply
    return reply


def reason(reply):
    return (reply.get('message') or '') + ' ' + ((reply.get('result') or {}).get('picture_layout_refusal') or '')


def main():
    binary, interop, smpte, imf, ordinary, prores, scratch = map(Path, sys.argv[1:])
    scratch.mkdir(parents=True, exist_ok=True)
    for path, package in ((interop, 'cinema package'), (smpte, 'cinema package'), (imf, 'IMF package')):
        reply = inspect(binary, path)
        text = reason(reply)
        assert package in text and 'checksum' in text, (path, reply)
        assert reply['status'] != 0 or not reply['result']['splice_supported'], reply
        print('PASS package refusal', path.name, text)

    found = inspect(binary, ordinary)['result']
    assert found.get('mxf', found)['splice_supported'], found
    fix = scratch / 'prores-fix.mxf'
    shutil.copyfile(prores, fix)
    preview = subprocess.run([str(binary), '--json', '--dry-run', 'splice', '-i', str(prores), '-patch', str(fix),
                              '-at', '0', str(scratch / 'prores-output.mxf')], capture_output=True, text=True, timeout=60)
    assert preview.returncode == 0, (preview.stdout, preview.stderr)
    result = json.loads(preview.stdout)['result']
    assert 'levels_note_code' not in result, result
    print('PASS ProRes preview retains decoded levels behavior')
    data = bytearray(ordinary.read_bytes())
    primer = next(k for k in klvs(data) if k.key[8:15] == bytes.fromhex('0d010201010501'))
    count = int.from_bytes(data[primer.value:primer.value + 4], 'big')
    width = int.from_bytes(data[primer.value + 4:primer.value + 8], 'big')
    assert width == 18
    entry = next(primer.value + 8 + i * width for i in range(count)
                 if data[primer.value + 8 + i * width:primer.value + 10 + i * width] == b'\x32\x07')
    data[entry + 17] ^= 1
    damaged = scratch / 'ordinary-damaged-primer.mxf'
    damaged.write_bytes(data)
    text = reason(inspect(binary, damaged))
    assert 'damaged' in text and 'primer mapping' in text and 'package' not in text, text
    print('PASS ordinary damaged primer', text)


if __name__ == '__main__':
    main()
