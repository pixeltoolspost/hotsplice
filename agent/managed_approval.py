# SPDX-License-Identifier: GPL-3.0-only
"""Client for the administrator-installed Hot/Splice approval helper."""
import ctypes
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import uuid

RECEIPT = re.compile(r"[0-9a-f]{2,8192}")
UNAVAILABLE = ("System approval is unavailable. Use a desktop session with Touch ID, your Mac password or "
               "Windows Hello, or ask your administrator to check Hot/Splice enrollment. "
               "See the agent setup guide for the terminal-only workflow.")
INSTALLATION = "The managed Hot/Splice installation could not be verified. Ask your administrator to repair it."


class ApprovalFailure(Exception):
    pass


def windows_program_files():
    from ctypes import wintypes

    value = ctypes.create_string_buffer(uuid.UUID("905e63b6-c1bf-494e-b29c-65b732d3d21a").bytes_le)
    result = ctypes.c_void_p()
    locate = ctypes.windll.shell32.SHGetKnownFolderPath
    locate.argtypes = (ctypes.c_void_p, wintypes.DWORD, wintypes.HANDLE, ctypes.POINTER(ctypes.c_void_p))
    locate.restype = ctypes.c_long
    if locate(value, 0x400, None, ctypes.byref(result)) != 0:  # KF_FLAG_DEFAULT_PATH
        raise ApprovalFailure(INSTALLATION)
    try:
        return Path(ctypes.wstring_at(result))
    finally:
        ctypes.windll.ole32.CoTaskMemFree(result)


def windows_check_protected(path, directory):
    from ctypes import wintypes

    system = ctypes.WinDLL("kernel32", use_last_error=True)
    create = system.CreateFileW
    create.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    create.restype = wintypes.HANDLE
    close = system.CloseHandle
    close.argtypes = (wintypes.HANDLE,)
    # Open independently for each way the current account could replace this path.
    # A DOS read-only attribute must not mask WRITE_DAC, WRITE_OWNER or parent delete-child.
    replace = (0x10000, 0x40000, 0x80000)
    if directory:
        # The drive root may let users create unrelated directories. All deeper
        # directories on the protected path must also deny adding files or subdirectories.
        content = (0x40,) if path.parent == path else (0x40, 0x2, 0x4, 0x100)
    else:
        content = (0x2, 0x4, 0x100)
    for access in (*replace, *content):
        handle = create(str(path), access, 7, None, 3, 0x02200000, None)
        if handle != ctypes.c_void_p(-1).value:
            close(handle)
            raise ApprovalFailure(INSTALLATION)
        if ctypes.get_last_error() != 5:  # ERROR_ACCESS_DENIED
            raise ApprovalFailure(INSTALLATION)


def check_protected(path):
    for part in (*reversed(path.parents), path):
        info = part.lstat()
        directory = stat.S_ISDIR(info.st_mode)
        if (directory != (part != path) or (not directory and not stat.S_ISREG(info.st_mode))
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ApprovalFailure(INSTALLATION)
        if os.name == "nt":
            windows_check_protected(part, directory)
        elif info.st_uid != 0 or info.st_mode & 0o022 or os.access(part, os.W_OK):
            raise ApprovalFailure(INSTALLATION)


def helper_environment():
    if os.name != "nt":
        return {}
    buffer = ctypes.create_unicode_buffer(32768)
    size = ctypes.windll.kernel32.GetSystemWindowsDirectoryW(buffer, len(buffer))
    if not 0 < size < len(buffer):
        raise ApprovalFailure(INSTALLATION)
    return {"SystemRoot": buffer.value}


class ManagedApproval:
    def __init__(self, root, helper, cli):
        self.root = root
        self.helper = helper
        self.cli = cli

    def enrollment(self):
        enrollment = self.root / "enrollment.txt"
        try:
            check_protected(enrollment)
            with enrollment.open("rb") as source:
                key = source.read(8193).decode("ascii").strip()
            if not RECEIPT.fullmatch(key):
                raise ApprovalFailure(UNAVAILABLE)
            return key
        except (OSError, UnicodeError) as exc:
            raise ApprovalFailure(UNAVAILABLE) from exc

    def invoke(self, operation, statement, receipt=None):
        try:
            payload = {"statement": statement, "enrollment": self.enrollment()}
            if receipt is not None:
                payload["receipt"] = receipt
            packet = json.dumps(payload, ensure_ascii=True, allow_nan=False).encode("ascii")
            if len(packet) > 8 * 1024 * 1024:
                raise ApprovalFailure("This plan is too large for system approval. Choose a shorter picture range.")
            flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" and operation == "verify" else 0
            reply = subprocess.run([self.helper, operation], input=packet, capture_output=True,
                                   timeout=150 if operation == "approve" else 5, cwd=self.root,
                                   env=helper_environment(), creationflags=flags)
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            raise ApprovalFailure(UNAVAILABLE) from exc
        if reply.returncode == 2:
            return None
        if reply.returncode != 0 or len(reply.stdout) > 8193:
            raise ApprovalFailure(UNAVAILABLE)
        if operation == "verify":
            return reply.stdout == b"ok\n" or reply.stdout == b"ok\r\n"
        try:
            value = reply.stdout.decode("ascii").rstrip("\r\n")
        except UnicodeError as exc:
            raise ApprovalFailure(UNAVAILABLE) from exc
        if not RECEIPT.fullmatch(value):
            raise ApprovalFailure(UNAVAILABLE)
        return value

    def approve(self, statement):
        return self.invoke("approve", statement)

    def verify(self, statement, receipt):
        return isinstance(receipt, str) and bool(RECEIPT.fullmatch(receipt)) and self.invoke("verify", statement, receipt)


def discover_approval(entry):
    if sys.platform == "darwin":
        root = Path("/Library/Application Support/PixelTools/HotSplice/approval")
        helper = root / "HotSpliceApproval.app/Contents/MacOS/HotSpliceApproval"
        cli = root / "hotsplice"
    elif os.name == "nt":
        root = windows_program_files() / "PixelTools" / "HotSplice" / "approval"
        helper = root / "HotSpliceApproval.exe"
        cli = root / "hotsplice.exe"
    else:
        return None

    try:
        root.lstat()
    except FileNotFoundError:
        return None
    try:
        if entry != root / "agent/hotsplice_agent.py" or not (sys.flags.isolated and sys.flags.no_site):
            raise ApprovalFailure(INSTALLATION)
        for path in (entry, cli, helper, entry.with_name("workflow.py"), entry.with_name("setup_agents.py"),
                     entry.with_name("generate_formats.py"), entry.with_name("managed_approval.py"),
                     Path(sys.executable).resolve(strict=True)):
            check_protected(path)
    except OSError as exc:
        raise ApprovalFailure(INSTALLATION) from exc
    return ManagedApproval(root, helper, cli)
