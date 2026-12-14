"""Minisign public key and signature reading, signing, and verification (spec 91 section 3)."""

import base64
import binascii
import hashlib
import hmac
import time
from dataclasses import dataclass
from typing import Optional

from .ed25519 import ed25519_public, ed25519_sign, ed25519_verify

UNTRUSTED_PREFIX = "untrusted comment: "
TRUSTED_PREFIX = "trusted comment: "
ALG_ED_RAW = b"Ed"
ALG_ED_PREHASH = b"ED"


class MinisignError(ValueError):
    """Raised when a minisign public key or signature is malformed or fails verification."""


@dataclass(frozen=True)
class MinisignPublicKey:
    """Parsed minisign public key."""

    key_id: bytes
    public_key: bytes
    untrusted_comment: str


@dataclass(frozen=True)
class MinisignSignature:
    """Parsed 4-line minisign signature."""

    algorithm: bytes
    key_id: bytes
    signature: bytes
    trusted_comment: str
    global_signature: bytes
    untrusted_comment: str


def key_id_for_public(public_key: bytes) -> bytes:
    """Compute the 8-byte key id as the first 8 bytes of SHA-512(public_key) per spec 91 section 3."""
    if not isinstance(public_key, (bytes, bytearray, memoryview)) or len(public_key) != 32:
        raise MinisignError("public_key must be 32 bytes")
    return hashlib.sha512(bytes(public_key)).digest()[:8]


def _b64_decode(line: str, label: str) -> bytes:
    try:
        return base64.b64decode(line.encode("ascii"), validate=True)
    except (UnicodeEncodeError, binascii.Error) as exc:
        raise MinisignError(f"invalid base64 in {label}: {exc}") from exc


def _check_single_line(text: str, label: str) -> str:
    if not isinstance(text, str):
        raise MinisignError(f"{label} must be a string")
    if "\n" in text or "\r" in text:
        raise MinisignError(f"{label} must not contain newlines")
    return text


def parse_pubkey(pub_text: str) -> MinisignPublicKey:
    """Parse a 2-line minisign public key file."""
    if not isinstance(pub_text, str):
        raise MinisignError("public key text must be a string")
    lines = pub_text.splitlines()
    while lines and lines[-1] == "":
        lines.pop()
    if len(lines) != 2:
        raise MinisignError(f"minisign public key must have 2 lines, got {len(lines)}")
    if not lines[0].startswith(UNTRUSTED_PREFIX):
        raise MinisignError("minisign public key line 1 must start with 'untrusted comment: '")
    raw = _b64_decode(lines[1].strip(), "public key")
    if len(raw) != 42:
        raise MinisignError(f"minisign public key payload must be 42 bytes, got {len(raw)}")
    if raw[:2] != ALG_ED_RAW:
        raise MinisignError(f"unsupported minisign public key algorithm {raw[:2]!r}")
    return MinisignPublicKey(
        key_id=raw[2:10],
        public_key=raw[10:42],
        untrusted_comment=lines[0][len(UNTRUSTED_PREFIX):],
    )


def parse_minisig(minisig_text: str) -> MinisignSignature:
    """Parse a 4-line minisign .minisig file."""
    if not isinstance(minisig_text, str):
        raise MinisignError("signature text must be a string")
    lines = minisig_text.splitlines()
    while lines and lines[-1] == "":
        lines.pop()
    if len(lines) != 4:
        raise MinisignError(f"minisign signature must have 4 lines, got {len(lines)}")
    if not lines[0].startswith(UNTRUSTED_PREFIX):
        raise MinisignError("minisign signature line 1 must start with 'untrusted comment: '")
    if not lines[2].startswith(TRUSTED_PREFIX):
        raise MinisignError("minisign signature line 3 must start with 'trusted comment: '")

    sig_blob = _b64_decode(lines[1].strip(), "signature")
    if len(sig_blob) != 74:
        raise MinisignError(f"minisign signature payload must be 74 bytes, got {len(sig_blob)}")
    alg = sig_blob[:2]
    if alg not in (ALG_ED_RAW, ALG_ED_PREHASH):
        raise MinisignError(f"unsupported minisign signature algorithm {alg!r}")

    global_sig = _b64_decode(lines[3].strip(), "global signature")
    if len(global_sig) != 64:
        raise MinisignError(f"minisign global signature must be 64 bytes, got {len(global_sig)}")

    return MinisignSignature(
        algorithm=alg,
        key_id=sig_blob[2:10],
        signature=sig_blob[10:74],
        trusted_comment=lines[2][len(TRUSTED_PREFIX):],
        global_signature=global_sig,
        untrusted_comment=lines[0][len(UNTRUSTED_PREFIX):],
    )


def pubkey_text(
    seed: bytes,
    key_id: Optional[bytes] = None,
    untrusted_comment: Optional[str] = None,
) -> str:
    """Format a 2-line minisign .pub file from a 32-byte Ed25519 seed."""
    try:
        pub = ed25519_public(seed)
    except (TypeError, ValueError) as exc:
        raise MinisignError(f"invalid seed: {exc}") from exc
    if key_id is None:
        kid = key_id_for_public(pub)
    else:
        if not isinstance(key_id, (bytes, bytearray, memoryview)) or len(key_id) != 8:
            raise MinisignError("key_id must be 8 bytes")
        kid = bytes(key_id)
    if untrusted_comment is None:
        # Minisign prints key id as little-endian hex in comments; raw bytes on line 2 are untouched.
        comment = f"minisign public key {kid[::-1].hex().upper()}"
    else:
        comment = _check_single_line(untrusted_comment, "untrusted_comment")
    payload = base64.b64encode(ALG_ED_RAW + kid + pub).decode("ascii")
    return f"{UNTRUSTED_PREFIX}{comment}\n{payload}\n"


def sign(
    seed: bytes,
    data: bytes,
    trusted_comment: Optional[str] = None,
    untrusted_comment: Optional[str] = None,
    *,
    key_id: Optional[bytes] = None,
    prehash: bool = True,
) -> str:
    """Sign data and return the 4-line .minisig text (algorithm ED by default)."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise MinisignError("data must be bytes")
    data_b = bytes(data)
    try:
        pub = ed25519_public(seed)
    except (TypeError, ValueError) as exc:
        raise MinisignError(f"invalid seed: {exc}") from exc

    if key_id is None:
        kid = key_id_for_public(pub)
    else:
        if not isinstance(key_id, (bytes, bytearray, memoryview)) or len(key_id) != 8:
            raise MinisignError("key_id must be 8 bytes")
        kid = bytes(key_id)

    if trusted_comment is None:
        t_comment = f"timestamp:{int(time.time())} file:index.json"
    else:
        t_comment = _check_single_line(trusted_comment, "trusted_comment")

    if untrusted_comment is None:
        u_comment = "signature from g80card"
    else:
        u_comment = _check_single_line(untrusted_comment, "untrusted_comment")

    if prehash:
        alg = ALG_ED_PREHASH
        signed_payload = hashlib.blake2b(data_b, digest_size=64).digest()
    else:
        alg = ALG_ED_RAW
        signed_payload = data_b

    sig = ed25519_sign(seed, signed_payload, pub)
    global_sig = ed25519_sign(seed, sig + t_comment.encode("utf-8"), pub)

    line2 = base64.b64encode(alg + kid + sig).decode("ascii")
    line4 = base64.b64encode(global_sig).decode("ascii")
    return (
        f"{UNTRUSTED_PREFIX}{u_comment}\n"
        f"{line2}\n"
        f"{TRUSTED_PREFIX}{t_comment}\n"
        f"{line4}\n"
    )


def verify(data: bytes, minisig_text: str, pub_text: str) -> str:
    """Verify data against minisig_text and pub_text.

    Accepts both 'ED' (BLAKE2b-512 prehashed) and 'Ed' (raw). Returns the verified
    trusted comment text on success; raises MinisignError on any failure.
    """
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise MinisignError("data must be bytes")
    data_b = bytes(data)

    pub = parse_pubkey(pub_text)
    msig = parse_minisig(minisig_text)

    if not hmac.compare_digest(msig.key_id, pub.key_id):
        raise MinisignError(
            f"key id mismatch: signature has {msig.key_id.hex()}, public key has {pub.key_id.hex()}"
        )

    if msig.algorithm == ALG_ED_PREHASH:
        signed_payload = hashlib.blake2b(data_b, digest_size=64).digest()
    elif msig.algorithm == ALG_ED_RAW:
        signed_payload = data_b
    else:
        raise MinisignError(f"unsupported minisign algorithm {msig.algorithm!r}")

    if not ed25519_verify(pub.public_key, signed_payload, msig.signature):
        raise MinisignError("invalid file signature")

    global_msg = msig.signature + msig.trusted_comment.encode("utf-8")
    if not ed25519_verify(pub.public_key, global_msg, msig.global_signature):
        raise MinisignError("invalid global signature (trusted comment check failed)")

    return msig.trusted_comment
