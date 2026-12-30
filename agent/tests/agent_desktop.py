# SPDX-License-Identifier: GPL-3.0-only
"""Build the Claude Desktop extension, unpack it and start it the way its manifest says."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

ENTRY = Path(__file__).resolve().parents[2] / "agent" / "hotsplice_agent.py"
BINARY, MASTER = (Path(value).resolve() for value in sys.argv[1:3])
EMPTY = "${user_config.hotsplice}"  # A setting left empty can arrive as its placeholder.


def session(argv, home, *requests):
    """Send one request at a time and return the replies."""
    env = {"HOME": str(home), "PATH": "/usr/bin:/bin"}
    if os.name == "nt":
        env = {**os.environ, "USERPROFILE": str(home), "LOCALAPPDATA": str(home / "local")}
    with subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env) as child:
        replies = []
        for number, (method, params, *before) in enumerate(requests):
            for action in before:
                action()
            request = {"jsonrpc": "2.0", "id": number, "method": method, "params": params}
            child.stdin.write(json.dumps(request).encode() + b"\n")
            child.stdin.flush()
            reply = json.loads(child.stdout.readline())
            assert reply["id"] == number, reply
            replies.append(reply)
            if method == "initialize" and "result" in reply:
                child.stdin.write(b'{"jsonrpc":"2.0","method":"notifications/initialized"}\n')
                child.stdin.flush()
        child.stdin.close()
        child.wait(timeout=30)
    return replies


HELLO = ("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}})
DESCRIBE = ("tools/call", {"name": "describe", "arguments": {"input": "master.mov"}})


def answer(reply):
    return reply["result"]["isError"], json.loads(reply["result"]["content"][0]["text"])


with tempfile.TemporaryDirectory(prefix="hotsplice desktop é-") as scratch:
    base = Path(scratch).resolve()
    home, media = base / "home", base / "Média folder"
    home.mkdir()
    media.mkdir()
    shutil.copy2(MASTER, media / "master.mov")
    built = []
    for name in ("one.mcpb", "two.mcpb"):
        subprocess.run([sys.executable, str(ENTRY), "--root", str(media), "--state", str(base / "unused"), "--hotsplice", str(BINARY),
                        "bundle", "desktop", str(base / name), "--version", "0.0.0-test"], check=True, capture_output=True)
        built.append((base / name).read_bytes())
    assert built[0] == built[1], "the same source must give the same file"
    extension = base / "Claude Extensions" / "hotsplice"
    with zipfile.ZipFile(base / "one.mcpb") as archive:
        archive.extractall(extension)
    everything = b"".join(path.read_bytes() for path in extension.iterdir())
    for private in (str(Path.home()), str(base), str(ENTRY.parent), str(BINARY.parent), sys.executable):
        assert private.encode() not in everything, private
    manifest = json.loads((extension / "manifest.json").read_text(encoding="utf-8"))
    config = manifest["server"]["mcp_config"]
    config = {**config, **config["platform_overrides"].get("win32" if os.name == "nt" else "", {})}

    def launch(workspace, hotsplice):
        values = {"${__dirname}": str(extension), "${user_config.workspace}": str(workspace), "${user_config.hotsplice}": str(hotsplice)}
        args = config["args"]
        for key, value in values.items():
            args = [arg.replace(key, value) for arg in args]
        return [config["command"], *args]

    hello, described = session(launch(media, BINARY), home, HELLO, DESCRIBE)
    failed, data = answer(described)
    assert not failed and data["result"]["frames"], data

    # Every wrong setting keeps the server up and says what to do.
    program = media / BINARY.name
    shutil.copy2(BINARY, program)
    for workspace, hotsplice, words in (
            (base / "unplugged", BINARY, "connect the drive"), (EMPTY.replace("hotsplice", "workspace"), BINARY, "Choose your media folder"),
            (media, base / "missing" / BINARY.name, "wasn't found"), (media, program, "outside your media folder"),
            (home, BINARY, "folder of their own"), (media, sys.executable, "didn't answer like Hot/Splice")):
        _, reply = session(launch(workspace, hotsplice), home, HELLO, DESCRIBE)
        failed, data = answer(reply)
        assert failed and words in data["message"], (workspace, hotsplice, data)
    program.unlink()

    if sys.platform == "darwin":
        app = home / "Applications/Hot-Splice.app"
        cli = app / "Contents/Resources/hotsplice"
        cli.parent.mkdir(parents=True)
        shutil.copy2(BINARY, cli)
        for hotsplice in (EMPTY, "", app):
            failed, data = answer(session(launch(media, hotsplice), home, HELLO, DESCRIBE)[1])
            assert not failed, (hotsplice, data)
        # With no Python to be found, the launcher itself answers.
        launcher = extension / "desktop_launch.sh"
        text = launcher.read_text()
        start, end = text.index("for python in"), text.index("# Answer the first")
        launcher.write_text(text[:start] + text[end:])
        reply = session(launch(media, BINARY), home, HELLO)[0]
        assert "python.org" in reply["error"]["message"], reply

    # A drive that comes back has a new identity. The same server has to carry on.
    def reconnect():
        media.rename(base / "away")
        media.mkdir()
        shutil.copy2(MASTER, media / "master.mov")

    argv = [sys.executable, "-I", str(ENTRY), "--root", str(media), "--state", str(base / "state"), "--hotsplice", str(BINARY), "serve"]
    replies = session(argv, home, HELLO, DESCRIBE, (*DESCRIBE, reconnect), (*DESCRIBE, lambda: media.rename(base / "gone")))
    assert not answer(replies[1])[0] and not answer(replies[2])[0], replies
    failed, data = answer(replies[3])
    assert failed and data["code"] == "root_missing", data
print("PASS the extension starts from its manifest, explains wrong settings and survives a reconnected drive")
