#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the Unix setup entry point with local archives and a disposable home."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def script(path, body):
    path.write_text("#!/bin/sh\nset -eu\n" + body + "\n")
    path.chmod(0o755)


def exercise(root, system, scenario):
    home = root / "home"
    tools = root / "tools"
    downloads = root / "downloads"
    package = root / "package"
    for directory in (home, tools, downloads, package):
        directory.mkdir()
    apps = home / "Applications"
    links = home / ".local/bin"
    linux = system == "Linux"
    installed = home / ".local/share/hotsplice" if linux else apps / "Hot-Splice.app"
    resources = installed if linux else installed / "Contents/Resources"
    receipt = (installed.parent / "hotsplice.install-files" if linux
               else apps / ".Hot-Splice.install-files")
    script(tools / "uname", f'case "$1" in -s) echo {system};; -m) echo x86_64;; esac')
    script(tools / "pgrep", "exit 1")
    script(tools / "id", "echo 1234")
    script(tools / "curl", '''
while [ "$1" != -o ]; do shift; done
cp "$DOWNLOADS/${3##*/}" "$2"
''')
    script(tools / "mv", r'''
case "${LATE_WRITE:-}:$*" in
    update:*" $INSTALLED "*".old"|remove:*" $INSTALLED "*".old"|rollback:*" $INSTALLED "*".new")
        printf 'personal\000data' > "$INSTALLED/my-notes" ;;
esac
if [ "${LATE_WRITE:-}" = profile ] && [ "$3" = "$PROFILE" ]; then
    case "$4" in *.hotsplice.*/old) printf 'late profile edit\n' >> "$PROFILE" ;; esac
fi
if [ "${LATE_WRITE:-}" = known ] && [ "$3" = ./hotsplice ]; then
    case "$PWD" in *.old/*) printf 'personal\000data' > ./hotsplice ;; esac
fi
if [ "${FAIL_RECEIPT:-}" = yes ]; then
    case "$*" in
        *'.hotsplice.new/hotsplice.install-files '*|*'.Hot-Splice.new/.Hot-Splice.install-files '*)
            exit 1 ;;
    esac
fi
# Emulate the direct destination form used by the Linux package on BSD.
if [ "$1" = -Tn ]; then
    shift 2
    [ ! -e "$2" ] && [ ! -L "$2" ] || exit 0
    exec /bin/mv -n -- "$1" "$2"
fi
exec /bin/mv "$@"
''')
    script(tools / "rm", r'''
case "${LATE_WRITE:-}:$PWD" in
    cleanup:*.old/*)
        recovery=${PWD%%.old/*}.old
        [ -e "$recovery/my-notes" ] || printf 'personal\000data' > "$recovery/my-notes" ;;
esac
exec /bin/rm "$@"
''')
    if linux:
        top = package / "hotsplice-0.11.0-linux-x86_64"
        payload = top / "payload"
        payload.mkdir(parents=True)
        for name in ("install.sh", "uninstall.sh"):
            destination = top if name == "install.sh" else payload
            shutil.copy2(ROOT / "packaging/linux" / name, destination)
        (payload / "uninstall.sh").write_text(
            '#!/bin/sh\nif [ "${LATE_WRITE:-}" = remove ]; then '
            'printf "personal\\000data" > "$INSTALLED/my-notes"; fi\n'
            + (ROOT / "packaging/linux/uninstall.sh").read_text()
        )
        (top / "NOTICE.txt").write_text("Fixture\n")
        (payload / "hotsplice-package").write_text("Fixture\n")
    else:
        top = package / "Hot-Splice.app"
        payload = top / "Contents/Resources"
        payload.mkdir(parents=True)
        shutil.copy2(ROOT / "packaging/macos/terminal-path", payload)
        script(tools / "sw_vers", "echo 26.0")
        for name in ("codesign", "spctl"):
            script(tools / name, "exit 0")
        script(tools / "hdiutil", '''
if [ "$1" = detach ]; then
    # The fixture's extracted volume is not a real mount. Remove just its app.
    /bin/rm -r "$2/Hot-Splice.app"
    exit 0
fi
image=$2
while [ "$1" != -mountpoint ]; do shift; done
tar -xf "$image" -C "$2"
''')
    script(payload / "hotsplice-agent", "exit 0")
    profile = home / (".bashrc" if linux else ".bash_profile")
    env = dict(os.environ, HOME=str(home), HOTSPLICE_APPS=str(apps),
               SHELL="/bin/bash", PATH=f"{tools}:/usr/bin:/bin",
               DOWNLOADS=str(downloads), TMPDIR=str(root), INSTALLED=str(installed),
               PROFILE=str(profile))
    env.pop("XDG_STATE_HOME", None)
    env.pop("HOTSPLICE_VERSION", None)

    def setup(marker, fail=False, final_failure=False, receipt_failure=False, late_write=""):
        filename = "hotsplice-0.11.0-" + ("linux-x86_64.tar.gz" if linux else "macos-universal.dmg")
        archive = downloads / filename
        launch = f'[ "$0" != "{resources / "hotsplice"}" ] || exit 5\n' if final_failure else ""
        script(payload / "hotsplice", launch + f'echo "Hot/Splice 0.11.0 {marker}"')
        # A different byte sequence confirms the update actually replaced the old copy.
        subprocess.run(["tar", "-czf", archive, "-C", package, top.name], check=True)
        (downloads / "SHA256SUMS").write_text(f"{hashlib.sha256(archive.read_bytes()).hexdigest()}  {filename}\n")
        result = invoke(fail, late_write=late_write, receipt_failure=receipt_failure)
        return result

    def invoke(fail=False, *, remove=False, late_write="", receipt_failure=False):
        argv = ["sh", ROOT / "setup.sh", *(["--remove"] if remove else [])]
        result = subprocess.run(argv, env={**env, "LATE_WRITE": late_write,
                                           "FAIL_RECEIPT": "yes" if receipt_failure else ""},
                                text=True, capture_output=True)
        print(result.stdout + result.stderr, end="", flush=True)
        assert (result.returncode != 0) == fail, result
        return result

    setup("old")
    old = receipt.read_bytes()
    command = links / "hotsplice"
    link = command.readlink()
    agent = links / "hotsplice-agent"
    def assert_preserved(result, name="my-notes"):
        retained = [path for path in home.rglob(name)
                    if path.is_file() and not path.is_symlink() and path.read_bytes() == b"personal\0data"]
        assert len(retained) == 1, (retained, result)
        assert str(retained[0].parent) in result.stdout + result.stderr or (
            str(retained[0].parent.parent) in result.stdout + result.stderr
        ), result

    if scenario == "legacy":
        receipt.unlink()
        note = installed / "my-notes"
        note.write_bytes(b"personal\0data")
        for result in (setup("new", fail=True), invoke(fail=True, remove=True)):
            assert str(receipt) in result.stderr and "if present" in result.stderr
            assert_preserved(result)
            assert note.read_bytes() == b"personal\0data" and not receipt.exists()
            assert command.readlink() == link
            assert subprocess.check_output([command], text=True).strip().endswith(" old")
        saved = home / "saved-hotsplice"
        installed.rename(saved)
        setup("new")
        assert (saved / note.name).read_bytes() == b"personal\0data"
        assert command.readlink() == link
        assert subprocess.check_output([command], text=True).strip().endswith(" new")
        assert receipt.is_file()
        return
    elif scenario == "early":
        (installed / "my-notes").write_bytes(b"personal\0data")
        assert_preserved(setup("new", fail=True))
        assert_preserved(invoke(fail=True, remove=True))
    elif scenario in ("late-update", "late-cleanup", "late-known"):
        late_write = scenario.removeprefix("late-")
        result = setup("new", late_write=late_write)
        assert_preserved(result, "hotsplice" if scenario == "late-known" else "my-notes")
        assert command.readlink() == link
        assert subprocess.check_output([command, "--version"], text=True).strip().endswith(" new")
        return
    elif scenario == "late-profile":
        profile.write_text("profile settings\n")
        assert "changed during setup" in setup("new", fail=True, late_write="profile").stderr
        assert profile.read_text() == "profile settings\nlate profile edit\n"
    elif scenario == "late-rollback":
        assert_preserved(setup("new", fail=True, final_failure=True, late_write="rollback"))
    elif scenario == "late-remove":
        assert_preserved(invoke(remove=True, late_write="remove"))
        assert not installed.exists() and not command.is_symlink()
        return
    elif scenario == "remove":
        invoke(remove=True)
        assert not installed.exists() and not command.is_symlink() and not receipt.exists()
        return
    elif scenario == "collision":
        agent.unlink()
        agent.write_text("unrelated\n")
        assert str(agent) in setup("new", fail=True).stderr
        assert agent.read_text() == "unrelated\n"
    elif scenario == "version":
        setup("new", fail=True, final_failure=True)
    elif scenario == "receipt":
        setup("new", fail=True, receipt_failure=True)
    else:
        for marker in ("new", "next"):
            setup(marker)
            assert receipt.read_bytes() != old
            assert command.readlink() == link
            assert subprocess.check_output([command, "--version"], text=True).strip().endswith(f" {marker}")
            assert not list(installed.parent.glob("*.old"))
        return
    assert command.readlink() == link
    assert subprocess.check_output([command, "--version"], text=True).strip().endswith(" old")
    assert receipt.read_bytes() == old


if __name__ == "__main__":
    cases = [(platform, scenario) for platform in ("Linux", "Darwin")
             for scenario in ("collision", "update", "version", "receipt", "early", "legacy", "late-update",
                              "late-rollback", "late-cleanup", "late-known", "late-profile", "remove", "late-remove")]
    for platform, scenario in cases:
        if len(sys.argv) > 1 and f"{platform}/{scenario}" not in sys.argv[1:]:
            continue
        with tempfile.TemporaryDirectory(prefix="hotsplice-setup-") as scratch:
            exercise(Path(scratch).resolve(), platform, scenario)
        print(f"PASS {platform}/{scenario}", flush=True)
