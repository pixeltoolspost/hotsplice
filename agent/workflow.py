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
                  "audio writes (-audio), splice-many, batch and the interactive guide. Protect approval state and client configuration.")
RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])", re.IGNORECASE)


# Command Prompt or PowerShell reads these inside quotes. PowerShell treats curly quotes as quotes too.
SHELL_ACTIVE = "$`%!'\"\u2018\u2019\u201a\u201b\u201c\u201d\u201e"


def shell_command(argv):
    if os.name == "nt":
        return "& " + " ".join("'" + arg.replace("'", "''") + "'" for arg in argv)
    return shlex.join(argv)


def windows_paste_command(argv, system_root):
    """Build one line that works pasted into both Command Prompt and Windows PowerShell.

    PowerShell runs a quoted program only after &, which Command Prompt rejects. So the line starts PowerShell by its
    full path, which also can't pick up a program planted in the media folder. Characters either shell would change,
    such as % and $, are passed as character codes.
    """
    def word(text):
        parts = [f"[char]{ord(part)}" if part in SHELL_ACTIVE else f"'{part}'"
                 for part in re.split(f"([{re.escape(SHELL_ACTIVE)}])", text) if part] or ["''"]
        if len(parts) == 1 and parts[0].startswith("'"):
            return parts[0]
        return "(" + "+".join(["''", *parts]) + ")"

    shell = rf"{system_root}\System32\WindowsPowerShell\v1.0\powershell.exe"
    return f'{shell} -NoProfile -Command "& {" ".join(map(word, argv))}"'


def paste_command(argv):
    if os.name == "nt":
        return windows_paste_command(argv, os.environ.get("SystemRoot") or r"C:\Windows")
    return shlex.join(argv)


def recipe_text(raw):
    """Decode a fix list. Windows PowerShell 5.1 saves redirected text as UTF-16 with a byte order mark."""
    return raw.decode("utf-16" if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else "utf-8-sig")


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
STATE_PATIENCE = 10
WORKER_STATE_PATIENCE = 60
DONOR_REFUSALS = {
    "picture_rate_mismatch": "The donor frame rate differs. Export at the master frame rate.",
    "picture_geometry_mismatch": "The donor display size differs. Match the master display size and pixel aspect.",
    "picture_metadata_mismatch": "The donor picture metadata differs. Match the master picture and color settings.",
    "picture_description_mismatch": "The donor picture format differs. Export with the master picture codec and settings.",
    "picture_bitstream_mismatch": "The donor encoding or color differs. Match the master's codec, quality and color settings.",
    "same_input": "The master and donor refer to the same file. Choose a separate donor movie.",
    "donor_exceeds_master": "The donor is longer than the master. Export just the pictures you want to replace.",
    "master_unavailable": "Hot/Splice could not open the master. Check the file path and permissions.",
    "donor_unavailable": "Hot/Splice could not open the donor. Check the file path and permissions.",
    "container_mismatch": "The master and donor use different containers. Export the donor in the master's container.",
    "picture_codec_mismatch": "The donor codec differs. Export with the master picture codec and settings.",
    "master_rejected": "Hot/Splice could not read the master as a compatible movie.",
    "donor_rejected": "Hot/Splice could not read the donor as a compatible movie.",
}
MOVIE_NAMES = {"QuickTime MOV": (".mov", ".qt"), "MP4": (".mp4", ".m4v"), "MXF": (".mxf",)}
# Sample entries whose pictures depend on each other, with the deepest pictures Hot/Splice accepts.
DEPENDENT_PICTURES = {"avc1": ("H.264", 10), "hvc1": ("H.265", 12), "hev1": ("H.265", 12)}

# MXF codecs whose stored pictures are compared without decoding, with their bit depths and color sampling.
D10_MXF = {f"D-10 / IMX {rate}": ((8,), ("4:2:2",)) for rate in (30, 40, 50)}
UNDECODED_MXF = {**D10_MXF, "MPEG-2": ((8,), ("4:2:0", "4:2:2")), "AVC-Intra 50": ((10,), ("4:2:0",)),
                 "AVC-Intra 100": ((10,), ("4:2:2",)), "AVC-Intra 200": ((10,), ("4:2:2",)),
                 "AVC-Intra 300": ((10,), ("4:2:2",)), "AVC-Intra 480": ((10,), ("4:2:2",)),
                 "AVC-Intra (XAVC-I 250 Mb/s)": ((10,), ("4:2:2",)),
                 "JPEG 2000": ((8, 10, 12, 16), ("4:2:0", "4:2:2", "4:4:4", "RGB 4:4:4"))}


def undecoded(picture):
    """Whether Hot/Splice has no decoder for these pictures."""
    return picture.get("sample_entry") in DEPENDENT_PICTURES or (
        picture.get("container") == "MXF OP1a" and picture.get("codec") in UNDECODED_MXF)


def levels_refusal(warning):
    """An agent can't accept a levels change, so tell it who can."""
    return (warning + "\nAn agent can't accept this. If the change is intended, a person can write the fix "
            "in a terminal and accept it there.")


MXF_WRAPPING = {"MXF OP1a": "frame", "MXF OP-Atom": "clip"}
PRORES = ("ProRes 422 Proxy", "ProRes 422 LT", "ProRes 422", "ProRes 422 HQ", "ProRes 4444", "ProRes 4444 XQ")
PHASES = {1: "Preparing inputs", 2: "Writing the new master", 3: "Verifying the movie",
          4: "Preparing to publish", 5: "Finishing the CLI check"}


def valid_picture_contract(picture):
    if picture.get("sample_entry") in DEPENDENT_PICTURES:
        codec, deepest = DEPENDENT_PICTURES[picture["sample_entry"]]
        depth = picture.get("bit_depth")
        return (picture.get("codec") == codec and type(depth) is int and 8 <= depth <= deepest
                and picture.get("chroma") in ("4:2:0", "4:2:2", "4:4:4") and picture.get("alpha") is False
                and not {"cid", "container_bit_depth", "pixel_format"} & picture.keys())
    if picture.get("sample_entry") == "CFHD":
        depth, chroma = picture.get("bit_depth"), picture.get("chroma")
        alpha, pixel = picture.get("alpha"), picture.get("pixel_format")
        return (picture.get("codec") == "CineForm" and type(depth) is int and "cid" not in picture
                and ((depth == 10 and chroma == "4:2:2" and alpha is False and pixel is None)
                     or (depth == 12 and chroma == "4:4:4"
                         and ((alpha is False and pixel == "RGB") or (alpha is True and pixel == "RGBA")))))
    return (picture.get("sample_entry") in ("AVdn", "AVdh")
            and type(picture.get("cid")) is int and picture.get("bit_depth") in (8, 10, 12)
            and ("container_bit_depth" not in picture
                 or (picture["bit_depth"], picture["container_bit_depth"]) in ((8, 12), (10, 12), (12, 10))))


def valid_movie_picture(picture):
    """Only H.264 and H.265 plans can come from an MP4."""
    containers = ("QuickTime MOV", "MP4") if picture.get("sample_entry") in DEPENDENT_PICTURES else ("QuickTime MOV",)
    return picture.get("container") in containers and valid_picture_contract(picture)


def verification_scope(body, adjacent):
    """Say what the check covers. Some pictures are compared without decoding them."""
    plan = body["native"]["result"]
    picture = plan.get("picture") or {}
    if (picture.get("codec") in D10_MXF and plan.get("version") == 4 and "picture_check" not in body
            and all(edit["kind"] == "audio" for edit in plan["edits"])):
        return "Picture copied unchanged. Verify the routed and retained sound."
    if undecoded(picture):
        if "picture_check" in body:
            return (f"Every coded picture, its order and its time. {body['picture_check']['decoder']} also decodes and "
                    "compares every picture. Play both cuts yourself too.")
        return (f"Every coded picture, its order and its time. Hot/Splice can't decode {picture['codec']}, "
                "so play both cuts yourself.")
    return "Every picture" if body["full_decode"] else adjacent


def picture_checker(choice, root):
    """Find the decoder for the optional picture check. The plan holds on to the exact program."""
    if choice == "none":
        return None
    if choice == "apple":
        return {"option": "apple"}
    program = find_executable("ffmpeg", root, native_cli=True)
    # Desktop apps don't get the terminal's PATH.
    for folder in ("/opt/homebrew/bin", "/usr/local/bin") if sys.platform == "darwin" and not program else ():
        try:
            program = program or external_executable(Path(folder) / "ffmpeg", root)
        except Refusal:
            continue
    if not program:
        raise Refusal("picture_check_unavailable", "FFmpeg wasn't found, so nothing was planned. Install it outside your media folder, "
                      "then retry with the installed FFmpeg.")
    return {"option": str(program), "sha256": file_digest(program)}


def file_digest(path):
    with Path(path).open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def valid_picture_check(check):
    """The approval text shows these values, so they have to be plain and complete."""
    if (not isinstance(check, dict) or not isinstance(check.get("version"), str)
            or not re.fullmatch(r"[\x20-\x7e]{1,64}", check["version"])):
        return False
    if check.get("option") == "apple":
        return check.keys() == {"option", "decoder", "version"} and check["decoder"] == "Apple's decoder"
    return (check.keys() == {"option", "decoder", "version", "sha256"} and check["decoder"] == "FFmpeg"
            and all(isinstance(check[key], str) for key in ("option", "sha256")) and Path(check["option"]).is_absolute())


def valid_levels_check(check):
    if not isinstance(check, dict) or any(type(check.get(key)) is not int for key in ("checked", "inserted")):
        return False
    checked, inserted = check["checked"], check["inserted"]
    expected = "none" if checked == 0 else "all" if checked == inserted else "sample"
    return 0 <= checked <= inserted and inserted > 0 and check.get("coverage") == expected


def check_options(full_decode, check, all_levels=False):
    """The decode options for one Hot/Splice command. A changed decoder needs a new approval."""
    if check and "sha256" in check:
        try:
            same = file_digest(check["option"]) == check["sha256"]
        except OSError:
            same = False
        if not same:
            raise Refusal("plan_changed", "The FFmpeg used to create this plan changed. Create a fresh plan.")
    return (["--full-decode"] * bool(full_decode) + ["--all-levels"] * bool(all_levels)
            + (["--picture-check", check["option"]] if check else []))


def show_verification(body, adjacent):
    print("Verify     " + verification_scope(body, adjacent))
    if check := body.get("picture_check"):
        program = f", {shown_path(check['option'])}" if "sha256" in check else ""
        print(f"Decoder    {check['decoder']} {check['version']}{program}")


def valid_plan_format(planned):
    """Accept only plan formats whose picture terms the approval text can state."""
    version, picture = planned.get("version"), planned.get("picture")
    if version in (1, 2):
        return True
    if version not in (3, 5) or planned.get("identity_policy") != "preserve_master" or not isinstance(picture, dict):
        return False
    return valid_movie_picture(picture) if version == 3 else valid_mxf_terms(planned)


def valid_mxf_terms(planned):
    """The picture format, wrapping and linked sound files of an MXF plan."""
    picture = planned.get("picture")
    if not isinstance(picture, dict) or planned.get("identity_policy") != "preserve_master":
        return False
    if (planned.get("picture_repair_support") != "beta"
            or MXF_WRAPPING.get(picture.get("container")) != picture.get("wrapping") or "wrapping" not in picture):
        return False
    linked = planned.get("linked_files", [])
    if (not isinstance(linked, list) or (linked and picture["container"] != "MXF OP-Atom")
            or any(not isinstance(item, dict) or not isinstance(item.get("name"), str)
                   or not re.fullmatch(r"[0-9a-f]{64}", str(item.get("sha256"))) for item in linked)):
        return False
    if picture.get("codec") in PRORES:
        return "cid" not in picture
    if picture.get("codec") in UNDECODED_MXF:
        depths, chromas = UNDECODED_MXF[picture["codec"]]
        return (picture["container"] == "MXF OP1a" and type(picture.get("bit_depth")) is int and picture["bit_depth"] in depths
                and picture.get("chroma") in chromas and picture.get("alpha") is False
                and not {"cid", "container_bit_depth", "pixel_format", "sample_entry"} & picture.keys())
    cid = picture.get("cid")
    if "container_bit_depth" in picture and (type(cid) is not int or cid < 1272
                                             or (picture.get("bit_depth"), picture["container_bit_depth"]) != (8, 12)):
        return False
    return (type(cid) is int and 1235 <= cid <= 1274 and picture.get("bit_depth") in (8, 10, 12)
            and str(picture.get("codec")).startswith("DNxHR " if cid >= 1270 else "DNxHD "))


def visible(text):
    """Keep text from a media file or the CLI from controlling the approval terminal."""
    return "".join(char if char == "\n" or not unicodedata.category(char).startswith("C") else "\ufffd" for char in str(text))


def shown_path(path, *, ascii_only=False, windows=os.name == "nt"):
    """Quote a path and escape its control characters. A Windows path keeps single backslashes. Elsewhere a
    backslash can be part of a name, so it stays doubled and can't pass for an escape."""
    text = (ascii if ascii_only else repr)(str(path))
    return text.replace("\\\\", "\\") if windows else text


def sentence(text):
    text = str(text).strip()
    return text if text.endswith((".", "?", "!")) else text + "."


def donor_refusal(detail):
    """Prefer the CLI's reason when it already says what to change."""
    code, reason = detail["reason_code"], detail.get("reason")
    advice = DONOR_REFUSALS.get(code, "The donor did not match the master. Check the returned render settings.")
    if not isinstance(reason, str) or not reason:
        return advice
    if code not in DONOR_REFUSALS and reason[0].isupper():
        return sentence(reason)
    if code.endswith("_rejected"):
        return f"{advice} Reason: {sentence(reason)}"
    if code.endswith("_mismatch"):
        return sentence(reason) if reason[0].isupper() else f"{advice} Reason: {sentence(reason)}"
    return advice


def cli_refusal(message):
    if message.startswith("incompatible "):
        return f"The donor does not match the master. Use check_donor to see the settings to export. Reason: {sentence(message)}"
    if message[:1].isupper():
        return sentence(message)
    return f"Hot/Splice refused this operation. Reason: {sentence(message)}"


class Refusal(Exception):
    def __init__(self, code, message, detail=None):
        super().__init__(message)
        self.code = code
        self.detail = detail

    def response(self):
        return {**(self.detail or {}), "code": self.code, "message": str(self)}


class DuplicateJSONField(ValueError):
    pass


def unique_fields(pairs):
    fields = {}
    for key, value in pairs:
        if key in fields:
            raise DuplicateJSONField(f"Remove the duplicate JSON field {ascii(key[:80])}.")
        fields[key] = value
    return fields


def load_json(data):
    return json.loads(data, object_pairs_hook=unique_fields)


def encode(value):
    return json.dumps(value, ensure_ascii=True, separators=(",", ":"), sort_keys=True, allow_nan=False)


METADATA_LABELS = {
    "camera_make": "Camera make", "camera_model": "Camera model", "camera_identifier": "Camera ID",
    "lens": "Lens", "reel": "Reel", "scene": "Scene", "take": "Take", "vendor": "Vendor",
    "timecode_reel": "Timecode reel", "log_gamut": "Log or gamut", "color_space_tag": "Color space",
    "dolby_vision": "Dynamic HDR metadata", "start_timecode": "Start timecode",
    "stored_timecode_counter": "Stored timecode frame count",
    "bitstream_color_primaries": "Picture primaries", "bitstream_color_transfer": "Picture transfer",
    "bitstream_color_matrix": "Picture matrix", "mov_color_primaries": "MOV primaries",
    "mov_color_transfer": "MOV transfer", "mov_color_matrix": "MOV matrix", "color_range": "Color range",
    "icc_profile": "ICC profile", "mastering_display": "Mastering display", "content_light": "Content light",
    "gamma_16_16": "Gamma",
}
COLOR_CODES = {
    "primaries": {1: "BT.709", 2: "unspecified", 5: "BT.601 625-line", 6: "BT.601 525-line", 9: "BT.2020",
                  11: "DCI-P3", 12: "P3-D65"},
    "transfer": {1: "BT.709", 2: "unspecified", 6: "BT.601", 8: "linear", 13: "sRGB", 14: "BT.2020 10-bit",
                 15: "BT.2020 12-bit", 16: "PQ", 17: "DCI gamma 2.6", 18: "HLG"},
    "matrix": {1: "BT.709", 2: "unspecified", 5: "BT.601", 6: "BT.601", 9: "BT.2020"},
}


def metadata_text(key, value):
    """Match metadata_text in src/engine.cpp. tests/metadata.py compares the two."""
    if isinstance(value, list):
        return ", ".join(value)
    if "_color_" in key:
        name = COLOR_CODES[key.rsplit("_", 1)[1]].get(value)
        return f"{name} ({value})" if name else f"code {value}"
    if key == "gamma_16_16":
        return f"{value / 65536:g}"
    if key == "icc_profile":
        return f"embedded, {value['profile_bytes']} bytes"
    if key == "content_light":
        return f"MaxCLL {value['max_cll']} cd/m², MaxFALL {value['max_fall']} cd/m²"
    if key == "mastering_display":
        points = "".join(f"{color} {value[color + '_x'] / 50000:g} {value[color + '_y'] / 50000:g}, "
                         for color in ("red", "green", "blue", "white"))
        return f"{points}{value['minimum_luminance'] / 10000:g} to {value['maximum_luminance'] / 10000:g} cd/m²"
    return str(value)


def show_metadata(media):
    metadata = media.get("master_metadata")
    if not metadata:
        return
    for title, fields in (("Master metadata", metadata), ("Master color", metadata.get("color", {}))):
        print(title)
        missing = []
        for key, label in METADATA_LABELS.items():
            if fields.get(key) == "not present":
                missing.append(label)
            elif key in fields:
                text = f"  {label}: {metadata_text(key, fields[key])}"
                encoding = sys.stdout.encoding or "utf-8"
                print(text.encode(encoding, "replace").decode(encoding))
        if missing:
            print("  Not present: " + ", ".join(missing))
    sys.stdout.flush()


def digest(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def identity(path):
    info = path.stat()
    return [info.st_dev, info.st_ino]


def unsafe(info):
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def within_workspace(path, root):
    # samefile also recognizes spelling aliases on a case-insensitive volume.
    for directory in path.parents:
        try:
            if directory == root or directory.samefile(root):
                return True
        except FileNotFoundError:
            continue
    return False


def external_executable(value, root):
    path = Path(value)
    if not path.is_absolute():
        raise Refusal("cli_path", "Supply an absolute executable path outside the media workspace.")
    try:
        resolved = path.resolve(strict=True)
        if within_workspace(path, root) or within_workspace(resolved, root):
            raise Refusal("cli_in_workspace", "Keep Hot/Splice and Python outside your media folder. Move them, or use a folder that holds only media.")
        if resolved.is_file() and os.access(resolved, os.X_OK):
            return resolved
    except (OSError, RuntimeError, ValueError):
        pass
    raise Refusal("cli_missing", "That program wasn't found. Choose the installed copy of Hot/Splice, outside your media folder.")


def find_executable(name, root, *, native_cli=False):
    # Join the directory and executable ourselves. Windows shutil.which()
    # can consult the current directory even when given a filtered PATH.
    if os.name == "nt":
        extensions = (".exe",) if native_cli else (".exe", ".cmd", ".bat", ".com")
        names = [name + suffix for suffix in extensions]
    else:
        names = [name]
    for entry in os.environ.get("PATH", os.defpath).split(os.pathsep):
        directory = Path(entry.strip('"') if os.name == "nt" else entry)
        if not directory.is_absolute():
            continue
        for candidate in names:
            try:
                return external_executable(directory / candidate, root)
            except Refusal:
                continue
    return None


APP_CLI = "Contents/Resources/hotsplice"


def installed_app(root):
    """Desktop apps don't get the terminal's PATH, so look for the Mac app too."""
    if sys.platform != "darwin":
        return None
    for applications in (Path("/Applications"), Path.home() / "Applications"):
        cli = applications / "Hot-Splice.app" / APP_CLI
        if cli.is_file():
            return external_executable(cli, root)
    return None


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
        try:
            self.root = self.root_alias.resolve(strict=True)
        except (OSError, RuntimeError) as exc:
            raise Refusal("root_missing", f"The media folder {shown_path(self.root_alias)} can't be opened. "
                          "If it's on a drive, connect the drive. If you moved or renamed the folder, choose it again.") from exc
        if not self.root.is_dir():
            raise Refusal("invalid_root", "Choose an existing folder for the media workspace.")
        self.root_identity = identity(self.root)
        self.patience = STATE_PATIENCE
        home = Path.home()
        if state is None and (home == self.root or within_workspace(home, self.root)):
            raise Refusal("home_folder", "Use a folder that holds only your media. This one also holds your own settings. "
                          "Put your master and fix in a folder of their own, open a terminal there and try again.")
        external_executable(sys.executable, self.root)
        try:
            self.approval = discover_approval(ENTRY)
        except ApprovalFailure as exc:
            raise Refusal("approval_unavailable", str(exc)) from exc
        if self.approval:
            self.cli = external_executable(self.approval.cli, self.root)
            if executable and external_executable(executable, self.root) != self.cli:
                raise Refusal("managed_cli_required", "Use the native Hot/Splice command installed with system approval.")
        elif executable is not None:
            chosen = Path(executable)
            self.cli = external_executable(chosen / APP_CLI if chosen.suffix == ".app" else chosen, self.root)
        else:
            self.cli = find_executable("hotsplice", self.root, native_cli=True) or installed_app(self.root)
            if self.cli is None:
                raise Refusal("cli_missing", "Hot/Splice wasn't found. On a Mac, drag it to Applications. "
                              "On Windows, choose hotsplice.exe in the extension settings. "
                              "In a terminal, add --hotsplice and the full path to it.")
        if os.name == "nt" and self.cli.suffix.lower() != ".exe":
            raise Refusal("cli_missing", "Choose hotsplice.exe in your Hot/Splice folder.")
        candidate = Path(state).absolute() if state else default_state(self.root)
        if within_workspace(candidate.resolve() / "state", self.root):
            raise Refusal("state_in_workspace", "Choose a private approval folder outside the media workspace.")
        if candidate.is_symlink():
            raise Refusal("unsafe_state", "Choose a private approval folder without a symbolic link.")
        self.state = candidate.resolve()
        if initialize:
            self.initialize(candidate)

    def present(self):
        try:
            return identity(self.root) == self.root_identity
        except OSError:
            return False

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
                # A remounted drive can come back with new file IDs. Keep the job history and drop every
                # approval, since each one was given for the folder as it was then.
                if load_json(row["scope"])[0] == load_json(scope)[0]:
                    db.execute("UPDATE plans SET state='revoked' WHERE state IN ('pending','approved')")
                    db.execute("UPDATE workspace SET scope=?", (scope,))
                    return
                raise Refusal("state_scope", "This approval folder belongs to another workspace. Choose a fresh approval folder.")

    def command(self):
        external_executable(sys.executable, self.root)
        isolation = ["-I", "-S"] if self.approval else ["-I"]
        return [sys.executable, *isolation, str(ENTRY), "--root", str(self.root_alias), "--state", str(self.state),
                "--hotsplice", str(self.cli)]

    @contextmanager
    def transaction(self):
        try:
            with closing(sqlite3.connect(self.database, timeout=self.patience)) as db, db:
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
                    raise Refusal("file_missing", f"{ascii(part)} was not found. Choose an existing "
                                  f"{'file' if final else 'folder'} in the workspace.")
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

    def checked_cli(self):
        if external_executable(self.cli, self.root) != self.cli:
            raise Refusal("cli_changed", "The Hot/Splice executable path changed. Restart the companion with a trusted absolute path.")
        return self.cli

    def native(self, args, watch=None, timeout=600, *, input_data=None):
        """The CLI uses stdout for one result and stderr for progress events."""
        flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        with subprocess.Popen([self.checked_cli(), "--json", *map(str, args)], cwd=self.root,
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
                        event = load_json(line)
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
                data = load_json(result[0])
                if (type(data) is not dict or data.get("version") != 1
                        or type(data.get("status")) is not int or (child.returncode == 0) != (data["status"] == 0)):
                    raise ValueError
            except (ValueError, UnicodeError) as exc:
                raise Refusal("cli_response", "That program didn't answer like Hot/Splice. Check that the chosen file is hotsplice, or hotsplice.exe on Windows.") from exc
            if data["status"] != 0:
                detail = data.get("result")
                if isinstance(detail, dict) and isinstance(detail.get("reason_code"), str):
                    raise Refusal(detail["reason_code"], donor_refusal(detail), data)
                message = data.get("message") or "Hot/Splice refused this operation."
                if "stale, edited or noncanonical plan" in message:
                    raise Refusal("input_changed", "The approved inputs changed. Create and approve a fresh plan.", data)
                if "invalid half-open range" in message:
                    where = message.partition("invalid half-open range")[0]  # "Fix 2: " in a fix list
                    raise Refusal("invalid_range", where + "Use a range that fits both files, with an exclusive end frame.", data)
                data["cli_message"] = message
                if isinstance(detail, dict) and detail.get("levels_warning"):
                    raise Refusal("levels_warning", levels_refusal(detail["levels_warning"]), data)
                if "\nYour master: " in message:
                    raise Refusal("picture_mismatch", message, data)
                if message.startswith("Master rejected: "):
                    raise Refusal("master_rejected", message, data)
                raise Refusal("cli_refused", cli_refusal(message), data)
            if data.get("message") and args[0] in ("plan", "_plan-many-stdin"):
                raise Refusal("levels_warning", levels_refusal(data["message"]), data)
            return data

    @staticmethod
    def container(planned):
        if planned.get("container") == "MXF":
            return "MXF"
        return (planned.get("picture") or {}).get("container", "QuickTime MOV")

    @staticmethod
    def check_movie_name(target, container=None):
        """The CLI writes the master's container whatever the name says, so the name has to agree."""
        allowed = MOVIE_NAMES[container] if container else sum(MOVIE_NAMES.values(), ())
        if target.name.startswith(".") or target.suffix.lower() not in allowed:
            kind = MOVIE_NAMES[container][0] if container else ".mov, .mp4 or .mxf"
            raise Refusal("destination_name", f"Name the new movie to match the master, ending in {kind}.")

    def preview(self, plan_text, target, watch, full_decode, checker, all_levels=False):
        """Check the destination, the picture levels and the decode requests before anyone is asked to approve."""
        reply = self.native(["_apply-stdin", "--dry-run", *check_options(full_decode, checker, all_levels), target], watch, timeout=DAY,
                            input_data=plan_text.encode("utf-8"))
        found = reply.get("result")
        if not isinstance(found, dict):
            raise Refusal("cli_response", "Hot/Splice returned no preview. Run doctor and check the CLI build.")
        if found.get("levels_warning"):
            raise Refusal("levels_warning", levels_refusal(found["levels_warning"]), reply)
        findings = {key: found[key] for key in ("levels_note", "levels_check") if found.get(key)}
        if "levels_check" in findings and not valid_levels_check(findings["levels_check"]):
            raise Refusal("cli_response", "Hot/Splice returned invalid levels coverage. Run doctor and check the CLI build.")
        if checker:
            requested = found.get("picture_check") or {}
            findings["picture_check"] = checker | {key: requested.get(key) for key in ("decoder", "version")}
            if requested.get("status") != "requested" or not valid_picture_check(findings["picture_check"]):
                raise Refusal("cli_response", "Hot/Splice didn't confirm the picture check. Run doctor and check the CLI build.")
        return findings

    def plan(self, job, watch, master, donor, first, end, donor_first, destination, full_decode=False, picture_check="none",
             all_levels=False, pse_not_tested=False):
        if first >= end:
            raise Refusal("invalid_range", "The exclusive end frame must be greater than the first frame.")
        m = self.path(master)
        d = self.path(donor)
        target = self.path(destination, output=True)
        self.check_movie_name(target)
        parent = identity(target.parent)
        checker = picture_checker(picture_check, self.root)
        cli_digest = self.binary_digest()
        native = self.native(["plan", *(["--all-levels"] if all_levels else []), *(["--pse-not-tested"] if pse_not_tested else []),
                              m, d, first, end, donor_first], watch, timeout=86_400)
        if cli_digest != self.binary_digest():
            raise Refusal("plan_changed", "The CLI changed during planning. Create a fresh plan.")
        planned = native.get("result")
        if (not isinstance(planned, dict) or planned.get("pcm_copy") != "master"
                or (planned.get("first"), planned.get("end"), planned.get("donor_first")) != (first, end, donor_first)
                or not all(isinstance(planned.get(role), dict) and re.fullmatch(
                    r"[0-9a-f]{64}", planned[role].get("sha256", "")) for role in ("master", "donor"))
                or not valid_plan_format(planned)
                or any(edit.get("kind") != "picture" for edit in planned.get("edits", []))
                or not isinstance(native.get("plan_text"), str)):
            raise Refusal("cli_plan_schema", "This CLI plan format is not supported. Run doctor with a compatible CLI build.")
        if planned.get("pse_not_tested", False) is not pse_not_tested:
            raise Refusal("cli_plan_schema", "The native plan disagrees with the requested PSE setting.")
        self.check_movie_name(target, self.container(planned))
        findings = self.preview(native["plan_text"], target, watch, full_decode, checker, all_levels)
        if cli_digest != self.binary_digest():
            raise Refusal("plan_changed", "The CLI changed during planning. Create a fresh plan.")
        if self.path(destination, output=True) != target or identity(target.parent) != parent:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
        if encode(load_json(native["plan_text"])) != encode(planned):
            raise Refusal("cli_plan_schema", "The saved CLI plan disagrees with the returned plan. Run doctor.")
        fields = {"master": str(m), "donor": str(d), "destination": str(target), "parent": parent,
                  "first": first, "end": end, "donor_first": donor_first, "channels": "retain_all_master",
                  "full_decode": full_decode, "all_levels": all_levels, "native": native, "cli": str(self.cli),
                  "cli_sha256": cli_digest, **findings}
        self.save_plan(job, fields)

    def plan_many(self, job, watch, master, fixes, destination, full_decode=False, picture_check="none",
                  all_levels=False, pse_not_tested=False):
        m = self.path(master)
        manifest = self.path(fixes)
        target = self.path(destination, output=True)
        self.check_movie_name(target)
        parent = identity(target.parent)
        checker = picture_checker(picture_check, self.root)
        cli_digest = self.binary_digest()

        try:
            with manifest.open("rb") as stream:
                raw = stream.read(2 * 65536 + 3)
            text = recipe_text(raw) if len(raw) <= 2 * 65536 + 2 else ""
            if not 0 < len(text.encode("utf-8")) <= 65536:
                raise ValueError
            edits = load_json(text)
            if not isinstance(edits, list) or not 2 <= len(edits) <= 32:
                raise ValueError
            for edit in edits:
                if not isinstance(edit, dict) or not isinstance(edit.get("donor"), str):
                    raise ValueError
                edit["donor"] = str(self.path(edit["donor"]))
            recipe = encode(edits).encode("utf-8")
            if len(recipe) > 65536:
                raise ValueError
        except DuplicateJSONField as exc:
            raise Refusal("invalid_fix_list", str(exc)) from exc
        except (ValueError, RecursionError) as exc:
            raise Refusal("invalid_fix_list", "Use a JSON array of 2 to 32 fixes with donor paths inside the workspace.") from exc
        native = self.native(["_plan-many-stdin", *(["--all-levels"] if all_levels else []),
                              *(["--pse-not-tested"] if pse_not_tested else []), m], watch, timeout=86_400, input_data=recipe)
        fields = {"master": str(m), "donors": [edit["donor"] for edit in edits],
                  "destination": str(target), "parent": parent, "full_decode": full_decode, "all_levels": all_levels,
                  "native": native, "cli": str(self.cli), "cli_sha256": cli_digest}
        planned = self.multi_plan(fields)
        if encode(planned) != encode(native.get("result")):
            raise Refusal("cli_plan_schema", "The saved CLI plan disagrees with the returned plan. Run doctor.")
        if planned.get("pse_not_tested", False) is not pse_not_tested:
            raise Refusal("cli_plan_schema", "The native plan disagrees with the requested PSE setting.")
        self.check_movie_name(target, self.container(planned))
        fields.update(self.preview(native["plan_text"], target, watch, full_decode, checker, all_levels))
        if cli_digest != self.binary_digest():
            raise Refusal("plan_changed", "The CLI changed during planning. Create a fresh plan.")
        if self.path(destination, output=True) != target or identity(target.parent) != parent:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
        self.save_plan(job, fields)

    @staticmethod
    def multi_plan(body):
        try:
            native = load_json(body["native"]["plan_text"])
            def source(info, expected):
                return Path(info["path"]) == Path(expected) and re.fullmatch(r"[0-9a-f]{64}", info["sha256"])

            edits = native["edits"]
            if (native["version"] != 4 or not source(native["master"], body["master"])
                    or not 2 <= len(edits) == len(body["donors"]) <= 32
                    or not all(edit["kind"] in ("picture", "audio") and source(edit["donor"], donor)
                               for edit, donor in zip(edits, body["donors"], strict=True))):
                raise ValueError
            picture = native.get("picture")  # ProRes plans have no separate picture terms.
            if native.get("container") == "MXF":
                if not valid_mxf_terms(native):
                    raise ValueError
            elif picture is not None and (native.get("identity_policy") != "preserve_master"
                                        or not valid_movie_picture(picture)):
                raise ValueError
            return native
        except (AttributeError, KeyError, ValueError, TypeError) as exc:
            raise Refusal("cli_plan_schema", "The fix plan could not be reviewed. Run doctor with a compatible CLI build.") from exc

    def save_plan(self, job, fields):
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
            public = {"plan_id": plan_id, "state": "approval_required", "native": self.public_result(fields["native"]),
                      "approval_command": argv, "terminal_command": paste_command(argv),
                      "message": ("Run the command in your local terminal to review the plan and open system approval."
                                  if self.approval else
                                  "Review the plan in a separate local terminal before applying it.")}
            for key in ("levels_note", "levels_check"):
                if key in fields:
                    public[key] = fields[key]
            if "picture_check" in fields:
                public["picture_check"] = {key: fields["picture_check"][key] for key in ("decoder", "version")}
            self.complete(db, job, public)

    def public_result(self, native):
        result = {key: value for key, value in native.items() if key != "plan_text"}

        def paths(value):
            if isinstance(value, dict):
                return {key: (relative(item) if key in ("path", "program", "saved_path") and isinstance(item, str) else paths(item))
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
        return file_digest(self.checked_cli())

    def get_plan(self, db, plan_id, *, verify=False, archive=False):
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
            body = load_json(row["body"])
            types = {"master": str, "destination": str, "parent": list, "full_decode": bool,
                     "native": dict, "cli": str, "cli_sha256": str}
            if "donors" in body:
                types["donors"] = list
            else:
                types.update(donor=str, first=int, end=int, donor_first=int)
                if body["channels"] != "retain_all_master":
                    raise ValueError
            if any(type(body[key]) is not kind for key, kind in types.items()):
                raise ValueError
            if not isinstance(body["native"]["plan_text"], str):
                raise ValueError
            if type(body.get("all_levels", False)) is not bool or not isinstance(body.get("levels_note", ""), str):
                raise ValueError
            if "levels_check" in body and not valid_levels_check(body["levels_check"]):
                raise ValueError
            if "picture_check" in body and not valid_picture_check(body["picture_check"]):
                raise ValueError
            if "donors" in body:
                self.multi_plan(body)
        except (KeyError, TypeError, ValueError) as exc:
            raise Refusal("plan_damaged", "The saved plan is damaged. Create a fresh plan.") from exc
        if not archive and (body["cli"] != str(self.cli) or body["cli_sha256"] != self.binary_digest()):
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
        cli = body["cli"]
        if len(cli) > 240 or any(unicodedata.category(char).startswith("C") for char in cli):
            raise Refusal("approval_display", "Choose a shorter Hot/Splice path with visible characters for system approval.")
        if "donors" in body:
            self.multi_plan(body)
            for name in [body["master"], *body["donors"], body["destination"]]:
                if (len(name) > 240 or any(unicodedata.category(char).startswith("C") for char in name)
                        or self.path(name, output=name == body["destination"]) != Path(name)):
                    raise Refusal("approval_display", "Choose shorter workspace paths with visible characters for system approval.")
            return encode({"purpose": "HotSplice multi-fix approval v1", "plan_id": row["id"],
                           "state": str(self.state), "approved": stamp, "body": row["body"]})
        try:
            native = load_json(body["native"]["plan_text"])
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
        # Don't ask for a review of a plan that can no longer run.
        for name in (body["master"], *body.get("donors", [body.get("donor")])):
            self.path(name)
        if identity(self.path(body["destination"], output=True).parent) != body["parent"]:
            raise Refusal("destination_changed", "The destination folder changed. Create a fresh plan.")
        show_metadata(load_json(body["native"]["plan_text"]))
        if coverage := body.get("levels_check"):
            print(f"Levels     Examined {coverage['checked']} of {coverage['inserted']} inserted pictures.", flush=True)
        if self.approval:
            if "donors" in body:
                self.show_multi_preview(body)
                print(f"Output     {shown_path(Path(body['destination']).relative_to(self.root))}", flush=True)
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
        print(f"Workspace  {shown_path(self.root)}")
        if "donors" in body:
            self.show_multi_preview(body)
        else:
            first, end, donor_first = (body[key] for key in ("first", "end", "donor_first"))
            print(f"Master     {shown_path(Path(body['master']).relative_to(self.root))}")
            print(f"Donor      {shown_path(Path(body['donor']).relative_to(self.root))}")
            print(f"Picture    Master frames {first} to {end - 1}, donor frames {donor_first} to {donor_first + end - first - 1}")
            native = body["native"]["result"]
            if native.get("version") == 3:
                picture = native["picture"]
                self.show_mov_format(picture)
                if picture.get("max_content_light_level") or picture.get("max_frame_average_light_level"):
                    print(f"HDR        MaxCLL {picture['max_content_light_level']} and MaxFALL "
                          f"{picture['max_frame_average_light_level']} describe the old picture. The fix isn't measured.")
            elif native.get("version") == 5:
                self.show_mxf_format(native)
            for edit in native.get("edits", []):
                if "first_timecode" in edit and "last_timecode" in edit:
                    print(f"Timecode   {edit['first_timecode']} to {edit['last_timecode']} (inclusive)")
            print("Audio      Keep all master channels")
        print(f"Output     {shown_path(Path(body['destination']).relative_to(self.root))}")
        print(f"CLI        {shown_path(body['cli'])}")
        warning = body["native"]["result"].get("master_timecode_warning")
        if warning:
            print(f"Warning    {warning!r}")
        show_verification(body, "Patch and adjacent pictures")
        print("Verification shows what was copied. It can't show that the fix is right or that the file meets a delivery spec. "
              "Approve only what you have reviewed yourself. Keep your original master and check the new file before delivery.")
        if "levels_note" in body:
            print("Levels     " + visible(body["levels_note"]))
        challenge = "APPROVE " + secrets.token_hex(3).upper()
        try:
            answer = input(f"Type {challenge} to approve this plan. ")
        except (EOFError, KeyboardInterrupt):
            print()
            answer = None
        if answer != challenge:
            raise Refusal("approval_declined", "The plan was left unapproved.")
        self.save_approval(plan_id, row["digest"], time.time(), None)
        print("Approved for one apply.")

    @staticmethod
    def show_mov_format(picture):
        encoding = f"CID {picture['cid']}" if "cid" in picture else picture.get("pixel_format", picture["chroma"])
        label = f" (MOV label says {picture['container_bit_depth']}-bit)" if "container_bit_depth" in picture else ""
        print(f"Format     {picture['codec']!r}, {picture['container']}, {encoding}, {picture['bit_depth']}-bit{label}")
        print("Identity   Preserve the master movie identity")
        if picture.get("chroma") in ("RGB 4:4:4", "YCbCr 4:4:4"):
            print(f"Color      {picture['chroma']}")
        if picture["sample_entry"] == "CFHD" or picture["sample_entry"] in DEPENDENT_PICTURES:
            print("Support    Check the result in your editing system before delivery.")

    @staticmethod
    def show_mxf_format(native):
        picture = native["picture"]
        encoding = f", CID {picture['cid']}, {picture['bit_depth']}-bit" if "cid" in picture else ""
        encoding = f", {picture['chroma']}, {picture['bit_depth']}-bit" if undecoded(picture) else encoding
        encoding += " (MXF label says 12-bit)" if "container_bit_depth" in picture else ""
        print(f"Format     {picture['codec']!r}, {picture['container']}{encoding}")
        print("Identity   Preserve the master movie identity")
        if picture.get("chroma") in ("RGB 4:4:4", "YCbCr 4:4:4"):
            print(f"Color      {picture['chroma']}")
        if native.get("pse_not_tested"):
            print("PSE        Mark the output result Not tested. Run PSE on the repaired programme.")
        if native.get("linked_files"):
            print(f"Sound      Linked files kept as they are: {len(native['linked_files'])}")
        print("Support    Check the result in your editing system before delivery.")

    def show_multi_preview(self, body):
        native = self.multi_plan(body)
        picture = native.get("picture") or {}
        if native.get("container") == "MXF":
            self.show_mxf_format(native)
        elif picture and any(edit["kind"] == "picture" for edit in native["edits"]):
            self.show_mov_format(picture)
        if any(edit["kind"] == "picture" for edit in native["edits"]) and picture.get("max_content_light_level"):
            print(f"HDR        MaxCLL {picture['max_content_light_level']} and MaxFALL "
                  f"{picture['max_frame_average_light_level']} describe the old picture. The fixes aren't measured.")

        def display(name):
            return shown_path(Path(name).relative_to(self.root), ascii_only=True)

        print(f"Master     {display(body['master'])}")
        for edit in native["edits"]:
            print(f"Donor      {display(edit['donor']['path'])}")
            if edit["kind"] == "picture":
                first, end, donor = (edit[key] for key in ("first", "end", "donor_first"))
                print(f"Picture    Master frames {first} to {end - 1}, donor frames {donor} to {donor + end - first - 1}")
                if "first_timecode" in edit:
                    print("Timecode   " + edit["first_timecode"] + (
                        " to " + edit["last_timecode"] if "last_timecode" in edit else ""))
            else:
                for track in edit["tracks"]:
                    first, end, donor = (track[key] for key in
                                         ("first_sample", "end_sample_exclusive", "donor_first_sample"))
                    print(f"PCM        Master track {track['master_track']}, samples {first} to {end - 1}, "
                          f"donor samples {donor} to {donor + end - first - 1}")
                    for route in track["routes"]:
                        print(f"           Channel {route['master_channel']} from donor "
                              f"track {route['donor_track']} channel {route['donor_channel']}")

    def save_approval(self, plan_id, reviewed_digest, stamp, receipt):
        with self.transaction() as db:
            current, _ = self.get_plan(db, plan_id)
            if current["state"] != "pending" or current["digest"] != reviewed_digest:
                raise Refusal("plan_changed", "The plan changed during review. Create a fresh plan.")
            db.execute("UPDATE plans SET state='approved', approved=?, receipt=? WHERE id=?", (stamp, receipt, plan_id))

    def archive_paths(self, body, request):
        originals = (body["master"], *body.get("donors", [body.get("donor")]))
        remap = request["source_map"]
        names = {str(Path(path).relative_to(self.root)): path for path in originals}
        if remap.keys() - names.keys():
            raise Refusal("invalid_path", "Use original workspace-relative plan paths as source map keys.")
        mapping = {}
        for name, original in names.items():
            current = str(self.path(remap.get(name, original)))
            if current != original:
                mapping[original] = current
        if len(encode(mapping).encode("utf-8")) > 65536:
            raise Refusal("invalid_path", "Use shorter paths for the archive source map.")
        return self.path(request["output"]), mapping

    def submit(self, kind, plan_id="", request=None):
        now = time.time()
        job = secrets.token_hex(16)
        with self.transaction() as db:
            self.expire_jobs(db, now)
            if kind != "plan":
                archive = kind == "verify" and request is not None
                row, body = self.get_plan(db, plan_id, verify=kind == "verify", archive=archive)
                if archive:
                    if not re.fullmatch(r"[0-9a-fA-F]{64}", request["output_sha256"]):
                        raise Refusal("invalid_arguments", "Use the previously saved output SHA-256 (64 hexadecimal digits).")
                    self.archive_paths(body, request)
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
            record = load_json(row["publication"])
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
                    result[field] = load_json(row[field])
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
        # A client polling the database must not cost the user a long write and its approval.
        self.patience = WORKER_STATE_PATIENCE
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
                archive = load_json(row["request"]) if kind == "verify" and row["request"] else None
                if kind == "plan":
                    body = load_json(row["request"])
                else:
                    plan, body = self.get_plan(db, row["plan"], verify=kind == "verify", archive=archive is not None)
                    if kind == "apply" and self.approval:
                        self.check_managed_approval(plan, body)
                        if plan["state"] != "used" or plan["apply_job"] != job:
                            raise Refusal("approval_required", "Use the apply job created for this approved plan.")
                db.execute("UPDATE jobs SET state='running', updated=?, started=1 WHERE id=?", (time.time(), job))
            self.run_job(job, kind, body, archive)
        except Refusal as error:
            self.failure(job, error)
        except (ValueError, KeyError, TypeError, OSError, sqlite3.Error):
            self.failure(job, Refusal("local_io", "The job could not access a local file. Check paths, permissions and free space."))

    def run_job(self, job, kind, body, archive=None):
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
            planner = self.plan_many if "fixes" in body else self.plan
            planner(job, watch, **body)
            return
        if archive is not None:
            target, mapping = self.archive_paths(body, archive)
        else:
            self.path(body["master"])
            for donor in body["donors"] if "donors" in body else [body["donor"]]:
                self.path(donor)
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
            options = check_options(body["full_decode"], body.get("picture_check"),
                                    kind == "apply" and body.get("all_levels", False))
            candidate = stage / ("candidate" + target.suffix) if kind == "apply" else target
            if kind == "apply" and self.approval:
                result = self.native(["_apply-stdin", "--progress", *options, candidate], watch, timeout=21_600,
                                     input_data=plan_text.encode("utf-8"))
            else:
                plan = stage / "plan.json"
                contents = plan_text + "\n"
                plan.write_text(contents, encoding="utf-8", newline="\n")
                if archive is not None:
                    options += ["--archive", digest(contents), archive["output_sha256"]]
                    if mapping:
                        map_file = stage / "sources.json"
                        map_file.write_text(encode(mapping), encoding="utf-8")
                        options += ["--source-map", map_file]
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
