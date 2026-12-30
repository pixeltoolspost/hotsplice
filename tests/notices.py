# SPDX-License-Identifier: GPL-3.0-only
"""Keep the reused notice text identical to NOTICE."""
from pathlib import Path
import re

root = Path(__file__).resolve().parent.parent
read = lambda name: (root / name).read_text(encoding="utf-8")
notice = read("NOTICE")
assert notice.isascii(), "The Windows installer reads NOTICE as plain text."
headings = ("NO WARRANTY", "BEFORE YOU DELIVER", "AI AGENTS", "CODECS AND PATENTS", "TRADEMARKS", "NAMES AND ARTWORK")
shared = notice.split(headings[0])[1].split(headings[-1])[0]
paragraphs = [part for part in shared.strip().split("\n\n") if part not in headings]
assert len(paragraphs) == 9, len(paragraphs)
for paragraph in paragraphs:
    assert paragraph in read("README.md"), "README differs from NOTICE: " + paragraph

source = read("src/main.cpp").split("as_is_notice=")[1].split(";\n")[0]
short = "".join(re.findall(r'"([^"]*)"', source))
assert "without warranty" in short
for name in ("README.md", "packaging/INSTALL.md", "docs/INSTALL.md", "docs/hotsplice.1.in"):
    assert short in read(name), name + " differs from the command notice"
print("PASS notices match across the README, command, packages and manual")
