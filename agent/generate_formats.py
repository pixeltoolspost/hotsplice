# SPDX-License-Identifier: GPL-3.0-only
"""Regenerate installation-ready agent instructions from skills/hotsplice.md."""
import argparse
import json
from pathlib import Path

DIRECTORY = Path(__file__).resolve().parent
FORMATS = DIRECTORY / "formats"
DESCRIPTION = "Use when checking a donor, resolving timecode, or patching and verifying a finished master with Hot/Splice."
NAME = "hotsplice"


def formatted(data):
    return json.dumps(data, ensure_ascii=False, indent=2) + "\n"


def files():
    canonical = (DIRECTORY / "skills" / "hotsplice.md").read_text(encoding="utf-8")
    skill = f"---\nname: {NAME}\ndescription: {DESCRIPTION}\n---\n\n{canonical}"
    marketplace = "claude-marketplace/"
    plugin = marketplace + "plugins/hotsplice/"
    return {
        ".agents/skills/hotsplice/SKILL.md": skill,
        ".claude/skills/hotsplice/SKILL.md": skill,
        "AGENTS.md": canonical,
        ".cursor/rules/hotsplice.mdc": f"---\ndescription: {DESCRIPTION}\nalwaysApply: false\n---\n\n{canonical}",
        ".github/copilot-instructions.md": canonical,
        "GEMINI.md": canonical,
        ".windsurf/rules/hotsplice.md": f"---\ntrigger: model_decision\ndescription: {DESCRIPTION}\n---\n\n{canonical}",
        ".devin/rules/hotsplice.md": f"---\ntrigger: model_decision\ndescription: {DESCRIPTION}\n---\n\n{canonical}",
        "llms.txt": (
            "# Hot/Splice\n\n> " + DESCRIPTION + "\n\n"
            "## Agent workflow\n\n"
            "- [Setup and command examples](https://github.com/pixeltoolspost/hotsplice/blob/main/docs/AGENT-SETUP.md): Install a client and run a first approved fix.\n"
            "- [Agent instructions](../skills/hotsplice.md): Timecode, donor checks, multi-fix plans, local approval, and verification.\n"
        ),
        marketplace + ".claude-plugin/marketplace.json": formatted({
            "name": "hotsplice-local", "owner": {"name": "PixelTools"},
            "metadata": {"description": DESCRIPTION},
            "plugins": [{"name": NAME, "source": "./plugins/hotsplice", "description": DESCRIPTION}],
        }),
        plugin + ".claude-plugin/plugin.json": formatted({"name": NAME, "description": DESCRIPTION,
                                                         "author": {"name": "PixelTools"}, "license": "GPL-3.0-only"}),
        plugin + "skills/hotsplice/SKILL.md": skill,
        "gemini-extension/gemini-extension.json.in": formatted(
            {"name": NAME, "version": "@VERSION@", "description": DESCRIPTION, "contextFileName": "GEMINI.md"}),
        "gemini-extension/GEMINI.md": canonical,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Report missing, modified or unexpected generated files.")
    options = parser.parse_args()
    expected = files()
    if options.check:
        actual = {item.relative_to(FORMATS).as_posix() for item in FORMATS.rglob("*") if item.is_file() and item.name != ".DS_Store"}
        drift = actual.symmetric_difference(expected)
        drift.update(name for name in actual.intersection(expected)
                     if (FORMATS / name).read_text(encoding="utf-8") != expected[name])
        if drift:
            parser.exit(1, "Regenerate agent formats. Out of date: " + ", ".join(sorted(drift)) + "\n")
        print("Agent instruction formats match the canonical source.")
    else:
        for name, text in expected.items():
            target = FORMATS / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(text.encode("utf-8"))


if __name__ == "__main__":
    main()
