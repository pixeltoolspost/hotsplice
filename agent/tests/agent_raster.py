# SPDX-License-Identifier: GPL-3.0-only
"""Exercise actual 8K fixture repair and approval over the official MCP SDK."""

import asyncio
import hashlib
import json
from pathlib import Path
import shutil
import sys
import time

from agent_mcp_terminal import confirm
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client


ENTRY = Path(__file__).resolve().parents[1] / "hotsplice_agent.py"
BINARY, MATRIX, WORK = (Path(arg).resolve() for arg in sys.argv[1:])


async def exercise(label, width, root):
    root.mkdir()
    source = MATRIX/label
    for path in (source/"master.mov", source/"donor.mov", MATRIX/"patch.wav"):
        shutil.copy2(path,root/path.name)
    edits = json.loads((source/"mixed-fixes.json").read_text())
    for edit in edits:
        edit["donor"] = Path(edit["donor"]).name
    (root/"fixes.json").write_text(json.dumps(edits))
    state = root.parent/(label+"-state")
    args = ["-I", str(ENTRY), "--root", str(root), "--state", str(state), "--hotsplice", str(BINARY)]
    parameters = StdioServerParameters(command=sys.executable,args=[*args,"serve"])
    timings = {}
    async with stdio_client(parameters) as (read, write):
        async with ClientSession(read,write) as session:
            await session.initialize()

            async def call(tool, **arguments):
                result = await session.call_tool(tool, arguments)
                assert not getattr(result,"is_error",getattr(result,"isError",False)), result
                return json.loads(result.content[0].text)

            async def job(tool, **arguments):
                start = time.monotonic()
                job_id = (await call(tool,**arguments))["job_id"]
                async with asyncio.timeout(120):
                    while True:
                        result = await call("job_status",job_id=job_id)
                        if result["state"] not in ("queued","running","cancelling"):
                            break
                        await asyncio.sleep(0.15)
                assert result["state"] == "succeeded", result
                timings[tool] = round(time.monotonic()-start,3)
                return result["result"]

            start = time.monotonic()
            inspected = await call("inspect",input="master.mov")
            assert inspected["result"]["picture"]["width"] == width, inspected
            timings["inspect"] = round(time.monotonic()-start,3)
            start = time.monotonic()
            checked = await call("check_donor",master="master.mov",donor="donor.mov")
            assert checked["result"]["compatible"], checked
            timings["check_donor"] = round(time.monotonic()-start,3)
            planned = await job("plan_many",master="master.mov",fixes="fixes.json",
                                destination="output.mov",full_decode=True)
            assert len(planned["native"]["result"]["edits"]) == 4
            assert not (root/"output.mov").exists()
            plan = planned["plan_id"]
            confirm([sys.executable,*args,"approve",plan],
                    rb"Picture +Master frames[\s\S]*PCM +Master track[\s\S]*Type (APPROVE [A-Z0-9]+) to approve")
            for operation in ("apply","verify"):
                completed = await job(operation,plan_id=plan)
                assert completed["native"]["result"]["media_verified"], completed
    def digest(path):
        with path.open("rb") as stream:
            return hashlib.file_digest(stream,"sha256").digest()
    assert digest(root/"output.mov") == digest(source/"mixed.mov"), label
    print(json.dumps({"case":label,"width":width,"timings_seconds":timings,"reference_bytes_match":True}),flush=True)


async def main():
    WORK.mkdir()
    for label,width in (("uhd8k",7680),("dci8k",8192)):
        await exercise(label,width,WORK/label)


asyncio.run(main())
