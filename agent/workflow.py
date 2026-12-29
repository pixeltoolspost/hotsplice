# SPDX-License-Identifier: GPL-3.0-only
"""Fixed Hot/Splice CLI calls, local approval, and verified publication."""
from contextlib import closing, contextmanager
import errno
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import secrets
import shlex
import shutil
import signal
import sqlite3
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unicodedata

from managed_approval import ApprovalFailure, discover_approval, helper_environment

ENTRY = Path(__file__).with_name("hotsplice_agent.py").resolve()
ACTIVE = ("queued", "running", "cancelling")
DAY = 86_400
WORKER_START_GRACE = 60
INSPECT_TIMEOUT = 14_400
APPROVAL_LIMIT = ("Use a sandboxed agent or an MCP-only client. A terminal confirmation does not prove human presence. "
                  "Keep native writes out of the agent's shell, including apply, direct picture splices (-i ... -patch), "
                  "audio writes (-audio), batch and the interactive guide. Protect approval state and client configuration.")
RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])", re.IGNORECASE)


def shell_command(argv):
    if os.name == "nt":
        return "& " + " ".join("'" + arg.replace("'", "''") + "'" for arg in argv)
    return shlex.join(argv)


@contextmanager
def worker_lock(path):
    with path.open("a+b") as lock:
        try:
            if os.name == "nt":
                import msvcrt

                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            if exc.errno not in (errno.EACCES, errno.EAGAIN, errno.EDEADLK):
                raise
            yield False
        else:
            yield True

MAX_REPLY = 1024 * 1024
DONOR_REFUSALS = {
    "picture_rate_mismatch": "The donor frame rate differs. Export at the master frame rate.",
    "picture_geometry_mismatch": "The donor display size differs. Match the master display size and pixel aspect.",
    "picture_metadata_mismatch": "The donor picture metadata differs. Match the master picture and color settings.",
    "picture_description_mismatch": "The donor picture format differs. Export with the master picture codec and settings.",
    "picture_bitstream_mismatch": "The donor encoding or color differs. Match the master's codec and color settings.",
    "same_input": "The master and donor refer to the same file. Choose a separate donor movie.",
    "donor_exceeds_master": "The donor is longer than the master. Export just the pictures you want to replace.",
    "master_unavailable": "Hot/Splice could not open the master. Check the file path and permissions.",
    "donor_unavailable": "Hot/Splice could not open the donor. Check the file path and permissions.",
    "master_rejected": "Hot/Splice could not read the master as a supported ProRes MOV.",
    "donor_rejected": "Hot/Splice could not read the donor as a supported ProRes MOV.",
}
PHASES = {1: "Preparing inputs", 2: "Writing the new master", 3: "Verifying the movie",
          4: "Preparing to publish", 5: "Finishing the CLI check"}


class Refusal(Exception):
    def __init__(self, code, message, detail=None):
        super().__init__(message)
        self.code = code
        self.detail = detail

    def response(self):
        return {**(self.detail or {}), "code": self.code, "message": str(self)}


def encode(value):
    return json.dumps(value, ensure_ascii=True, separators=(",", ":"), sort_keys=True, allow_nan=False)


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def identity(path):
    info = path.stat()
    return [info.st_dev, info.st_ino]


def unsafe(info):
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def handle(value, kind):
    if not isinstance(value, str) or not re.fullmatch(r"[0-9a-f]{32}", value):
        raise Refusal("unknown_" + kind, f"Choose a {kind} ID returned by Hot/Splice.")
    return value


def default_state(root):
    if os.name == "nt":
        base = Path(os.environ.get("LOCALAPPDATA") or Path.home() / "AppData/Local")
    elif sys.platform == "darwin":
        base = Path.home() / "Library/Application Support"
    else:
        base = Path(os.environ.get("XDG_STATE_HOME") or Path.home() / ".local/state")
    return base / "hotsplice" / "agent" / digest(os.path.normcase(str(root)))[:24]


class Workflow:
    def __init__(self, root, executable, state, *, initialize=True):
        self.root_alias = Path(root).absolute()
        self.root = self.root_alias.resolve(strict=True)
        if not self.root.is_dir():
            raise Refusal("invalid_root", "Choose an existing folder for the media workspace.")
        self.root_identity = identity(self.root)
        try:
            self.approval = discover_approval(ENTRY)
        except ApprovalFailure as exc:
            raise Refusal("approval_unavailable", str(exc)) from exc
        found = self.approval.cli if self.approval else shutil.which(executable or "hotsplice")
        if self.approval and executable and Path(executable).resolve() != Path(found).resolve():
            raise Refusal("managed_cli_required", "Use the native Hot/Splice command installed with system approval.")
        if not found:
            raise Refusal("cli_missing", "Build or install Hot/Splice, then supply its executable with --hotsplice.")
        self.cli = Path(found).resolve(strict=True)
        if os.name == "nt" and self.cli.suffix.lower() != ".exe":
            raise Refusal("cli_missing", "Choose the Hot/Splice .exe file.")
        candidate = Path(state).absolute() if state else default_state(self.root)
        if candidate.resolve().is_relative_to(self.root):
            raise Refusal("state_in_workspace", "Choose a private approval folder outside the media workspace.")
        if candidate.is_symlink():
            raise Refusal("unsafe_state", "Choose a private approval folder without a symbolic link.")
        self.state = candidate.resolve()
        if initialize:
            self.initialize(candidate)

    def initialize(self, candidate=None):
        candidate = self.state if candidate is None else candidate
        candidate.mkdir(mode=0o700, parents=True, exist_ok=True)
        info = candidate.lstat()
        if unsafe(info) or not stat.S_ISDIR(info.st_mode) or (
                os.name != "nt" and (info.st_uid != os.getuid() or info.st_mode & 0o077)):
            raise Refusal("unsafe_state", "Choose a private approval folder that only your account can access.")
        self.state = candidate.resolve(strict=True)
        self.database = self.state / "workflow.sqlite3"
        try:
            fd = os.open(self.database, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
        except FileExistsError:
            info = self.database.lstat()
            if unsafe(info) or not stat.S_ISREG(info.st_mode) or (
                    os.name != "nt" and (info.st_uid != os.getuid() or info.st_mode & 0o077)):
                raise Refusal("unsafe_state", "Keep workflow.sqlite3 private. Restrict it to your account and try again.")
        else:
            os.close(fd)
        with self.transaction() as db:
            db.execute("CREATE TABLE IF NOT EXISTS workspace (scope TEXT NOT NULL)")
            db.execute("CREATE TABLE IF NOT EXISTS plans (id TEXT PRIMARY KEY, body TEXT NOT NULL,"
                       " digest TEXT NOT NULL, state TEXT NOT NULL, created REAL NOT NULL)")
            db.execute("CREATE TABLE IF NOT EXISTS jobs (id TEXT PRIMARY KEY, kind TEXT NOT NULL,"
                       " plan TEXT NOT NULL, state TEXT NOT NULL, updated REAL NOT NULL,"
                       " progress TEXT, result TEXT, error TEXT)")
            for table, fields in (("plans", {"approved": "REAL", "receipt": "TEXT", "apply_job": "TEXT"}),
                                  ("jobs", {"request": "TEXT", "staging": "TEXT", "publication": "TEXT",
                                            "started": "INTEGER"})):
                existing = {row["name"] for row in db.execute(f"PRAGMA table_info({table})")}
                for name, kind in fields.items():
                    if name not in existing:
                        db.execute(f"ALTER TABLE {table} ADD COLUMN {name} {kind}")
            scope = encode([os.path.normcase(str(self.root)), self.root_identity])
            row = db.execute("SELECT scope FROM workspace").fetchone()
            if row is None:
                db.execute("INSERT INTO workspace VALUES (?)", (scope,))
            elif scope != row["scope"]:
                raise Refusal("state_scope", "This approval folder belongs to another workspace. Choose a fresh approval folder.")

    def command(self):
        isolation = ["-I", "-S"] if self.approval else []
        return [sys.executable, *isolation, str(ENTRY), "--root", str(self.root_alias), "--state", str(self.state),
                "--hotsplice", str(self.cli)]

    @contextmanager
    def transaction(self):
        try:
            with closing(sqlite3.connect(self.database, timeout=2)) as db, db:
                db.row_factory = sqlite3.Row
                db.execute("BEGIN IMMEDIATE")
                yield db
        except sqlite3.Error as exc:
            code = getattr(exc, "sqlite_errorcode", 0) & 0xff
            if code in (sqlite3.SQLITE_BUSY, sqlite3.SQLITE_LOCKED):
                raise Refusal("state_busy", "The approval database is busy. Wait a moment and try again.") from exc
            if code in (sqlite3.SQLITE_CORRUPT, sqlite3.SQLITE_NOTADB):
                raise Refusal("state_damaged", "Move workflow.sqlite3 aside in the private state folder and restart.") from exc
            raise

    def path(self, value, output=False):
        def invalid():
            return Refusal("invalid_path", "Use a path inside the media workspace with no links or parent traversal.")
        if not isinstance(value, str) or not 0 < len(value) <= 4096 or any(
                ord(char) < 32 or ord(char) == 127 for char in value):
            raise invalid()
        path = Path(value)
        # Reject Windows drive-relative paths, ADS, UNC/device paths and ambiguous components.
        win = PureWindowsPath(value)
        if win.drive and (os.name != "nt" or not win.is_absolute() or win.drive.startswith("\\")):
            raise invalid()
        if ".." in re.split(r"[/\\]", value) or (os.name != "nt" and "\\" in value):
            raise invalid()
        try:
            if path.is_absolute():
                anchor = self.root_alias if path.is_relative_to(self.root_alias) else self.root
                if anchor.resolve(strict=True) != self.root:
                    raise invalid()
                path = path.relative_to(anchor)
            relative = path
            if not relative.parts or identity(self.root) != self.root_identity:
                raise invalid()
            current = self.root
            for index, part in enumerate(relative.parts):
                if (":" in part or part.endswith((" ", ".")) or RESERVED.fullmatch(part.split(".", 1)[0].rstrip())
                        or part.casefold().startswith(".hotsplice-")):
                    raise invalid()
                current /= part
                final = index == len(relative.parts) - 1
                try:
                    info = current.lstat()
                except FileNotFoundError:
                    if final and output:
                        return current
                    raise Refusal("file_missing", "Choose an existing file or destination folder in the workspace.")
                if unsafe(info) or (not final and not stat.S_ISDIR(info.st_mode)):
                    raise invalid()
                if final:
                    if output:
                        raise Refusal("destination_exists", "That destination is occupied. Choose a new filename.")
                    if not stat.S_ISREG(info.st_mode):
                        raise invalid()
        except (ValueError, OSError) as exc:
            raise invalid() from exc
        return current

    def native(self, args, watch=None, timeout=600, *, input_data=None):
        """The CLI uses stdout for one result and stderr for progress events."""
        flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        with subprocess.Popen([self.cli, "--json", *map(str, args)], cwd=self.root,
                              stdin=subprocess.PIPE if input_data is not None else subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=flags,
                              env=helper_environment() if self.approval else None) as child:
            result = []
            latest = []

            def read_stdout():
                result.append(child.stdout.read(MAX_REPLY + 1))
                while child.stdout.read(64 * 1024):
                    pass  # Drain excess bytes so a producer cannot block on the pipe.

            def read_progress():
                while line := child.stderr.readline(4096):
                    try:
                        event = json.loads(line)
                        if isinstance(event, dict) and event.get("event") == "progress":
                            latest[:] = [event]
                    except (ValueError, UnicodeError):
                        continue  # FFmpeg diagnostics are not progress or a result.

            def write_input():
                try:
                    with child.stdin:
                        child.stdin.write(input_data)
                except OSError:
                    pass  # A closed or failed pipe cannot pass the CLI's canonical-plan check.

            streams = [threading.Thread(target=read_stdout), threading.Thread(target=read_progress)]
            if input_data is not None:
                streams.append(threading.Thread(target=write_input))
            for stream in streams:
                stream.start()
            deadline = time.monotonic() + timeout
            try:
                while child.poll() is None:
                    if result and len(result[0]) > MAX_REPLY:
                        raise Refusal("cli_response", "Hot/Splice returned more data than this client supports.")
                    if watch:
                        watch(latest[-1] if latest else None)
                    if time.monotonic() >= deadline:
                        raise Refusal("timed_out", "Hot/Splice reached its time limit. Check that the media drive is responding, then retry.")
                    time.sleep(0.15)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=10)
                for stream in streams:
                    stream.join()
            try:
                if not result or len(result[0]) > MAX_REPLY:
                    raise ValueError
                data = json.loads(result[0])
                if (type(data) is not dict or data.get("version") != 1
                        or type(data.get("status")) is not int or (child.returncode == 0) != (data["status"] == 0)):
                    raise ValueError
            except (ValueError, UnicodeError) as exc:
                raise Refusal("cli_response", "Hot/Splice returned no valid result. Run doctor and check the CLI build.") from exc
            if data["status"] != 0:
                detail = data.get("result")
                if isinstance(detail, dict) and isinstance(detail.get("reason_code"), str):
                    code = detail["reason_code"]
                    reason = DONOR_REFUSALS.get(code, "The donor did not match the master. Check the returned render settings.")
                    raise Refusal(code, reason, data)
                message = data.get("message") or "Hot/Splice refused this operation."
                if "stale, edited or noncanonical plan" in message:
                    raise Refusal("input_changed", "The approved inputs changed. Create and approve a fresh plan.", data)
                if "invalid half-open range" in message:
                    raise Refusal("invalid_range", "Use a range that fits both files, with an exclusive end frame.", data)
                data["cli_message"] = message
                raise Refusal("cli_refused", "Hot/Splice refused this operation. Review the CLI details and adjust the inputs.", data)
            return data

    def plan(self, job, watch, master, donor, first, end, donor_first, destination, full_decode=False):
        if first >= end:
            raise Refusal("invalid_range", "The exclusive end frame must be greater than the first frame.")
        m = self.path(master)
        d = self.path(donor)
        target = self.path(destination, output=True)
        parent = identity(target.parent)
        cli_digest = self.binary_digest()
        native = self.native(["plan", m, d, first, end, donor_first], watch, timeout=86_400)
        if cli_digest != self.binary_digest():
            raise Refusal("plan_changed", "The CLI changed during planning. Create a fresh plan.")
        planned = native.get("result")
        if (not isinstance(planned, dict) or planned.get("pcm_copy") != "master"
                or (planned.get("first"), planned.get("end"), planned.get("donor_first")) != (first, end, donor_first)
                or not all(isinstance(planned.get(role), dict) and re.fullmatch(
                    r"[0-9a-f]{64}", planned[role].get("sha256", "")) for role in ("master", "donor"))
                or any(edit.get("kind") != "picture" for edit in planned.get("edits", []))
                or not isinstance(native.get("plan_text"), str)):
            raise Refusal("cli_plan_schema", "This CLI plan format is not supported. Run doctor with a compatible CLI build.")
        if self.path(destination, output=True) != target or identity(target.parent) != parent:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
        if encode(json.loads(native["plan_text"])) != encode(planned):
            raise Refusal("cli_plan_schema", "The saved CLI plan disagrees with the returned plan. Run doctor.")
        fields = {"master": str(m), "donor": str(d), "destination": str(target), "parent": parent,
                  "first": first, "end": end, "donor_first": donor_first, "channels": "retain_all_master",
                  "full_decode": full_decode, "native": native, "cli": str(self.cli),
                  "cli_sha256": cli_digest}
        body = encode(fields)
        plan_id = secrets.token_hex(16)
        now = time.time()
        with self.transaction() as db:
            self.checkpoint(db, job)
            db.execute("DELETE FROM plans WHERE created < ? AND state IN ('pending','revoked')", (now - DAY,))
            if db.execute("SELECT count(*) FROM plans").fetchone()[0] >= 512:
                db.execute("DELETE FROM plans WHERE id = (SELECT plans.id FROM plans WHERE "
                           "(plans.state IN ('pending','revoked','used') OR "
                           "(plans.state='approved' AND coalesce(plans.approved,plans.created) < ?)) "
                           "AND NOT EXISTS (SELECT 1 FROM jobs WHERE jobs.plan=plans.id "
                           "AND jobs.state IN ('queued','running','cancelling')) "
                           "ORDER BY CASE plans.state WHEN 'used' THEN 1 ELSE 0 END, plans.created LIMIT 1)",
                           (now - 30 * DAY,))
            if db.execute("SELECT count(*) FROM plans").fetchone()[0] >= 512:
                raise Refusal("plan_limit", "This workspace has too many approvals. Revoke an unused approval.")
            db.execute("INSERT INTO plans(id,body,digest,state,created) VALUES (?, ?, ?, 'pending', ?)",
                       (plan_id, body, digest(body), now))
            argv = [*self.command(), "approve", plan_id]
            public = {"plan_id": plan_id, "state": "approval_required", "native": self.public_result(native),
                      "approval_command": argv, "terminal_command": shell_command(argv),
                      "message": ("Run the command in your local terminal to review the plan and open system approval."
                                  if self.approval else
                                  "Review the picture plan in a separate local terminal before applying it.")}
            self.complete(db, job, public)

    def public_result(self, native):
        result = {key: value for key, value in native.items() if key != "plan_text"}

        def paths(value):
            if isinstance(value, dict):
                return {key: (relative(item) if key == "path" and isinstance(item, str) else paths(item))
                        for key, item in value.items()}
            if isinstance(value, list):
                return [paths(item) for item in value]
            return value

        def relative(value):
            path = Path(value)
            if path.is_absolute():
                return str(path.relative_to(self.root)) if path.is_relative_to(self.root) else path.name
            return value

        return paths(result)

    @staticmethod
    def complete(db, job, result):
        db.execute("UPDATE jobs SET state='succeeded', result=?, updated=? WHERE id=?",
                   (encode(result), time.time(), job))

    def binary_digest(self):
        with self.cli.open("rb") as file:
            return hashlib.file_digest(file, "sha256").hexdigest()

    def get_plan(self, db, plan_id, *, verify=False):
        row = db.execute("SELECT * FROM plans WHERE id = ?", (handle(plan_id, "plan"),)).fetchone()
        now = time.time()
        if row is None or not 0 < row["created"] <= now:
            raise Refusal("unknown_plan", "That plan was not found. Create a fresh plan.")
        stamp = row["approved"] or row["created"]
        if not verify and row["state"] != "used" and not now - DAY < stamp <= now:
            raise Refusal("unknown_plan", "That plan expired. Create a fresh plan.")
        if digest(row["body"]) != row["digest"]:
            raise Refusal("plan_changed", "The saved plan changed. Create a fresh plan.")
        try:
            body = json.loads(row["body"])
            types = {"master": str, "donor": str, "destination": str, "parent": list, "first": int, "end": int,
                     "donor_first": int, "full_decode": bool, "native": dict, "cli": str, "cli_sha256": str}
            if any(type(body[key]) is not kind for key, kind in types.items()):
                raise ValueError
            if body["channels"] != "retain_all_master" or not isinstance(body["native"]["plan_text"], str):
                raise ValueError
        except (KeyError, TypeError, ValueError) as exc:
            raise Refusal("plan_damaged", "The saved plan is damaged. Create a fresh plan.") from exc
        if body["cli"] != str(self.cli) or body["cli_sha256"] != self.binary_digest():
            raise Refusal("plan_changed", "The CLI used to create this plan changed. Create a fresh plan.")
        return row, body

    def revoke(self, plan_id):
        with self.transaction() as db:
            row, _ = self.get_plan(db, plan_id)
            if row["state"] not in ("approved", "pending"):
                raise Refusal("approval_used", "This plan is no longer available to revoke.")
            db.execute("UPDATE plans SET state='revoked' WHERE id=?", (plan_id,))
        return {"plan_id": plan_id, "state": "revoked", "message": "The plan was revoked."}

    def approval_statement(self, row, body, stamp):
        try:
            native = json.loads(body["native"]["plan_text"])
            if (native["pcm_copy"] != "master" or body["channels"] != "retain_all_master"
                    or any(type(native[key]) is not int or native[key] != body[key]
                           for key in ("first", "end", "donor_first"))
                    or any(Path(native[role]["path"]) != Path(body[role]) for role in ("master", "donor"))
                    or len(native["edits"]) != 1 or native["edits"][0]["kind"] != "picture"
                    or any(native["edits"][0][key] != body[key] for key in ("first", "end", "donor_first"))):
                raise ValueError
            for role in ("master", "donor", "destination"):
                if self.path(body[role], output=role == "destination") != Path(body[role]):
                    raise ValueError
                if len(body[role]) > 240 or any(unicodedata.category(char).startswith("C") for char in body[role]):
                    raise Refusal("approval_display", "Choose shorter paths with visible characters for system approval.")
        except (KeyError, TypeError, ValueError) as exc:
            raise Refusal("plan_damaged", "The plan cannot be reviewed for system approval. Create a fresh plan.") from exc
        return encode({"purpose": "HotSplice picture approval v1", "plan_id": row["id"], "state": str(self.state),
                       "approved": stamp, "body": row["body"]})

    def check_managed_approval(self, row, body):
        if not self.approval:
            return
        stamp = row["approved"]
        now = time.time()
        if (type(stamp) in (int, float) and now - DAY < stamp <= now and stamp == int(stamp) and row["receipt"]):
            statement = self.approval_statement(row, body, int(stamp))
            try:
                if self.approval.verify(statement, row["receipt"]):
                    return
            except ApprovalFailure as exc:
                raise Refusal("approval_unavailable", str(exc)) from exc
        raise Refusal("approval_required", "Review this exact plan and complete system approval before applying it.")

    def approve(self, plan_id):
        if not sys.stdin.isatty() or not sys.stdout.isatty():
            raise Refusal("terminal_required", "Open a separate local terminal to review and approve the plan.")
        with self.transaction() as db:
            row, body = self.get_plan(db, plan_id)
            if row["state"] != "pending":
                raise Refusal("approval_used", "This plan has already been approved or used. Create a fresh plan if needed.")
        if self.approval:
            stamp = int(time.time())
            statement = self.approval_statement(row, body, stamp)
            try:
                receipt = self.approval.approve(statement)
                if receipt and not self.approval.verify(statement, receipt):
                    raise ApprovalFailure("System approval could not be verified. Ask your administrator to check enrollment.")
            except ApprovalFailure as exc:
                raise Refusal("approval_unavailable", str(exc)) from exc
            if not receipt:
                raise Refusal("approval_declined", "The plan was left unapproved.")
            self.save_approval(plan_id, row["digest"], stamp, receipt)
            print("Approved for one apply.")
            return
        print(APPROVAL_LIMIT)
        first, end, donor_first = (body[key] for key in ("first", "end", "donor_first"))
        print(f"Master     {str(Path(body['master']).relative_to(self.root))!r}")
        print(f"Donor      {str(Path(body['donor']).relative_to(self.root))!r}")
        print(f"Picture    Master frames {first} to {end - 1}, donor frames {donor_first} to {donor_first + end - first - 1}")
        for edit in body["native"]["result"].get("edits", []):
            if "first_timecode" in edit and "last_timecode" in edit:
                print(f"Timecode   {edit['first_timecode']} to {edit['last_timecode']} (inclusive)")
        print("Audio      Keep all master channels")
        print(f"Output     {str(Path(body['destination']).relative_to(self.root))!r}")
        print("Verify     " + ("Every picture" if body["full_decode"] else "Patch and adjacent pictures"))
        challenge = "APPROVE " + secrets.token_hex(3).upper()
        if input(f"Type {challenge} to approve this plan. ") != challenge:
            raise Refusal("approval_declined", "The plan was left unapproved.")
        self.save_approval(plan_id, row["digest"], time.time(), None)
        print("Approved for one apply.")

    def save_approval(self, plan_id, reviewed_digest, stamp, receipt):
        with self.transaction() as db:
            current, _ = self.get_plan(db, plan_id)
            if current["state"] != "pending" or current["digest"] != reviewed_digest:
                raise Refusal("plan_changed", "The plan changed during review. Create a fresh plan.")
            db.execute("UPDATE plans SET state='approved', approved=?, receipt=? WHERE id=?", (stamp, receipt, plan_id))

    def submit(self, kind, plan_id="", request=None):
        now = time.time()
        job = secrets.token_hex(16)
        with self.transaction() as db:
            self.expire_jobs(db, now)
            if kind != "plan":
                row, body = self.get_plan(db, plan_id, verify=kind == "verify")
            if kind == "apply":
                if row["state"] == "used":
                    raise Refusal("approval_used", "This approval has been used. Create and approve a fresh plan.")
                if row["state"] != "approved":
                    raise Refusal("approval_required", "Approve this plan in a separate local terminal before applying it.")
                self.check_managed_approval(row, body)
            count = db.execute("SELECT count(*) FROM jobs WHERE state IN ('queued','running','cancelling')").fetchone()[0]
            if db.execute("SELECT count(*) FROM jobs").fetchone()[0] >= 512:
                oldest = db.execute("SELECT id FROM jobs WHERE state NOT IN ('queued','running','cancelling') "
                                    "AND staging IS NULL ORDER BY updated LIMIT 1").fetchone()
                if oldest:
                    db.execute("DELETE FROM jobs WHERE id=?", (oldest["id"],))
                    (self.state / (oldest["id"] + ".lock")).unlink(missing_ok=True)
            if count >= 4 or db.execute("SELECT count(*) FROM jobs").fetchone()[0] >= 512:
                raise Refusal("jobs_busy", "The workspace job limit was reached. Wait for active jobs or review staging in doctor.")
            if kind == "apply":
                db.execute("UPDATE plans SET state='used', apply_job=? WHERE id=?", (job, plan_id))
            db.execute("INSERT INTO jobs(id,kind,plan,state,updated,request) VALUES (?, ?, ?, 'queued', ?, ?)",
                       (job, kind, plan_id, now, encode(request) if request is not None else None))
        try:
            options = {"creationflags": subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP} if (
                os.name == "nt") else {"start_new_session": True}
            worker = subprocess.Popen([*self.command(), "_worker", job], cwd=self.root,
                                      stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                      stderr=subprocess.DEVNULL, env=helper_environment() if self.approval else None,
                                      **options)
            threading.Thread(target=worker.wait, daemon=True).start()
        except OSError as exc:
            self.failure(job, Refusal("worker_start", "The job could not start. Run doctor before trying again."))
            raise Refusal("worker_start", "The job could not start. Run doctor before trying again.") from exc
        return {"job_id": job, "state": "queued"}

    def expire_jobs(self, db, now):
        rows = db.execute("SELECT * FROM jobs WHERE state IN ('queued','running','cancelling')").fetchall()
        for row in rows:
            if not row["started"] and row["state"] != "cancelling" and now - row["updated"] < WORKER_START_GRACE:
                continue
            with worker_lock(self.state / (row["id"] + ".lock")) as free:
                if not free:
                    continue
                if self.reconcile_publication(db, row):
                    continue
                self.finish_failed_job(db, row, Refusal(
                    "worker_lost", "The worker exited. Check the destination and run doctor."),
                    cancelled=row["state"] == "cancelling" and not row["started"])
        for row in db.execute("SELECT id,staging FROM jobs WHERE state NOT IN ('queued','running','cancelling') "
                              "AND staging IS NOT NULL").fetchall():
            if not Path(row["staging"]).exists():
                db.execute("UPDATE jobs SET staging=NULL WHERE id=?", (row["id"],))
        expired = db.execute("SELECT id FROM jobs WHERE state NOT IN ('queued','running','cancelling') "
                             "AND updated < ? AND staging IS NULL", (now - DAY,)).fetchall()
        for row in expired:
            db.execute("DELETE FROM jobs WHERE id=?", (row["id"],))
            (self.state / (row["id"] + ".lock")).unlink(missing_ok=True)

    def reconcile_publication(self, db, row):
        if not row["publication"]:
            return False
        try:
            record = json.loads(row["publication"])
            target = self.path(record["destination"])
            info = target.stat()
            if ([info.st_dev, info.st_ino] != record["identity"]
                    or info.st_size != record["size"] or info.st_mtime_ns != record["modified_ns"]):
                return False
        except (OSError, Refusal, ValueError, KeyError, TypeError):
            return False
        self.complete(db, row["id"], record["result"])
        return True

    def abandoned_staging(self):
        with self.transaction() as db:
            self.expire_jobs(db, time.time())
            rows = db.execute("SELECT staging FROM jobs WHERE state IN ('failed','cancelled','succeeded') "
                              "AND staging IS NOT NULL").fetchall()
            paths = [Path(row["staging"]) for row in rows]
        return [str(path) for path in paths if path.is_dir() and not path.is_symlink()]

    def get_job(self, db, job):
        row = db.execute("SELECT * FROM jobs WHERE id=?", (handle(job, "job"),)).fetchone()
        if row is None:
            raise Refusal("unknown_job", "That job was not found. Use the job ID Hot/Splice returned.")
        return row

    def status(self, job, cancel=False):
        now = time.time()
        with self.transaction() as db:
            row = self.get_job(db, job)
            if cancel and row["state"] in ("queued", "running"):
                if row["started"]:
                    db.execute("UPDATE jobs SET state='cancelling', updated=? WHERE id=?", (now, job))
                else:
                    with worker_lock(self.state / (job + ".lock")) as free:
                        if free:
                            self.finish_failed_job(db, row, None, cancelled=True)
                        else:
                            db.execute("UPDATE jobs SET state='cancelling', updated=? WHERE id=?", (now, job))
            self.expire_jobs(db, now)
            row = self.get_job(db, job)
            result = {"job_id": job, "operation": row["kind"], "state": row["state"]}
            for field in ("progress", "result", "error"):
                if row[field] is not None:
                    result[field] = json.loads(row[field])
        return result

    def failure(self, job, error):
        with self.transaction() as db:
            row = self.get_job(db, job)
            if row["state"] in ACTIVE and not self.reconcile_publication(db, row):
                cancelled = row["state"] == "cancelling" or error.code == "cancelled"
                self.finish_failed_job(db, row, error, cancelled=cancelled)

    @staticmethod
    def finish_failed_job(db, row, error, *, cancelled):
        db.execute("UPDATE jobs SET state=?, error=?, updated=? WHERE id=?",
                   ("cancelled" if cancelled else "failed", None if cancelled else encode(error.response()),
                    time.time(), row["id"]))
        if row["kind"] == "apply" and not row["started"]:
            # A worker cannot touch media until it commits the started marker under this lock.
            db.execute("UPDATE plans SET state='approved', apply_job=NULL WHERE id=? AND state='used' "
                       "AND (apply_job=? OR apply_job IS NULL)", (row["plan"], row["id"]))

    def checkpoint(self, db, job):
        state = self.get_job(db, job)["state"]
        if state == "cancelling":
            raise Refusal("cancelled", "The job was cancelled.")
        if state != "running":
            raise Refusal("worker_lost", "The job is no longer active.")

    def worker(self, job):
        with worker_lock(self.state / (handle(job, "job") + ".lock")) as acquired:
            if not acquired:
                return
            self.work(job)

    def work(self, job):
        def stop(_signum, _frame):
            raise Refusal("cancelled", "The worker was asked to stop.")

        signal.signal(signal.SIGTERM, stop)
        try:
            with self.transaction() as db:
                row = self.get_job(db, job)
                if row["state"] == "cancelling":
                    raise Refusal("cancelled", "The job was cancelled.")
                if row["state"] != "queued":
                    return
                kind = row["kind"]
                if kind == "plan":
                    body = json.loads(row["request"])
                else:
                    plan, body = self.get_plan(db, row["plan"], verify=kind == "verify")
                    if kind == "apply" and self.approval:
                        self.check_managed_approval(plan, body)
                        if plan["state"] != "used" or plan["apply_job"] != job:
                            raise Refusal("approval_required", "Use the apply job created for this approved plan.")
                db.execute("UPDATE jobs SET state='running', updated=?, started=1 WHERE id=?", (time.time(), job))
            self.run_job(job, kind, body)
        except Refusal as error:
            self.failure(job, error)
        except (ValueError, KeyError, TypeError, OSError, sqlite3.Error):
            self.failure(job, Refusal("local_io", "The job could not access a local file. Check paths, permissions and free space."))

    def run_job(self, job, kind, body):
        previous_progress = None
        updated_at = time.monotonic()

        def watch(event):
            nonlocal previous_progress, updated_at
            progress = None
            if event:
                progress = {"phase": PHASES.get(event.get("phase"), "Working")}
                for name in ("percent", "seconds_remaining"):
                    if type(event.get(name)) is int:
                        progress[name] = event[name]
            now = time.monotonic()
            with self.transaction() as db:
                self.checkpoint(db, job)
                if progress != previous_progress or now - updated_at >= 5:
                    db.execute("UPDATE jobs SET updated=?, progress=? WHERE id=?",
                               (time.time(), encode(progress) if progress else None, job))
                    previous_progress, updated_at = progress, now

        if kind == "plan":
            self.plan(job, watch, **body)
            return
        self.path(body["master"])
        self.path(body["donor"])
        target = self.path(body["destination"], output=kind == "apply")
        parent = body["parent"]
        if identity(target.parent) != parent:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")

        base = target.parent if kind == "apply" else self.state
        try:
            temporary = tempfile.TemporaryDirectory(prefix=".hotsplice-", dir=base)
        except PermissionError as exc:
            raise Refusal("destination_not_writable", "Choose a destination folder you can write to.") from exc
        with temporary as directory:
            stage = Path(directory)
            with self.transaction() as db:
                self.checkpoint(db, job)
                db.execute("UPDATE jobs SET staging=? WHERE id=?", (directory, job))
            plan_text = body["native"]["plan_text"]
            options = ["--full-decode"] if body["full_decode"] else []
            candidate = stage / "candidate.mov" if kind == "apply" else target
            if kind == "apply" and self.approval:
                result = self.native(["_apply-stdin", "--progress", *options, candidate], watch, timeout=21_600,
                                     input_data=plan_text.encode("utf-8"))
            else:
                plan = stage / "plan.json"
                plan.write_text(plan_text + "\n", encoding="utf-8", newline="\n")
                result = self.native([kind, "--progress", *options, plan, candidate], watch, timeout=21_600)
            final = {"native": self.public_result(result), "destination": str(target.relative_to(self.root))}
            if kind == "apply":
                info = candidate.stat()
                record = {"destination": final["destination"], "identity": [info.st_dev, info.st_ino],
                          "size": info.st_size, "modified_ns": info.st_mtime_ns, "result": final}
                with self.transaction() as db:
                    self.checkpoint(db, job)
                    db.execute("UPDATE jobs SET publication=? WHERE id=?", (encode(record), job))
            with self.transaction() as db:
                self.checkpoint(db, job)
                if kind == "apply":
                    self.publish(candidate, target, parent)
                self.complete(db, job, final)
        with self.transaction() as db:
            db.execute("UPDATE jobs SET staging=NULL, publication=NULL WHERE id=?", (job,))

    def publish(self, candidate, target, parent):
        info = candidate.lstat()
        if unsafe(info) or not stat.S_ISREG(info.st_mode):
            raise Refusal("publication_failed", "The verified movie is no longer available to publish.")
        self.path(str(target), output=True)
        if identity(target.parent) != parent:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
        try:
            if os.name == "nt":
                # On Windows rename fails if the destination exists. Moving on the same
                # volume avoids unlinking a read-only hard link to the verified movie.
                os.rename(candidate, target)
            else:
                flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
                fd = os.open(target.parent, flags)
                try:
                    info = os.fstat(fd)
                    if [info.st_dev, info.st_ino] != parent:
                        raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
                    stage = os.open(candidate.parent.name, flags, dir_fd=fd)
                    try:
                        os.link(candidate.name, target.name, src_dir_fd=stage, dst_dir_fd=fd, follow_symlinks=False)
                        os.unlink(candidate.name, dir_fd=stage)
                    finally:
                        os.close(stage)
                finally:
                    os.close(fd)
        except FileExistsError as exc:
            raise Refusal("destination_exists", "That destination is occupied. Choose a new filename.") from exc
        except OSError as exc:
            raise Refusal("publication_failed", "Could not publish the verified movie. Check destination permissions and use a supported local filesystem.") from exc
