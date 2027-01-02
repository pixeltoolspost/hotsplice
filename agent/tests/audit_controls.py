# SPDX-License-Identifier: GPL-3.0-only
"""Focused controls for the agent workflow audit."""
from fnmatch import fnmatchcase
import io
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
from contextlib import closing, redirect_stdout
import time
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import hotsplice_agent
from workflow import Refusal, Workflow, valid_plan_format, digest, encode, identity, paste_command, recipe_text, shown_path, windows_paste_command, worker_lock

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

    def test_native_cli_lookup_ignores_workspace_executables(self):
        name = "hotsplice.exe" if os.name == "nt" else "hotsplice"
        planted = self.root / name
        shutil.copy2(BINARY, planted)
        nested = self.root / "relative-bin"
        nested.mkdir()
        shutil.copy2(BINARY, nested / name)
        trusted = self.base / "installed-bin"
        trusted.mkdir()
        installed = trusted / name
        shutil.copy2(BINARY, installed)
        command = [sys.executable, "-I", str(Path(__file__).resolve().parents[1] / "hotsplice_agent.py"),
                   "--root", str(self.root), "--state", str(self.state), "--json"]
        paths = ["", ".", nested.name, str(self.root)]
        env = {**os.environ, "PATH": os.pathsep.join([*paths, str(trusted)])}
        with patch.dict(os.environ, {"PATH": env["PATH"]}):
            self.assertEqual(Workflow(self.root, None, self.state).cli, installed)
        doctor = subprocess.run([*command, "doctor"], env=env, cwd=self.root, capture_output=True, timeout=10)
        self.assertEqual(doctor.returncode, 0, doctor.stderr)
        self.assertEqual(Path(json.loads(doctor.stdout)["cli"]), installed)
        refused = subprocess.run([*command, "doctor"], env={**env, "PATH": os.pathsep.join(paths)},
                                 cwd=self.root, capture_output=True, timeout=10)
        self.assertNotEqual(refused.returncode, 0)
        self.assertEqual(json.loads(refused.stdout)["code"], "cli_missing")
        for path, code in ((name, "cli_path"), (str(planted), "cli_in_workspace")):
            with self.subTest(path=path), self.assertRaises(Refusal) as error:
                Workflow(self.root, path, self.state)
            self.assertEqual(error.exception.code, code)

    @unittest.skipIf(os.name == "nt", "Symlink creation can require Windows Developer Mode")
    def test_native_cli_lookup_checks_both_sides_of_links(self):
        planted = self.root / "utility"
        shutil.copy2(BINARY, planted)
        attempts = {self.base / "hotsplice": planted, self.root / "link-out": BINARY}
        for link, target in attempts.items():
            link.symlink_to(target)
            with self.subTest(link=link), self.assertRaises(Refusal) as error:
                Workflow(self.root, str(link), self.state)
            self.assertEqual(error.exception.code, "cli_in_workspace")

    def test_setup_discovery_ignores_workspace_client(self):
        from setup_agents import detect

        name = "codex.exe" if os.name == "nt" else "codex"
        shutil.copy2(BINARY, self.root / name)
        with patch.dict(os.environ, {"PATH": os.pathsep.join(["", ".", str(self.root)])}):
            self.assertNotIn("codex", detect(self.root))
        shutil.copy2(BINARY, self.base / name)
        with patch.dict(os.environ, {"PATH": os.pathsep.join([str(self.root), str(self.base)])}):
            self.assertIn("codex", detect(self.root))

    @unittest.skipIf(os.name == "nt", "POSIX companion launcher")
    def test_packaged_launcher_ignores_workspace_python(self):
        base = Path(__file__).resolve().parents[2]
        package = self.base / "payload"
        package.mkdir()
        shutil.copytree(base / "agent", package / "agent", ignore=shutil.ignore_patterns("__pycache__"))
        shutil.copyfile(BINARY, package / "hotsplice")
        (package / "hotsplice").chmod(0o755)
        launcher = package / "hotsplice-agent"
        shutil.copyfile(base / "packaging/agent", launcher)
        launcher.chmod(0o755)
        trusted = self.base / "python-bin"
        trusted.mkdir()
        (trusted / "python3").symlink_to(sys.executable)
        planted = self.root / "python3"
        planted.write_text("#!/bin/sh\nprintf 'workspace interpreter selected\\n' >&2\nexit 97\n")
        planted.chmod(0o755)
        path = os.pathsep.join(["", ".", str(self.root), str(trusted)])
        result = subprocess.run([launcher, "--state", str(self.state), "--json", "doctor"],
                                env={**os.environ, "PATH": path}, cwd=self.root, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn(b"workspace interpreter selected", result.stderr)
        self.assertEqual(Path(json.loads(result.stdout)["cli"]), package / "hotsplice")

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

    def test_dependent_picture_plan_terms(self):
        avc = {"container": "MP4", "sample_entry": "avc1", "codec": "H.264", "bit_depth": 8, "chroma": "4:2:0", "alpha": False}
        hevc = avc | {"sample_entry": "hvc1", "codec": "H.265", "bit_depth": 12, "chroma": "4:4:4"}
        dnx = {"container": "QuickTime MOV", "sample_entry": "AVdh", "codec": "DNxHR HQ", "cid": 1272, "bit_depth": 8}

        def accepted(picture, **changes):
            return valid_plan_format({"version": 3, "identity_policy": "preserve_master", "picture": picture, **changes})

        for picture in (avc, hevc, avc | {"container": "QuickTime MOV", "bit_depth": 10}, hevc | {"sample_entry": "hev1"}, dnx):
            self.assertTrue(accepted(picture), picture)
        for picture in (avc | {"codec": "H.265"}, avc | {"bit_depth": 12}, hevc | {"bit_depth": 16}, avc | {"bit_depth": True},
                        avc | {"chroma": "4:1:1"}, avc | {"alpha": True}, avc | {"cid": 1272}, avc | {"container_bit_depth": 10},
                        avc | {"container": "MXF OP1a"}, avc | {"container": "Fragmented MP4"}, avc | {"sample_entry": "avc3"},
                        avc | {"sample_entry": "av01"}, dnx | {"container": "MP4"}):
            self.assertFalse(accepted(picture), picture)
        for changes in ({"version": 5}, {"version": 4}, {"identity_policy": "new"}):
            self.assertFalse(accepted(avc, **changes), changes)

    def test_mxf_plan_terms(self):
        dnx = {"container": "MXF OP1a", "wrapping": "frame", "codec": "DNxHR HQ", "cid": 1272, "bit_depth": 8}
        prores = {"container": "MXF OP1a", "wrapping": "frame", "codec": "ProRes 422 HQ"}

        def accepted(picture, **changes):
            return valid_plan_format({"version": 5, "identity_policy": "preserve_master",
                                      "picture_repair_support": "beta", "picture": picture, **changes})

        for picture in (dnx, prores, dnx | {"container_bit_depth": 12}, dnx | {"container": "MXF OP-Atom", "wrapping": "clip"}):
            self.assertTrue(accepted(picture), picture)
        for picture in (dnx | {"cid": 1238}, dnx | {"cid": "1272"}, dnx | {"bit_depth": 9}, dnx | {"wrapping": "clip"},
                        dnx | {"container": "MXF OP1b"}, dnx | {"container_bit_depth": 10}, prores | {"cid": 1272},
                        prores | {"codec": "ProRes 9999"}, {"codec": "ProRes 422"}, None):
            self.assertFalse(accepted(picture), picture)
        for changes in ({"version": 3}, {"version": 4}, {"version": 6}, {"version": None}, {"identity_policy": "new"}, {"picture_repair_support": "qualified"}):
            self.assertFalse(accepted(dnx, **changes), changes)

        xdcam = {"container": "MXF OP1a", "wrapping": "frame", "codec": "MPEG-2", "bit_depth": 8, "chroma": "4:2:2", "alpha": False}
        jpeg = xdcam | {"codec": "JPEG 2000", "bit_depth": 12}
        avci = xdcam | {"codec": "AVC-Intra 100", "bit_depth": 10}
        for picture in (xdcam, xdcam | {"chroma": "4:2:0"}, avci, avci | {"codec": "AVC-Intra 200"}, avci | {"codec": "AVC-Intra 50", "chroma": "4:2:0"},
                        jpeg, jpeg | {"chroma": "RGB 4:4:4", "bit_depth": 16}):
            self.assertTrue(accepted(picture), picture)
        for picture in (jpeg | {"bit_depth": 9}, jpeg | {"chroma": "RGB"}, jpeg | {"container": "MXF OP-Atom", "wrapping": "clip"}, avci | {"codec": "AVC-Intra"}, avci | {"bit_depth": 8}, avci | {"codec": "AVC-Intra 50"}, avci | {"chroma": "4:2:0"}, xdcam | {"bit_depth": 10}, xdcam | {"bit_depth": True}, xdcam | {"chroma": "4:4:4"}, xdcam | {"chroma": ["4:2:2"]},
                        xdcam | {"alpha": True}, xdcam | {"cid": 1272}, xdcam | {"sample_entry": "avc1"},
                        xdcam | {"container": "MXF OP-Atom", "wrapping": "clip"}):
            self.assertFalse(accepted(picture), picture)

        sound = {"name": "clip_A01.mxf", "track": 1, "bytes": 9, "sha256": "0" * 64}
        atom = dnx | {"container": "MXF OP-Atom", "wrapping": "clip"}
        self.assertTrue(accepted(atom, linked_files=[sound, sound | {"name": "clip_A02.mxf"}]))
        self.assertFalse(accepted(dnx, linked_files=[sound]))
        for files in ({}, "x", [None], [sound | {"sha256": "0"}], [sound | {"name": 1}], [{"name": "clip_A01.mxf"}]):
            self.assertFalse(accepted(atom, linked_files=files), files)

    def test_plan_limit_retires_oldest_used_without_active_job(self):
        for name in ("master.mov", "donor.mov"):
            (self.root / name).touch()
        native_plan = {"version": 2, "first": 0, "end": 1, "donor_first": 0, "pcm_copy": "master",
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

    def test_paths_are_shown_as_typed(self):
        for ascii_only in (False, True):
            self.assertEqual(shown_path("C:\\Show\\new\\a.mov", ascii_only=ascii_only, windows=True), r"'C:\Show\new\a.mov'")
            self.assertEqual(shown_path("\\\\server\\share", ascii_only=ascii_only, windows=True), r"'\\server\share'")
            self.assertEqual(shown_path("a\n\x1b\u202eb", ascii_only=ascii_only, windows=True), r"'a\n\x1b\u202eb'")
            # A Mac or Linux name can hold a backslash. It must not look like a line break.
            self.assertEqual(shown_path("a\\n", ascii_only=ascii_only, windows=False), r"'a\\n'")
            self.assertEqual(shown_path("a\n", ascii_only=ascii_only, windows=False), r"'a\n'")

    def test_pasted_command_reaches_the_program_unchanged(self):
        folder = self.base / "A & B (50%TEMP%) $HOME `x` it's \u2019 \u00e9^"
        folder.mkdir()
        script = folder / "show args.py"
        script.write_text("import json, sys\nprint(json.dumps(sys.argv[1:]))\n", encoding="utf-8")
        values = [str(folder), "approve", "0123e456", "!x!", ""]
        line = windows_paste_command([sys.executable, "-I", str(script), *values], r"C:\Windows")
        self.assertFalse(line.startswith("&"))
        self.assertEqual(line.count('"'), 2)
        self.assertFalse(set("$`%!") & set(line))
        if os.name != "nt":
            return
        line = paste_command([sys.executable, "-I", str(script), *values[:-1]])
        for shell in (f'cmd.exe /d /s /c "{line}"', ["powershell.exe", "-NoProfile", "-Command", line]):
            result = subprocess.run(shell, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout), values[:-1])

    def test_fix_list_text_encodings(self):
        text = '[{"donor": "\u00e9.mov"}]'
        for raw in (text.encode(), text.encode("utf-8-sig"), b"\xff\xfe" + text.encode("utf-16-le"), b"\xfe\xff" + text.encode("utf-16-be")):
            self.assertEqual(recipe_text(raw), text)
        for raw in (b"\xff\xfe[", b"\xff\xfe\x00\xd8", b"\xff"):
            with self.assertRaises(ValueError):
                recipe_text(raw)

    def test_running_the_tools_leaves_the_program_folder_unchanged(self):
        source = Path(__file__).resolve().parents[1]
        copy = self.base / "installed"
        shutil.copytree(source, copy, ignore=shutil.ignore_patterns("__pycache__", "tests"))
        before = sorted(copy.rglob("*"))
        env = {key: value for key, value in os.environ.items() if key != "PYTHONDONTWRITEBYTECODE"}
        command = [sys.executable, "-I", str(copy / "hotsplice_agent.py"), "--root", str(self.root), "--state", str(self.state),
                   "--hotsplice", str(BINARY)]
        for arguments in (["doctor"], ["setup", "--clients", "claude", "--print"], ["serve"]):
            subprocess.run([*command, *arguments], env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        self.assertEqual(sorted(copy.rglob("*")), before)

    def test_deny_rules_need_no_installed_client(self):
        env = {**os.environ, "PATH": str(self.base), "HOME": str(self.base), "USERPROFILE": str(self.base),
               "APPDATA": str(self.base), "LOCALAPPDATA": str(self.base)}
        result = subprocess.run([*self.workflow.command(), "setup", "--print-deny-rules"], env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        for text in (".claude/settings.local.json", ".codex/rules/", ".gemini/policies/"):
            self.assertIn(text, result.stdout)

    def test_approval_screen_shows_real_paths(self):
        (self.root / "Reel 1").mkdir()
        names = {key: str(Path("Reel 1") / f"{key.lower()}.mov") for key in ("Master", "Donor", "Output")}
        for key in ("Master", "Donor"):
            (self.root / names[key]).touch()
        native_plan = {"version": 2, "first": 0, "end": 1, "donor_first": 0, "pcm_copy": "master",
                       "master": {"sha256": "0" * 64}, "donor": {"sha256": "0" * 64}, "edits": []}
        with patch.object(self.workflow, "native", return_value={"result": native_plan, "plan_text": encode(native_plan)}):
            self.workflow.plan(self.insert_job(), None, names["Master"], names["Donor"], 0, 1, 0, names["Output"])
        with self.workflow.transaction() as db:
            plan_id, = db.execute("SELECT id FROM plans").fetchone()
        screen = io.StringIO()
        screen.isatty = lambda: True
        with (patch.object(sys, "stdin", screen), patch.object(sys, "stdout", screen), patch("builtins.input", side_effect=EOFError),
              self.assertRaises(Refusal) as error):
            self.workflow.approve(plan_id)
        self.assertEqual(error.exception.code, "approval_declined")
        for label, path in {**names, "Workspace": self.root, "CLI": self.workflow.cli}.items():
            self.assertIn(f"{label:<11}'{path}'\n", screen.getvalue())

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

    def test_stdio_refuses_duplicate_fields(self):
        ping = encode({"jsonrpc": "2.0", "id": 3, "method": "ping"})
        duplicate_id = '{"jsonrpc":"2.0","id":1,"id":2,"method":"ping"}'
        duplicate_argument = (r'{"jsonrpc":"2.0","id":2,"method":"tools/call","params":'
                              r'{"name":"timecode","arguments":{"label":"01:00:00:00","l\u0061bel":"01:00:00:03"}}}')
        result = subprocess.run([*self.workflow.command(), "serve"],
                                input="\n".join((duplicate_id, duplicate_argument, ping)) + "\n",
                                text=True, capture_output=True, timeout=10, check=True)
        first, second, last = map(json.loads, result.stdout.splitlines())
        for response, field in ((first, "id"), (second, "label")):
            self.assertIsNone(response["id"])
            self.assertEqual(response["error"]["code"], -32700)
            self.assertIn(f"duplicate JSON field '{field}'", response["error"]["message"])
        self.assertEqual(last, {"jsonrpc": "2.0", "id": 3, "result": {}})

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
            ["--json", "patch", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["splice-many", "master.mov", "fixes.json", "fixed.mov"],
            ["overwrite", "-i", "master.mov", "-patch", "fix.mov", "--in", "0", "--out", "1", "fixed.mov"],
            ["drop-in", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["punch-in", "-i", "master.mov", "-audio", "fix.wav", "fixed.mov"],
            ["--in", "0", "--out", "1", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["--at", "0", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["--json", "--full-decode", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["--picture-check", "ffmpeg", "-i", "master.mov", "-patch", "fix.mov", "fixed.mov"],
            ["--map", "A1.L=A1.L", "-i", "master.mov", "-audio", "fix.wav", "-at", "0", "fixed.mov"],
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

    def test_plain_text_shows_timecode_warning(self):
        warning = "The MXF holds two timecodes and they disagree. Use a zero-based frame."
        media = {"picture": {"codec": "DNxHR HQ", "container": "MXF OP1a", "rate_numerator": 50, "rate_denominator": 1,
                             "width": 1920, "height": 1080}, "frames": 4, "start_timecode": "01:00:00:02"}
        plan = {"plan_id": "p", "message": "Ready to review.", "native": {"result": {}}}

        def shown(data, name):
            with redirect_stdout(io.StringIO()) as out:
                hotsplice_agent.display(data, name)
            return out.getvalue().splitlines()
        self.assertFalse([line for line in shown({"result": media}, "describe") + shown(plan, "plan") if "Warning" in line])
        media["master_timecode_warning"] = plan["native"]["result"]["master_timecode_warning"] = warning
        lines = shown({"result": media}, "describe")
        self.assertEqual(lines[lines.index("Picture timecode starts at 01:00:00:02") + 1], "Warning: " + warning)
        self.assertIn("Warning: " + warning, shown(plan, "plan"))
        self.assertIn("Warning: " + warning, shown({"result": media}, "inspect"))
        applied = {"destination": "out.mxf", "native": plan["native"]}
        self.assertIn("Warning: " + warning, shown({"job_id": "j", "state": "succeeded", "operation": "apply", "result": applied}, "job-status"))
        self.assertIn("Warning: " + warning, shown({"job_id": "j", "state": "succeeded", "operation": "plan", "result": plan}, "job-status"))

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
