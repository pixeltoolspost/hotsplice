# SPDX-License-Identifier: GPL-3.0-only
"""Optional Claude Code and Codex transport smoke using isolated client homes."""
import asyncio
import json
from pathlib import Path
import shutil

ROOT = Path(__file__).resolve().parents[2]


async def smoke_codex(project, env):
    home = Path(env["CODEX_HOME"])
    home.mkdir()
    (home / "config.toml").write_text(
        "[projects." + json.dumps(str(project)) + ']\ntrust_level = "trusted"\n', encoding="utf-8")
    child = await asyncio.create_subprocess_exec(
        "codex", "app-server", "--stdio", cwd=project, env=env,
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
        limit=1024 * 1024,
    )
    request_id = 0

    def send(message):
        child.stdin.write((json.dumps(message) + "\n").encode("utf-8"))

    async def call(method, params=None):
        nonlocal request_id
        request_id += 1
        send({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params})
        await child.stdin.drain()
        async with asyncio.timeout(20):
            while line := await child.stdout.readline():
                data = json.loads(line)
                if data.get("id") == request_id:
                    assert "result" in data, (method, data)
                    return data["result"]
        raise AssertionError(f"Codex disconnected during {method}")

    try:
        await call("initialize", {"clientInfo": {"name": "hotsplice_test", "version": "test"},
                                  "capabilities": {"experimentalApi": True}})
        send({"jsonrpc": "2.0", "method": "initialized"})
        skills = await call("skills/list", {"cwds": [str(project)]})
        assert "hotsplice" in json.dumps(skills), skills
        started = await call("thread/start", {"cwd": str(project), "ephemeral": True})
        thread = started["thread"]["id"]
        catalog = await call("mcpServerStatus/list", {"threadId": thread, "serverName": "hotsplice"})
        assert any("describe" in row["tools"] for row in catalog["data"] if row["name"] == "hotsplice"), catalog
        result = await call("mcpServer/tool/call", {"threadId": thread, "server": "hotsplice",
                                                   "tool": "describe", "arguments": {"input": "master.mov"}})
        assert result["isError"] is False and result["structuredContent"]["status"] == 0, result
        print("PASS Codex app-server loaded the shipped skill and called the MCP describe tool")
    finally:
        child.stdin.close()
        try:
            await asyncio.wait_for(child.wait(), timeout=5)
        except TimeoutError:
            child.kill()
            await child.wait()


async def smoke_claude(project, env):
    check = Path(env["HOME"]) / "claude-smoke-settings.json"
    check.write_text(json.dumps({"enabledMcpjsonServers": ["hotsplice"]}), encoding="utf-8")

    async def run(*args):
        child = await asyncio.create_subprocess_exec(
            "claude", *args, cwd=project, env=env,
            stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE)
        try:
            output, errors = await asyncio.wait_for(child.communicate(), timeout=20)
        except TimeoutError:
            child.kill()
            await child.wait()
            raise
        assert child.returncode == 0, (output, errors)
        return output.decode()

    output = await run("--settings", str(check), "mcp", "list")
    assert "hotsplice" in output and "Connected" in output, output
    for path in (ROOT / "agent/formats/claude-marketplace",
                 ROOT / "agent/formats/claude-marketplace/plugins/hotsplice"):
        await run("plugin", "validate", str(path))
    print("PASS Claude Code connected to the MCP server and validated the skill and plugin manifests")


def smoke_clients(project, env, master):
    shutil.copy2(master, project / "master.mov")
    env = {key: value for key, value in env.items()
           if key not in {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "CLAUDE_CODE_OAUTH_TOKEN"}}
    env["CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"] = "1"
    assert shutil.which("codex") and shutil.which("claude")
    asyncio.run(smoke_claude(project, env))
    asyncio.run(smoke_codex(project, env))
