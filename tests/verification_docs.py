# SPDX-License-Identifier: GPL-3.0-only
"""Check that the summary gives readers the limits of default picture verification."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
guide = (root / "docs/VERIFICATION.md").read_text().split("## Verify a PCM repair")[0]
summary = (root / "README.md").read_text().split("## What it checks")[1].split("## Common tasks")[0]

for codec in ("H.264", "H.265", "XDCAM", "AVC-Intra", "JPEG 2000"):
    assert codec in guide, f"The verification summary needs to name {codec}."
assert "Coded picture checks" in guide and "Decoded picture checks" in guide
assert "already damaged can pass" in guide
assert "For ProRes, DNx and CineForm" in summary
assert "the default check does not decode" in summary
print("PASS README and verification guide distinguish decoded and coded picture checks")
