"""Pure-Python Ed25519 (RFC 8032), ported from cp_crypto.py (Python 3, bytes in/out)."""

import hashlib
from typing import Optional, Tuple

_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _P - 2, _P) % _P
_SQRT_M1 = pow(2, (_P - 1) // 4, _P)

_Point = Tuple[int, int, int, int]


def _sha512(*parts: bytes) -> bytes:
    h = hashlib.sha512()
    for part in parts:
        h.update(part)
    return h.digest()


def _le_int(b: bytes) -> int:
    return int.from_bytes(b, "little")


def _int_le(n: int, length: int = 32) -> bytes:
    return n.to_bytes(length, "little")


def _recover_x(y: int, sign: int) -> Optional[int]:
    if y >= _P:
        return None
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P) % _P
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P != 0:
        x = x * _SQRT_M1 % _P
    if (x * x - x2) % _P != 0:
        return None
    if (x & 1) != sign:
        x = _P - x
    return x


_GY = 4 * pow(5, _P - 2, _P) % _P
_GX = _recover_x(_GY, 0)
assert _GX is not None
_G: _Point = (_GX, _GY, 1, _GX * _GY % _P)


def _add(p: _Point, q: _Point) -> _Point:
    a = (p[1] - p[0]) * (q[1] - q[0]) % _P
    b = (p[1] + p[0]) * (q[1] + q[0]) % _P
    c = 2 * p[3] * q[3] * _D % _P
    d = 2 * p[2] * q[2] % _P
    e, f, g, h = b - a, d - c, d + c, b + a
    return (e * f % _P, g * h % _P, f * g % _P, e * h % _P)


def _mul(s: int, p: _Point) -> _Point:
    q: _Point = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            q = _add(q, p)
        p = _add(p, p)
        s >>= 1
    return q


def _encode(p: _Point) -> bytes:
    zi = pow(p[2], _P - 2, _P)
    x, y = p[0] * zi % _P, p[1] * zi % _P
    return _int_le(y | ((x & 1) << 255), 32)


def _decode(s: bytes) -> Optional[_Point]:
    val = _le_int(s)
    y = val & ((1 << 255) - 1)
    x = _recover_x(y, val >> 255)
    if x is None:
        return None
    return (x, y, 1, x * y % _P)


def _clamp(h: bytes) -> int:
    a = _le_int(h[:32])
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a


def ed25519_public(seed: bytes) -> bytes:
    """Derive the 32-byte Ed25519 public key from a 32-byte seed."""
    if not isinstance(seed, (bytes, bytearray, memoryview)):
        raise TypeError("seed must be bytes")
    seed_b = bytes(seed)
    if len(seed_b) != 32:
        raise ValueError(f"seed must be 32 bytes, got {len(seed_b)}")
    return _encode(_mul(_clamp(_sha512(seed_b)), _G))


def ed25519_sign(seed: bytes, msg: bytes, public: Optional[bytes] = None) -> bytes:
    """Sign msg with a 32-byte Ed25519 seed and return the 64-byte signature."""
    if not isinstance(seed, (bytes, bytearray, memoryview)):
        raise TypeError("seed must be bytes")
    if not isinstance(msg, (bytes, bytearray, memoryview)):
        raise TypeError("msg must be bytes")
    seed_b = bytes(seed)
    msg_b = bytes(msg)
    if len(seed_b) != 32:
        raise ValueError(f"seed must be 32 bytes, got {len(seed_b)}")
    h = _sha512(seed_b)
    a = _clamp(h)
    if public is not None:
        if not isinstance(public, (bytes, bytearray, memoryview)):
            raise TypeError("public must be bytes")
        pub = bytes(public)
        if len(pub) != 32:
            raise ValueError(f"public key must be 32 bytes, got {len(pub)}")
    else:
        pub = _encode(_mul(a, _G))
    r = _le_int(_sha512(h[32:], msg_b)) % _L
    rp = _encode(_mul(r, _G))
    k = _le_int(_sha512(rp, pub, msg_b)) % _L
    return rp + _int_le((r + k * a) % _L, 32)


def ed25519_verify(public: bytes, msg: bytes, sig: bytes) -> bool:
    """Verify an Ed25519 signature. Returns False (never raises) on malformed inputs."""
    try:
        if (
            not isinstance(public, (bytes, bytearray, memoryview))
            or not isinstance(msg, (bytes, bytearray, memoryview))
            or not isinstance(sig, (bytes, bytearray, memoryview))
        ):
            return False
        pub_b = bytes(public)
        msg_b = bytes(msg)
        sig_b = bytes(sig)
    except (TypeError, ValueError):
        return False

    if len(sig_b) != 64 or len(pub_b) != 32:
        return False
    a = _decode(pub_b)
    r = _decode(sig_b[:32])
    s = _le_int(sig_b[32:])
    if a is None or r is None or s >= _L:
        return False
    k = _le_int(_sha512(sig_b[:32], pub_b, msg_b)) % _L
    return _encode(_mul(s, _G)) == _encode(_add(r, _mul(k, a)))
