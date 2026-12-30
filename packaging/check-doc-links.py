#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Fail packaging if a guide links to a relative target missing from the payload."""
from collections import defaultdict
from pathlib import Path
import re
import sys
from urllib.parse import unquote, urlsplit


FENCE = re.compile(r"^ {0,3}(`{3,}|~{3,})[^\n]*\n.*?^ {0,3}\1[^\S\n]*$", re.MULTILINE | re.DOTALL)
DESTINATION = r'(?P<url><[^>\n]+>|(?:[^\s()]|\([^()\n]*\))+)'
LINK = re.compile(r"\]\([ \t]*" + DESTINATION + r"""(?:[ \t]+(?:"[^"\n]*"|'[^'\n]*'))?[ \t]*\)""")
REFERENCE = re.compile(r"^ {0,3}\[[^\]\n]+\]:[ \t]*" + DESTINATION, re.MULTILINE)
HEADING = re.compile(r"^ {0,3}#{1,6}[ \t]+(.+)$", re.MULTILINE)


def headings(text):
    anchors = set()
    counts = defaultdict(int)
    for match in HEADING.finditer(text):
        title = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", match[1])
        slug = re.sub(r"[^\w -]", "", title.strip().lower()).replace(" ", "-")
        count = counts[slug]
        counts[slug] += 1
        anchors.add(f"{slug}-{count}" if count else slug)
    anchors.update(re.findall(r"""<(?:a|span)[ \t]+(?:id|name)=["']([^"']+)["']""", text))
    return anchors


def main(root):
    paths = sorted(root.rglob("*"))
    shipped = set(paths)
    guides = {path: FENCE.sub("", path.read_text(encoding="utf-8"))
              for path in paths if path.is_file() and (path.suffix in (".md", ".mdc") or path.name == "llms.txt")}
    anchors = {path: headings(text) for path, text in guides.items()}
    errors = []
    for path, text in guides.items():
        for matcher in (LINK, REFERENCE):
            for link in matcher.finditer(text):
                url = urlsplit(link["url"].strip("<>"))
                if url.scheme or url.netloc:
                    continue
                target = (path.parent / unquote(url.path)).resolve() if url.path else path
                fragment = unquote(url.fragment)
                if target not in shipped or (fragment and target in anchors and fragment not in anchors[target]):
                    errors.append(f"{path.relative_to(root)}: broken relative link {link['url']}")
    if errors:
        sys.exit("\n".join(errors))


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
