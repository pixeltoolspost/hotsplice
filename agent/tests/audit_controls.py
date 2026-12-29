# SPDX-License-Identifier: GPL-3.0-only
"""Focused controls for the agent workflow audit."""
from fnmatch import fnmatchcase
import json
import os
from pathlib import Path
import re
import sqlite3
from contextlib import closing
import time
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from workflow import Refusal, Workflow, digest, encode, identity, worker_lock

BINARY = Path(sys.argv.pop(1)).resolve()


class AuditControls(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.addCleanup(self.scratch.cleanup)
        self.base = Path(self.scratch.name).resolve()
        self.root = self.base / "media room"
        self.root.mkdir()
        self.state = self.base / "state"
        self.workflow = Workflow(self.root, str(BINARY), self.state)

    def test_reserved_paths(self):
        for name in ("CON.txt", "LPT².mov", "COM1.mov", "PRN.mov", "file.mov:stream"):
            with self.subTest(name=name), self.assertRaisesRegex(Refusal, "inside the media workspace"):
                self.workflow.path(name, output=True)

    @unittest.skipIf(os.name == "nt", "POSIX modes")
    def test_workspace_alias(self):
        alias = self.base / "alias"
        alias.symlink_to(self.root, target_is_directory=True)
        media = self.root / "master.mov"
        media.touch()
        workflow = Workflow(alias, str(BINARY), self.state)
        self.assertEqual(workflow.path(str(alias / media.name)), media)

    @unittest.skipIf(os.name == "nt", "POSIX modes")
    def test_database_mode(self):
        db = self.state / "workflow.sqlite3"
        self.assertEqual(db.stat().st_mode & 0o777, 0o600)
        db.chmod(0o666)
        with self.assertRaisesRegex(Refusal, "private"):
            Workflow(self.root, str(BINARY), self.state)

    def test_corrupt_checked_plan(self):
        with closing(sqlite3.connect(self.state / "workflow.sqlite3")) as db, db:
            db.execute("INSERT INTO plans(id,body,digest,state,created) VALUES (?, ?, ?, 'approved', strftime('%s','now'))",
                       ("0" * 32, "{}", digest("{}")))
        with self.assertRaises(Refusal) as error:
            self.workflow.submit("apply", "0" * 32)
        self.assertEqual(error.exception.code, "plan_damaged")

    def insert_job(self, **extra):
        job = "1" * 32
        with self.workflow.transaction() as db:
            db.execute("INSERT INTO jobs(id,kind,plan,state,updated,started,publication,staging) "
                       "VALUES (?, 'apply', '', 'running', ?, 1, ?, ?)",
                       (job, time.time() - 180, extra.get("publication"), extra.get("staging")))
        return job

    def test_stale_heartbeat_with_live_worker(self):
        job = self.insert_job()
        with worker_lock(self.state / (job + ".lock")) as acquired:
            self.assertTrue(acquired)
            self.assertEqual(self.workflow.status(job)["state"], "running")
        self.assertEqual(self.workflow.status(job)["error"]["code"], "worker_lost")

    def test_publication_recovery(self):
        output = self.root / "verified.mov"
        output.write_bytes(b"verified candidate")
        result = {"destination": output.name}
        stat = output.stat()
        job = self.insert_job(publication=encode({"destination": output.name, "identity": identity(output),
                                                  "size": stat.st_size, "modified_ns": stat.st_mtime_ns,
                                                  "result": result}))
        status = self.workflow.status(job)
        self.assertEqual(status["state"], "succeeded")
        self.assertEqual(status["result"], result)

    def test_unstarted_apply_expires_or_cancels_without_consuming_approval(self):
        body = encode({"master": "", "donor": "", "destination": "", "parent": [], "first": 0,
                       "end": 1, "donor_first": 0, "full_decode": False, "channels": "retain_all_master",
                       "native": {"plan_text": ""}, "cli": str(BINARY), "cli_sha256": self.workflow.binary_digest()})
        for cancel in (False, True):
            with self.subTest(cancel=cancel):
                plan = str(int(cancel)) * 32
                with self.workflow.transaction() as db:
                    db.execute("INSERT INTO plans(id,body,digest,state,created,approved) "
                               "VALUES (?, ?, ?, 'approved', ?, ?)", (plan, body, digest(body), time.time(), time.time()))
                with patch("workflow.subprocess.Popen"):
                    job = self.workflow.submit("apply", plan)["job_id"]
                with self.workflow.transaction() as db:
                    db.execute("UPDATE jobs SET updated=? WHERE id=?", (time.time() - 61, job))
                result = self.workflow.status(job, cancel=cancel)
                self.assertEqual(result["state"], "cancelled" if cancel else "failed")
                if not cancel:
                    self.assertEqual(result["error"]["code"], "worker_lost")
                with self.workflow.transaction() as db:
                    self.assertEqual(self.workflow.get_plan(db, plan)[0]["state"], "approved")

    def test_recovery_rejects_in_place_edit(self):
        output = self.root / "verified.mov"
        output.write_bytes(b"verified candidate")
        result = {"destination": output.name}
        stat = output.stat()
        job = self.insert_job(publication=encode({"destination": output.name, "identity": identity(output),
                                                  "size": stat.st_size, "modified_ns": stat.st_mtime_ns,
                                                  "result": result}))
        output.write_bytes(b"truncated")
        self.assertEqual(self.workflow.status(job)["state"], "failed")

    def test_inspect_allows_long_media_scan(self):
        from hotsplice_agent import invoke

        media = self.root / "master.mov"
        media.touch()
        with patch.object(self.workflow, "native") as native:
            invoke(self.workflow, "inspect", {"input": media.name})
        self.assertGreater(native.call_args.kwargs.get("timeout", 600), 600)

    def test_plan_limit_retires_oldest_used_without_active_job(self):
        for name in ("master.mov", "donor.mov"):
            (self.root / name).touch()
        native_plan = {"first": 0, "end": 1, "donor_first": 0, "pcm_copy": "master",
                       "master": {"sha256": "0" * 64}, "donor": {"sha256": "0" * 64}, "edits": []}
        job = self.insert_job()
        with self.workflow.transaction() as db:
            now = time.time()
            db.executemany("INSERT INTO plans(id,body,digest,state,created) VALUES (?, '{}', '', 'used', ?)",
                           ((f"{i:032x}", now - 512 + i) for i in range(512)))
            db.execute("UPDATE jobs SET plan=? WHERE id=?", ("0" * 32, job))
        with patch.object(self.workflow, "native", return_value={"result": native_plan, "plan_text": encode(native_plan)}):
            self.workflow.plan(job, None, "master.mov", "donor.mov", 0, 1, 0, "new.mov")
        with self.workflow.transaction() as db:
            self.assertIsNotNone(db.execute("SELECT id FROM plans WHERE id=?", ("0" * 32,)).fetchone())
            self.assertIsNone(db.execute("SELECT id FROM plans WHERE id=?", (f"{1:032x}",)).fetchone())

    @unittest.skipIf(os.name == "nt", "uses an executable script")
    def test_stdio_answers_request_before_eof(self):
        cli = self.base / "delayed-cli"
        response = encode({"version": 1, "status": 0, "result": {"frames": 2}})
        cli.write_text(f"#!{sys.executable}\nimport time\ntime.sleep(0.2)\nprint({response!r})\n")
        cli.chmod(0o700)
        (self.root / "master.mov").touch()
        self.workflow.cli = cli
        messages = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-11-25"}},
                    {"jsonrpc": "2.0", "method": "notifications/initialized"},
                    {"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                     "params": {"name": "inspect", "arguments": {"input": "master.mov"}}}]
        result = subprocess.run([*self.workflow.command(), "serve"], input="".join(encode(m) + "\n" for m in messages),
                                text=True, capture_output=True, timeout=5, check=True)
        self.assertEqual([json.loads(line)["id"] for line in result.stdout.splitlines()], [1, 2])

    def test_damaged_manifest(self):
        from setup_agents import load_manifest

        with self.assertRaises(Refusal) as error:
            load_manifest(b"[1]")
        self.assertEqual(error.exception.code, "setup_record_damaged")

    @unittest.skipIf(os.name == "nt", "uses an executable script")
    def test_plan_is_cancellable_without_blocking_server(self):
        cli = self.base / "slow-cli"
        cli.write_text(f"#!{sys.executable}\nimport time\ntime.sleep(60)\n")
        cli.chmod(0o700)
        for name in ("master.mov", "donor.mov"):
            (self.root / name).touch()
        self.workflow.cli = cli
        request = {"master": "master.mov", "donor": "donor.mov", "destination": "fresh.mov",
                   "first": 0, "end": 1, "donor_first": 0}
        started = time.monotonic()
        job = self.workflow.submit("plan", request=request)["job_id"]
        self.assertLess(time.monotonic() - started, 2)
        deadline = time.monotonic() + 6
        try:
            while self.workflow.status(job)["state"] == "queued":
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.05)
            self.assertEqual(self.workflow.status(job)["state"], "running")
        finally:
            self.workflow.status(job, cancel=True)
        while self.workflow.status(job)["state"] == "cancelling":
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        self.assertEqual(self.workflow.status(job)["state"], "cancelled")
        with self.workflow.transaction() as db:
            self.assertEqual(db.execute("SELECT count(*) FROM plans").fetchone()[0], 0)
        self.assertFalse((self.root / "fresh.mov").exists())

    def test_modern_discovery_and_ping(self):
        request = [{"jsonrpc": "2.0", "id": 1, "method": "server/discover"},
                   {"jsonrpc": "2.0", "id": 2, "method": "tools/list",
                    "params": {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                                         "io.modelcontextprotocol/clientCapabilities": {}}}}]
        result = subprocess.run([*self.workflow.command(), "serve"], input="".join(encode(row) + "\n" for row in request),
                                text=True, capture_output=True, timeout=5, check=True)
        discovery, tools = [json.loads(line)["result"] for line in result.stdout.splitlines()]
        self.assertIn("2026-07-28", discovery["supportedVersions"])
        self.assertIn("filenames", discovery["instructions"])
        self.assertIn("plan", {tool["name"] for tool in tools["tools"]})

    def test_setup_offers_client_denies_without_writes(self):
        before = {path.relative_to(self.base) for path in self.base.rglob("*")}
        setup = [*self.workflow.command(), "setup", "--clients", "claude", "codex", "gemini", "vscode"]
        result = subprocess.run([*setup, "--print-deny-rules"], text=True, capture_output=True, timeout=5)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(".claude/settings.local.json", result.stdout)
        self.assertIn('"deny"', result.stdout)
        self.assertIn("Bash(*hotsplice_agent.py* approve *)", result.stdout)
        self.assertIn(".codex/rules/hotsplice.rules", result.stdout)
        self.assertIn('decision = "forbidden"', result.stdout)
        self.assertIn(".gemini/policies/hotsplice.toml", result.stdout)
        self.assertIn('toolName = "run_shell_command"', result.stdout)
        self.assertNotIn("chat.tools.terminal.autoApprove", result.stdout)

        snippets = result.stdout
        claude = snippets.split("Merge into .claude/settings.local.json.\n", 1)[1].split("\nSave in ", 1)[0]
        claude_rules = json.loads(claude)["permissions"]["deny"]
        codex_rules = [json.loads(line.removeprefix("prefix_rule(pattern = ").rsplit(", decision =", 1)[0])
                       for line in snippets.splitlines() if line.startswith("prefix_rule(")]
        gemini = next(line for line in snippets.splitlines() if line.startswith("commandRegex = "))
        gemini_rule = re.compile(json.loads(gemini.split(" = ", 1)[1]))

        def matching_prefix(argv, pattern):
            return len(argv) >= len(pattern) and all(
                arg in part if isinstance(part, list) else arg == part
                for arg, part in zip(argv, pattern)
            )

        direct_writes = [
            ["apply", "plan.json", "fixed.mov"],
            ["-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["-i", "master.mov", "-audio", "fix.wav", "fixed.mov"],
            ["--progress", "--json", "-audio", "fix.wav", "-i", "master.mov", "fixed.mov"],
            ["splice", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["audio", "-i", "master.mov", "-audio", "fix.wav", "fixed.mov"],
            ["batch", "jobs.json"],
        ]
        for args in direct_writes:
            argv = ["hotsplice", *args]
            command = " ".join(argv)
            with self.subTest(command=command):
                for tool in ("Bash", "PowerShell"):
                    self.assertTrue(any(fnmatchcase(f"{tool}({command})", rule) for rule in claude_rules))
                self.assertTrue(any(matching_prefix(argv, pattern) for pattern in codex_rules))
                self.assertIsNotNone(gemini_rule.search(command))

        read = ["hotsplice", "--json", "describe", "master.mov"]
        self.assertFalse(any(fnmatchcase(f"Bash({' '.join(read)})", rule) for rule in claude_rules))
        self.assertFalse(any(matching_prefix(read, pattern) for pattern in codex_rules))
        self.assertIsNone(gemini_rule.search(" ".join(read)))
        self.assertEqual({path.relative_to(self.base) for path in self.base.rglob("*")}, before)

    def test_terminal_limit_is_prominent(self):
        source = Path(__file__).resolve().parents[2]
        docs = (source / "docs/AGENT-SETUP.md").read_text()
        skill = (source / "agent/skills/hotsplice.md").read_text()
        self.assertIn("sandbox", docs[:900].lower())
        self.assertIn("sandbox", skill[:900].lower())
        self.assertNotIn("approve PLAN_ID", skill)

    @unittest.skipIf(os.name == "nt", "uses an executable script")
    def test_oversized_native_output(self):
        script = self.base / "fake-cli"
        script.write_text("#!/bin/sh\nhead -c 3500000 /dev/zero\n")
        script.chmod(0o700)
        self.workflow.cli = script
        with self.assertRaises(Refusal) as error:
            self.workflow.native(["inspect"], timeout=2)
        self.assertEqual(error.exception.code, "cli_response")


if __name__ == "__main__":
    unittest.main()
