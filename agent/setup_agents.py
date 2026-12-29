# SPDX-License-Identifier: GPL-3.0-only
"""Preview and manage project-level agent configurations."""
import base64
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import stat
import subprocess
import sys
import tempfile
import tomllib
import zipfile

from generate_formats import DESCRIPTION, FORMATS, formatted
from managed_approval import ApprovalFailure
from workflow import APPROVAL_LIMIT, ENTRY, INSPECT_TIMEOUT, Refusal, Workflow, digest, encode, shell_command, unsafe

CONFIGS = {
    "claude": (".mcp.json", "mcpServers"),
    "cursor": (".cursor/mcp.json", "mcpServers"),
    "vscode": (".mcp.json", "mcpServers"),
    "devin": (".devin/mcp_config.json", "mcpServers"),
    "gemini": (".gemini/settings.json", "mcpServers"),
    "desktop": (None, "mcpServers"),
}
SKILLS = {
    "claude": ".claude/skills/hotsplice/SKILL.md",
    "codex": ".agents/skills/hotsplice/SKILL.md",
    "cursor": ".cursor/rules/hotsplice.mdc",
    "vscode": ".github/copilot-instructions.md",
    "gemini": "GEMINI.md",
    "windsurf": ".windsurf/rules/hotsplice.md",
    "devin": ".devin/rules/hotsplice.md",
}
COMMANDS = {"claude": "claude", "codex": "codex", "cursor": "cursor", "vscode": "code",
            "gemini": "gemini", "windsurf": "windsurf", "devin": "devin"}
MAC_APPS = {"desktop": "Claude", "cursor": "Cursor", "vscode": "Visual Studio Code", "windsurf": "Windsurf", "devin": "Devin"}


def desktop_config():
    if sys.platform == "darwin":
        return Path.home() / "Library/Application Support/Claude/claude_desktop_config.json"
    if os.name == "nt" and os.environ.get("APPDATA"):
        return Path(os.environ["APPDATA"]) / "Claude/claude_desktop_config.json"
    return None


def detect():
    found = [client for client, command in COMMANDS.items() if shutil.which(command)]
    desktop = desktop_config()
    if desktop and desktop.is_file():
        found.append("desktop")
    if sys.platform == "darwin":
        for client, name in MAC_APPS.items():
            if client not in found and any((base / (name + ".app")).is_dir()
                                           for base in (Path("/Applications"), Path.home() / "Applications")):
                found.append(client)
    elif os.name == "nt":
        local = Path(os.environ.get("LOCALAPPDATA") or Path.home() / "AppData/Local")
        for client, relative in (("cursor", "Programs/cursor/Cursor.exe"),
                                 ("vscode", "Programs/Microsoft VS Code/Code.exe"),
                                 ("windsurf", "Programs/Windsurf/Windsurf.exe"),
                                 ("desktop", "AnthropicClaude/claude.exe")):
            if client not in found and (local / relative).is_file():
                found.append(client)
    return [client for client in found if client != "desktop"]


def data_at(path):
    if path.resolve() != path or path.is_symlink() or (path.exists() and not path.is_file()):
        raise Refusal("config_path", "The setup target must be a regular file in a folder without symbolic links.")
    if not path.exists():
        return None
    limit = (16 if path.name == "setup.json" else 1) * 1024 * 1024
    with path.open("rb") as file:
        data = file.read(limit + 1)
    if len(data) > limit:
        raise Refusal("config_size", "The configuration is too large for automatic setup.")
    return data


def dictionary(data, path):
    def pairs(items):
        result = dict(items)
        if len(result) != len(items):
            raise ValueError("duplicate setting")
        return result

    def nonfinite(value):
        raise ValueError("non-finite setting")

    try:
        config = json.loads(data, object_pairs_hook=pairs, parse_constant=nonfinite) if data else {}
        if not isinstance(config, dict):
            raise ValueError
        return config
    except (ValueError, UnicodeError) as exc:
        raise Refusal("config_format", f"{path.name} must contain a JSON object. Use a clean workspace for setup.") from exc


def cfg_entry(workflow, client):
    command, *args = workflow.command()
    entry = {"command": command, "args": [*args, "serve"]}
    if client in ("vscode", "claude", "cursor", "devin"):
        entry["type"] = "stdio"
    if client == "gemini":
        entry["timeout"] = (INSPECT_TIMEOUT + 10) * 1000
    return entry


def changes_for_setup(workflow, clients, desktop):
    staged = []
    configured = set()
    for client in clients:
        if client in CONFIGS:
            relative, key = CONFIGS[client]
            path = workflow.root / relative if relative else desktop
            if path is None:
                raise Refusal("desktop_path", "Supply --desktop-config for this Claude Desktop installation.")
            original = None if path in configured else data_at(path)
            config = dictionary(original, path)
            entry = cfg_entry(workflow, client)
            table = config.setdefault(key, {})
            if path not in configured:
                if client == "desktop" and isinstance(table, dict) and "hotsplice" in table:
                    print("Keep the existing Claude Desktop registration. Project setup will continue.")
                else:
                    if not isinstance(table, dict) or "hotsplice" in table:
                        raise Refusal("config_conflict", f"{path.name} already has a conflicting server entry. Review it before setup.")
                    table["hotsplice"] = entry
                    new = formatted(config).encode("utf-8")
                    preview = formatted({key: {"hotsplice": entry}})
                    if original is not None:
                        preview = "Reformat existing JSON while keeping its other settings. Save its original bytes privately.\n" + preview
                    staged.append((path, original, new, {"kind": "json", "key": key, "entry": entry,
                                   "new_table": key not in dictionary(original, path)}, preview))
                    configured.add(path)
        elif client == "codex":
            path = workflow.root / ".codex/config.toml"
            original = data_at(path)
            entry = cfg_entry(workflow, client)
            # JSON string/array literals for ordinary local paths are also TOML basic strings/arrays.
            command, args = (json.dumps(entry[key], ensure_ascii=False) for key in ("command", "args"))
            content = f"\n# Hot/Splice setup\n[mcp_servers.hotsplice]\ncommand = {command}\nargs = {args}\n"
            content += f"tool_timeout_sec = {INSPECT_TIMEOUT + 10}\n# End Hot/Splice setup\n"
            new = (original or b"") + content.encode("utf-8")
            try:
                tomllib.loads(new.decode("utf-8"))
            except (ValueError, UnicodeError) as exc:
                raise Refusal("config_conflict", "The Codex config is invalid or already contains Hot/Splice.") from exc
            staged.append((path, original, new, {"kind": "block", "text": content}, content))
        if client in SKILLS:
            relative = SKILLS[client]
            path = workflow.root / relative
            original = data_at(path)
            source = (FORMATS / relative).read_text(encoding="utf-8")
            source = source.replace("python3 AGENT_SCRIPT", shell_command(workflow.command())).replace(
                "Use the companion CLI launcher displayed during setup.", "Use the companion CLI launcher shown below.")
            if client in ("vscode", "gemini"):
                if original and b"<!-- Hot/Splice setup -->" in original:
                    raise Refusal("config_conflict", f"{path.name} already contains Hot/Splice instructions.")
                content = "\n<!-- Hot/Splice setup -->\n" + source + "<!-- End Hot/Splice setup -->\n"
                staged.append((path, original, (original or b"") + content.encode("utf-8"),
                               {"kind": "block", "text": content}, content))
            else:
                if original is not None:
                    raise Refusal("config_conflict", f"{path.name} already exists in {path.parent.name}. Review it before setup.")
                staged.append((path, original, source.encode("utf-8"), {"kind": "file"}, source))
    return staged


def removal(entry):
    path = Path(entry["path"])
    current = data_at(path)
    if current is None:
        return path, current, None, "Already absent."
    if entry["kind"] == "json" and file_digest(current) == entry["installed"] and "original" in entry:
        backup = entry["original"]
        return path, current, base64.b64decode(backup) if backup is not None else None, "Restore the original JSON."
    if entry["kind"] == "file":
        if digest(base64.b64encode(current).decode("ascii")) != entry["installed"]:
            raise Refusal("config_edited", f"{path.name} was edited since setup. Keep it or remove the Hot/Splice section manually.")
        return path, current, None, "Remove the Hot/Splice file."
    if entry["kind"] == "block":
        block = entry["text"].encode("utf-8")
        if current.count(block) == 0 and b"Hot/Splice setup" not in current:
            return path, current, current, "The Hot/Splice section is already absent."
        if current.count(block) != 1:
            raise Refusal("config_edited", f"The Hot/Splice section in {path.name} changed. Review it before uninstalling.")
        new = current.replace(block, b"", 1)
        return path, current, new if new or entry["existed"] else None, "Remove the Hot/Splice section."
    config = dictionary(current, path)
    table = config.get(entry["key"], {})
    if not isinstance(table, dict):
        raise Refusal("config_edited", f"The server section in {path.name} changed. Review it before uninstalling.")
    if "hotsplice" not in table:
        return path, current, current, "The Hot/Splice server is already absent."
    if table["hotsplice"] != entry["entry"]:
        raise Refusal("config_edited", f"The Hot/Splice entry in {path.name} changed. Review it before uninstalling.")
    del table["hotsplice"]
    if not table and entry["new_table"]:
        del config[entry["key"]]
    new = formatted(config).encode("utf-8") if config or entry["existed"] else None
    return path, current, new, "Remove the Hot/Splice server entry."


def file_digest(data):
    return digest(base64.b64encode(data).decode("ascii"))


def write(path, expected, desired):
    if data_at(path) != expected:
        raise Refusal("config_edited", "A setup target changed after preview. Run setup again to review the new configuration.")
    if desired == expected:
        return
    if desired is None:
        path.unlink()
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix=".hotsplice-", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as output:
            if expected is not None and os.name != "nt":
                original = path.stat()
                actual = os.fstat(output.fileno())
                if (original.st_uid, original.st_gid) != (actual.st_uid, actual.st_gid):
                    os.fchown(output.fileno(), original.st_uid, original.st_gid)
                os.fchmod(output.fileno(), stat.S_IMODE(original.st_mode))
            output.write(desired)
        if expected is None:
            os.link(temporary, path)
        elif os.name == "nt":
            import ctypes
            from ctypes import wintypes

            replace = ctypes.WinDLL("kernel32", use_last_error=True).ReplaceFileW
            replace.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                wintypes.DWORD, wintypes.LPVOID, wintypes.LPVOID]
            replace.restype = wintypes.BOOL
            if not replace(str(path), temporary, None, 0, None, None):
                raise ctypes.WinError(ctypes.get_last_error())
        else:
            os.replace(temporary, path)
    finally:
        Path(temporary).unlink(missing_ok=True)


def apply_changes(changes):
    written = []
    try:
        for path, original, new, _ in changes:
            write(path, original, new)
            written.append((path, new, original))
    except (OSError, Refusal) as exc:
        try:
            for path, current, original in reversed(written):
                write(path, current, original)
        except (OSError, Refusal) as rollback:
            raise Refusal("setup_partial", "Setup stopped and could not restore every file. Review the previewed paths.") from rollback
        raise exc


@contextmanager
def setup_lock(state):
    lock = state / "setup.lock"
    try:
        lock.touch(mode=0o600, exist_ok=False)
    except FileExistsError as exc:
        raise Refusal("setup_busy", "Another setup operation is active. If it stopped unexpectedly, remove its setup lock.") from exc
    try:
        yield
    finally:
        lock.unlink()


def confirm(action, verb):
    if not sys.stdin.isatty() or not sys.stdout.isatty():
        raise Refusal("terminal_required", "Run this command in a local terminal to confirm changes, or add --print to preview.")
    code = action + " " + secrets.token_hex(3).upper()
    if input(f"Type {code} to {verb}. ") != code:
        raise Refusal("setup_declined", "Confirmation was declined. No configuration files were changed.")


def print_deny_rules(workflow, clients):
    print("These optional rules target matching companion approvals and native write commands, including direct picture, audio, and batch writes.")
    print("Use a sandbox or an MCP-only client to restrict native writes, including the interactive guide.")
    names = sorted({"hotsplice", "hotsplice.exe", workflow.cli.name})
    operations = ("approve", "apply", "_worker")
    native_write_tokens = ("apply", "_apply-stdin", "splice", "audio", "batch",
                           "-i", "-patch", "-audio", "-at", "-at-sample",
                           "-map-a", "-from-sample", "-samples")
    if "claude" in clients:
        print("\nMerge into .claude/settings.local.json.")
        deny = []
        for tool in ("Bash", "PowerShell"):
            for operation in operations:
                deny.extend((f"{tool}(*hotsplice_agent.py* {operation} *)",
                             f"{tool}(*hotsplice_agent.py* '{operation}' *)",
                             f'{tool}(*hotsplice_agent.py* "{operation}" *)'))
            for name in names:
                for operation in native_write_tokens:
                    deny.extend((f"{tool}(*{name}* {operation} *)", f"{tool}(*{name}* '{operation}' *)",
                                 f'{tool}(*{name}* "{operation}" *)'))
        print(formatted({"permissions": {"deny": deny}}), end="")
    if "codex" in clients:
        print("\nSave in .codex/rules/hotsplice.rules in a trusted project.")
        print("These prefix rules apply to commands Codex checks for execution outside its sandbox.")
        command = workflow.command()
        prefixes = [[*command, operation] for operation in operations]
        script_end = command.index(str(ENTRY)) + 1
        prefixes += [[*command[:script_end], "--json", *command[script_end:], operation] for operation in operations]
        global_flags = ["--json", "--progress", "--verbose"]
        for exe in sorted({*names, str(workflow.cli)}):
            for count in range(len(global_flags) + 1):
                prefixes.append([exe, *([global_flags] * count), list(native_write_tokens)])
        for prefix in prefixes:
            print(f'prefix_rule(pattern = {json.dumps(prefix, ensure_ascii=False)}, decision = "forbidden")')
    if "gemini" in clients:
        print("\nSave in your user .gemini/policies/hotsplice.toml.")
        executable = "|".join(re.escape(name) for name in names)
        # Match the operation as a token, including the quotes used by the PowerShell launcher.
        token = r"[\s'\x22]"
        native = "|".join(re.escape(operation) for operation in native_write_tokens)
        pattern = (r"(?i)(hotsplice_agent[.]py.*" + token + r"(approve|apply|_worker)|("
                   + executable + r").*" + token + "(" + native + r"))(" + token + r"|$)")
        print('[[rule]]\ntoolName = "run_shell_command"')
        print(f"commandRegex = {json.dumps(pattern)}")
        print('decision = "deny"\npriority = 900')
    if not {"claude", "codex", "gemini"}.intersection(clients):
        print("Hot/Splice does not offer a shell deny rule for the selected clients.")


def install(workflow, options):
    if workflow.approval:
        print("Use your local terminal to start system approval.")
        print(APPROVAL_LIMIT)
    else:
        print(APPROVAL_LIMIT)
    clients = list(dict.fromkeys(options.clients or detect()))
    if not clients:
        raise Refusal("clients_missing", "No clients were detected. Choose clients explicitly with --clients.")
    if options.print_deny_rules:
        print_deny_rules(workflow, clients)
        return
    if {"claude", "codex", "gemini"}.intersection(clients):
        print("Add --print-deny-rules to preview optional shell rules for your client.")
    desktop = Path(options.desktop_config).absolute() if options.desktop_config else desktop_config()
    manifest = workflow.state / "setup.json"
    if data_at(manifest) is not None:
        raise Refusal("setup_exists", "This workspace is already set up. Run doctor or uninstall before reinstalling.")
    planned = changes_for_setup(workflow, clients, desktop)
    entries = []
    changes = []
    for path, original, new, record, preview in planned:
        print(f"\n{path}\n{preview.rstrip()}")
        entries.append({**record, "path": str(path), "existed": original is not None,
                        "installed": file_digest(new)})
        if record["kind"] == "json":
            entries[-1]["original"] = base64.b64encode(original).decode("ascii") if original is not None else None
        changes.append((path, original, new, record))
    print(f"\n{manifest}\nTrack these managed entries for uninstall.")
    if options.print:
        return
    confirm("INSTALL", "install")
    workflow.initialize()
    with setup_lock(workflow.state):
        apply_changes([*changes, (manifest, None, encode(entries).encode("ascii"), None)])
    print("Hot/Splice is ready. Open or restart your agent in this workspace.")


def uninstall(workflow, options):
    manifest = workflow.state / "setup.json"
    raw = data_at(manifest)
    if raw is None:
        raise Refusal("setup_missing", "No managed setup was found for this workspace.")
    entries = load_manifest(raw)
    changes = []
    kept = []
    for entry in entries:
        try:
            changes.append(removal(entry))
        except Refusal as error:
            if error.code != "config_edited":
                raise
            print(str(error))
            kept.append(entry)
    for path, _, _, message in changes:
        print(f"\n{path}\n{message}")
    print(f"\n{manifest}\nUpdate the setup record for any edited entries still present.")
    if options.print:
        return
    confirm("REMOVE", "uninstall")
    workflow.initialize()
    with setup_lock(workflow.state):
        apply_changes([*changes, (manifest, raw, encode(kept).encode("ascii") if kept else None, None)])
    print("Removed the unedited Hot/Splice configuration. Review any edited entries shown above.")


def load_manifest(raw):
    try:
        entries = json.loads(raw)
        if not isinstance(entries, list) or len(entries) > 32:
            raise ValueError
        for entry in entries:
            if (entry["kind"] not in ("json", "block", "file") or not isinstance(entry["path"], str)
                    or not Path(entry["path"]).is_absolute() or type(entry["existed"]) is not bool
                    or not re.fullmatch(r"[0-9a-f]{64}", entry["installed"])):
                raise ValueError
            if entry["kind"] == "block" and not isinstance(entry["text"], str):
                raise ValueError
            if entry["kind"] == "json":
                if entry["key"] not in ("mcpServers", "servers") or not isinstance(entry["entry"], dict):
                    raise ValueError
                if entry.get("original") is not None:
                    base64.b64decode(entry["original"], validate=True)
        return entries
    except (KeyError, TypeError, ValueError) as exc:
        raise Refusal("setup_record_damaged", "Move setup.json aside in the private state folder. Review existing client entries before setting up again.") from exc


def doctor(workflow, options):
    workflow.initialize()
    try:
        check = subprocess.run([workflow.cli, "--help"], capture_output=True, timeout=10)
    except subprocess.TimeoutExpired as exc:
        raise Refusal("cli_timeout", "Hot/Splice did not start in time. Check that the executable runs locally.") from exc
    if check.returncode != 0 or b"--json" not in check.stdout or b"check-donor" not in check.stdout:
        raise Refusal("cli_incompatible", "This Hot/Splice CLI lacks the required commands. Rebuild it from a compatible checkout.")
    raw = data_at(workflow.state / "setup.json")
    if raw:
        for entry in load_manifest(raw):
            _, original, new, _ = removal(entry)
            if original is None or original == new:
                raise Refusal("config_missing", "A managed Hot/Splice entry is missing. Uninstall and run setup again.")
    staging = workflow.abandoned_staging()
    message = "Hot/Splice found the CLI and approval folder."
    if staging:
        message += " An interrupted job left private staging. Check the listed folders before removing them."
        if not options.json:
            for folder in staging:
                print(folder)
    message += " Managed client files are present." if raw else " Run setup if you want to connect an MCP client."
    approval_ready = True
    if workflow.approval:
        try:
            workflow.approval.enrollment()
        except ApprovalFailure as exc:
            approval_ready = False
            message += " " + str(exc)
    print(encode({"ready": not staging and approval_ready, "managed_setup": bool(raw), "message": message,
                  "abandoned_staging": staging,
                  "approval_mode": "system" if workflow.approval else "typed"}) if options.json else message)


def bundle(workflow, options):
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+(?:[-+][0-9A-Za-z.-]+)?", options.version):
        raise Refusal("bundle_version", "Supply the existing distribution version in major.minor.patch format.")
    path = Path(options.destination)
    suffix = ".mcpb" if options.kind == "desktop" else ".zip"
    if path.suffix.lower() != suffix:
        raise Refusal("bundle_destination", f"Choose a filename ending in {suffix}.")
    if options.kind == "desktop":
        manifest = {
            "manifest_version": "0.3", "name": "hotsplice", "version": options.version,
            "description": DESCRIPTION, "author": {"name": "PixelTools"}, "license": "GPL-3.0-only",
            "compatibility": {"platforms": ["darwin", "win32"], "runtimes": {"python": ">=3.11,<4.0"}},
            "server": {"type": "python", "entry_point": "hotsplice_agent.py", "mcp_config": {
                "command": "${user_config.python}", "args": ["${__dirname}/hotsplice_agent.py",
                    "--root", "${user_config.workspace}", "--hotsplice", "${user_config.hotsplice}", "serve"]}},
            "user_config": {key: {"type": "directory" if key == "workspace" else "file", "title": title,
                                  "description": title, "required": True}
                            for key, title in (("python", "Python executable"), ("workspace", "Media workspace"),
                                               ("hotsplice", "Hot/Splice executable"))},
        }
        files = {"manifest.json": formatted(manifest)}
        files.update({name: ENTRY.with_name(name).read_bytes() for name in ("hotsplice_agent.py", "workflow.py", "managed_approval.py")})
    else:
        source = FORMATS / "gemini-extension"
        manifest = json.loads((source / "gemini-extension.json.in").read_bytes())
        manifest.update(version=options.version, mcpServers={"hotsplice": cfg_entry(workflow, "gemini")})
        files = {"hotsplice/gemini-extension.json": formatted(manifest),
                 "hotsplice/GEMINI.md": (source / "GEMINI.md").read_bytes()}
    files["LICENSE"] = (ENTRY.parent.parent / "LICENSE").read_bytes()
    try:
        with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as archive:
            for name, data in files.items():
                archive.writestr(name, data)
    except FileExistsError as exc:
        raise Refusal("bundle_destination", "That bundle already exists. Choose a new filename.") from exc
    print("Created a local bundle.")


def run(options):
    workflow = Workflow(options.root, options.hotsplice, options.state, initialize=False)
    {"setup": install, "uninstall": uninstall, "doctor": doctor, "bundle": bundle}[options.command](workflow, options)
    return 0
