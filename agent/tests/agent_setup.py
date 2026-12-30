# SPDX-License-Identifier: GPL-3.0-only
"""Exercise setup and uninstall with temporary project and agent config homes."""
import json
import os
import shutil
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import zipfile

from agent_mcp_terminal import confirm

ROOT = Path(__file__).resolve().parents[2]
ENTRY = ROOT / "agent" / "hotsplice_agent.py"
BINARY = Path(sys.argv[1]).resolve()

with tempfile.TemporaryDirectory(prefix="hotsplice-setup-") as scratch:
    base = Path(scratch).resolve()
    project = base / "project"
    project.mkdir()
    state = base / "state"
    desktop = base / "desktop" / "claude_desktop_config.json"
    codex = project / ".codex/config.toml"
    codex.parent.mkdir()
    codex.write_text('model = "existing"\n', encoding="utf-8")
    claude = project / ".mcp.json"
    claude.write_text('{"mcpServers": {"existing": {"command": "test"}}}', encoding="utf-8")
    claude.chmod(0o644)
    desktop.parent.mkdir()
    original_desktop = b'{"mcpServers":{}}'
    desktop.write_bytes(original_desktop)
    desktop.chmod(0o644)
    context = project / "GEMINI.md"
    context.write_text("Original instructions.\n", encoding="utf-8")
    command = [sys.executable, str(ENTRY), "--root", str(project), "--state", str(state),
               "--hotsplice", str(BINARY)]
    env = {**os.environ, "HOME": str(base), "CODEX_HOME": str(base / "codex-home"),
           "CLAUDE_CONFIG_DIR": str(base / "claude-home"), "GEMINI_CLI_HOME": str(base),
           "APPDATA": str(base / "desktop"), "LOCALAPPDATA": str(base / "local")}
    setup = [*command, "setup", "--clients", "claude", "codex", "cursor", "vscode", "gemini", "desktop",
             "windsurf", "devin", "--desktop-config", str(desktop)]
    preview = subprocess.run([*setup, "--print"], env=env, capture_output=True, text=True, check=True)
    assert "mcpServers" in preview.stdout and "mcp_servers.hotsplice" in preview.stdout
    assert desktop.read_bytes() == original_desktop and not state.exists()
    piped = subprocess.run(setup, env=env, input="yes\n", text=True, capture_output=True)
    assert piped.returncode != 0 and desktop.read_bytes() == original_desktop and not state.exists()

    confirm(setup, rb"Type (INSTALL [A-Z0-9]+) to install", env=env)
    assert (project / ".claude/skills/hotsplice/SKILL.md").exists()
    assert (project / ".agents/skills/hotsplice/SKILL.md").exists()
    assert (project / ".windsurf/rules/hotsplice.md").exists()
    assert (project / ".devin/rules/hotsplice.md").exists()
    assert (project / ".devin/mcp_config.json").exists()
    assert tomllib.loads(codex.read_text())["mcp_servers"]["hotsplice"]["args"][-1] == "serve"
    assert "AGENT_SCRIPT" not in (project / ".agents/skills/hotsplice/SKILL.md").read_text()
    assert json.loads((project / ".cursor/mcp.json").read_text())["mcpServers"]["hotsplice"]["type"] == "stdio"
    for file, key in [(claude, "mcpServers"), (desktop, "mcpServers"),
                      (project / ".cursor/mcp.json", "mcpServers"),
                      (project / ".gemini/settings.json", "mcpServers")]:
        assert json.loads(file.read_text())[key]["hotsplice"]["args"][-1] == "serve"
    check = subprocess.run([*command, "doctor", "--json"], env=env, text=True, capture_output=True, check=True)
    assert json.loads(check.stdout)["ready"] is True, check.stdout

    for kind, name in (("desktop", "hotsplice.mcpb"), ("gemini", "hotsplice.zip")):
        artifact = base / name
        subprocess.run([*command, "bundle", kind, str(artifact), "--version", "0.0.0-test"],
                       check=True, env=env, capture_output=True)
        with zipfile.ZipFile(artifact) as archive:
            manifest = json.loads(archive.read("manifest.json" if kind == "desktop"
                                               else "hotsplice/gemini-extension.json"))
            assert manifest["version"] == "0.0.0-test"
            assert archive.testzip() is None

    formats = base / "formats-check"
    shutil.copytree(ROOT / "agent", formats, ignore=shutil.ignore_patterns("__pycache__"))
    drifted = formats / "formats/.agents/skills/hotsplice/SKILL.md"
    drifted.write_bytes(drifted.read_bytes().replace(b"\n", b"\r\n"))
    (formats / "formats/.DS_Store").touch()
    subprocess.run([sys.executable, formats / "generate_formats.py", "--check"], check=True)
    drifted.write_text(drifted.read_text() + "\nDrift")
    drift = subprocess.run([sys.executable, formats / "generate_formats.py", "--check"], capture_output=True)
    assert drift.returncode == 1 and b".agents/skills/hotsplice/SKILL.md" in drift.stderr

    if len(sys.argv) == 3:
        from agent_clients import smoke_clients

        smoke_clients(project, env, Path(sys.argv[2]).resolve())

    # Running setup again replaces its own entries, repairs a deleted one and keeps the other clients.
    skill = project / ".claude/skills/hotsplice/SKILL.md"
    skill.unlink()
    before = {path: path.read_bytes() for path in (claude, desktop, codex, context)}
    confirm([*command, "setup", "--clients", "claude"], rb"Type (INSTALL [A-Z0-9]+) to install", env=env)
    assert skill.exists() and {path: path.read_bytes() for path in before} == before
    assert subprocess.run([*command, "doctor"], env=env, capture_output=True).returncode == 0

    # Claude Desktop holds one folder. A second one must not look connected.
    other = base / "other"
    other.mkdir()
    elsewhere = [sys.executable, str(ENTRY), "--root", str(other), "--state", str(base / "other-state"), "--hotsplice", str(BINARY)]
    taken = subprocess.run([*elsewhere, "setup", "--clients", "desktop", "--desktop-config", str(desktop)],
                           env=env, capture_output=True, text=True)
    assert taken.returncode == 1 and str(project) in taken.stderr and "uninstall" in taken.stderr, taken
    assert desktop.read_bytes() == before[desktop] and not (base / "other-state").exists()

    # A new terminal opens in the home folder, so this is the first mistake people make.
    at_home = subprocess.run([sys.executable, str(ENTRY), "--root", str(base), "--hotsplice", str(BINARY), "doctor"],
                             env={**env, "USERPROFILE": str(base)}, capture_output=True, text=True)
    assert at_home.returncode == 1 and "folder of their own" in at_home.stderr, at_home

    data = json.loads(claude.read_text())
    data["mcpServers"]["added_after_setup"] = {"command": "test2"}
    claude.write_text(json.dumps(data))
    context.write_text("Original instructions.\n", encoding="utf-8")
    confirm([*command, "uninstall"], rb"Type (REMOVE [A-Z0-9]+) to uninstall", env=env)
    assert desktop.read_bytes() == original_desktop
    if os.name != "nt":
        assert desktop.stat().st_mode & 0o777 == 0o644
        assert claude.stat().st_mode & 0o777 == 0o644
    assert not (project / ".agents/skills/hotsplice/SKILL.md").exists()
    assert tomllib.loads(codex.read_text()) == {"model": "existing"}
    assert set(json.loads(claude.read_text())["mcpServers"]) == {"existing", "added_after_setup"}
    if len(sys.argv) == 2:
        assert not (base / "claude-home").exists() and not (base / "codex-home").exists()

subprocess.run([sys.executable, ROOT / "agent/generate_formats.py", "--check"], check=True)
print("PASS setup preview, terminal confirmation, eight client targets, doctor, and scoped uninstall")
