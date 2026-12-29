# SPDX-License-Identifier: GPL-3.0-only
"""Use a pseudoterminal for scripted POSIX approval and setup controls."""
import os
import re
import subprocess


def confirm(command, pattern, env=None, expected=0):
    if os.name == "nt":
        raise RuntimeError("Run the interactive controls from a real Windows console.")
    import pty
    import select

    master, slave = pty.openpty()
    try:
        with subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave, env=env) as proc:
            seen = b""
            try:
                while not (match := re.search(pattern, seen)):
                    assert select.select([master], [], [], 10)[0], seen
                    seen += os.read(master, 4096)
                    assert seen and len(seen) < 100_000, seen
                os.write(master, match[1] + b"\n")
                assert proc.wait(timeout=10) == expected, seen
            finally:
                if proc.poll() is None:
                    proc.kill()
    finally:
        os.close(master)
        os.close(slave)
