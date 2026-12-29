# SPDX-License-Identifier: GPL-3.0-only
"""Verify the native receipt format with an ephemeral test key. Never opens a prompt."""
import base64
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

helper = Path(sys.argv[1]).resolve(strict=True)
key = ec.generate_private_key(ec.SECP256R1())
point = key.public_key().public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
statement = json.dumps({"purpose": "HotSplice picture approval v1", "body": "a complete plan"})


def sign(text, private_key, *, flags=0x05):
    data = text.encode()
    if os.name != "nt":
        return private_key.sign(data, ec.ECDSA(hashes.SHA256()))
    auth_data = hashlib.sha256(b"hotsplice.local").digest() + bytes([flags]) + b"\x00" * 4
    challenge = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
    client = json.dumps({"type": "webauthn.get", "challenge": challenge, "origin": "https://hotsplice.local",
                         "crossOrigin": False}, separators=(",", ":")).encode()
    return auth_data + private_key.sign(auth_data + hashlib.sha256(client).digest(), ec.ECDSA(hashes.SHA256()))


def verify(text, receipt):
    enrollment = point[1:] + b"test credential" if os.name == "nt" else point
    packet = json.dumps({"statement": text, "enrollment": enrollment.hex(), "receipt": receipt.hex()})
    result = subprocess.run([helper, "verify"], input=packet, text=True, capture_output=True, timeout=10)
    return result.returncode == 0 and result.stdout == "ok\n"


receipt = sign(statement, key)
assert verify(statement, receipt)
assert not verify(statement.replace("complete", "different"), receipt)
assert not verify(statement, receipt[:-1] + bytes([receipt[-1] ^ 1]))
assert not verify(statement, sign(statement, ec.generate_private_key(ec.SECP256R1())))
if os.name == "nt":
    assert not verify(statement, sign(statement, key, flags=0x01))
    assert not verify(statement, sign(statement, key, flags=0x0d))
print("PASS native receipt verification, edited plan, damaged signature and substituted signer controls")
