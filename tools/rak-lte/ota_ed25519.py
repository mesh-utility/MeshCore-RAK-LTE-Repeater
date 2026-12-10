#!/usr/bin/env python3
"""RFC 8032 Ed25519 (pure Python, stdlib only).

Seed is 32 bytes. Signatures are 64 bytes. Nothing here prints a seed or
a private scalar. `--selftest` checks RFC 8032 section 7.1 TEST 1 and TEST 2.
"""

import hashlib
import sys

P = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
D = (-121665 * pow(121666, P - 2, P)) % P
I = pow(2, (P - 1) // 4, P)  # sqrt(-1)

# Compressed base point (RFC 8032).
_B_BYTES = bytes.fromhex("5866666666666666666666666666666666666666666666666666666666666666")


def _sha512(data):
    return hashlib.sha512(data).digest()


def _inv(x):
    return pow(x, P - 2, P)


def _recover_x(y, sign):
    if y >= P:
        return None
    y2 = (y * y) % P
    x2 = ((y2 - 1) * _inv((D * y2 + 1) % P)) % P
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P != 0:
        x = (x * I) % P
    if (x * x - x2) % P != 0:
        return None
    if (x & 1) != sign:
        x = (-x) % P
    return x


def _decode_point(b):
    if len(b) != 32:
        return None
    y = int.from_bytes(b, "little")
    sign = (y >> 255) & 1
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    if x is None:
        return None
    return (x % P, y % P, 1, (x * y) % P)


def _encode_point(pt):
    x, y, z, _t = pt
    zi = _inv(z)
    x = (x * zi) % P
    y = (y * zi) % P
    out = bytearray(y.to_bytes(32, "little"))
    if x & 1:
        out[31] |= 0x80
    return bytes(out)


def _point_add(p, q):
    """Extended twisted Edwards addition (also doubles)."""
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = q
    a = ((y1 - x1) * (y2 - x2)) % P
    b = ((y1 + x1) * (y2 + x2)) % P
    c = (2 * t1 * t2 * D) % P
    d = (2 * z1 * z2) % P
    e = (b - a) % P
    f = (d - c) % P
    g = (d + c) % P
    h = (b + a) % P
    return ((e * f) % P, (g * h) % P, (f * g) % P, (e * h) % P)


def _point_mul(s, pt):
    q = (0, 1, 1, 0)  # identity
    while s:
        if s & 1:
            q = _point_add(q, pt)
        pt = _point_add(pt, pt)
        s >>= 1
    return q


_B = _decode_point(_B_BYTES)
if _B is None:
    raise RuntimeError("ed25519 base point failed to decode")


def _clamp(h0):
    a = int.from_bytes(h0, "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a


def public_from_seed(seed):
    if len(seed) != 32:
        raise ValueError("seed must be 32 bytes")
    h = _sha512(seed)
    a = _clamp(h[:32])
    return _encode_point(_point_mul(a, _B))


def sign(seed, message):
    if len(seed) != 32:
        raise ValueError("seed must be 32 bytes")
    if isinstance(message, str):
        message = message.encode("utf-8")
    h = _sha512(seed)
    a = _clamp(h[:32])
    prefix = h[32:]
    pub = _encode_point(_point_mul(a, _B))
    r = int.from_bytes(_sha512(prefix + message), "little") % L
    R = _encode_point(_point_mul(r, _B))
    k = int.from_bytes(_sha512(R + pub + message), "little") % L
    S = (r + k * a) % L
    return R + S.to_bytes(32, "little")


def verify(public, signature, message):
    if isinstance(message, str):
        message = message.encode("utf-8")
    if not isinstance(public, (bytes, bytearray)) or len(public) != 32:
        return False
    if not isinstance(signature, (bytes, bytearray)) or len(signature) != 64:
        return False
    A = _decode_point(bytes(public))
    R = _decode_point(bytes(signature[:32]))
    if A is None or R is None:
        return False
    S = int.from_bytes(signature[32:], "little")
    if S >= L:
        return False
    k = int.from_bytes(_sha512(bytes(signature[:32]) + bytes(public) + message), "little") % L
    lhs = _point_mul(S, _B)
    rhs = _point_add(R, _point_mul(k, A))
    return _encode_point(lhs) == _encode_point(rhs)


def _selftest():
    # RFC 8032 section 7.1 TEST 1 (empty message) and TEST 2 (0x72).
    cases = [
        (
            "rfc8032 7.1 test 1",
            bytes.fromhex(
                "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
            ),
            b"",
            bytes.fromhex(
                "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
            ),
            bytes.fromhex(
                "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"
            ),
        ),
        (
            "rfc8032 7.1 test 2",
            bytes.fromhex(
                "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb"
            ),
            bytes.fromhex("72"),
            bytes.fromhex(
                "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"
            ),
            bytes.fromhex(
                "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
                "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"
            ),
        ),
    ]
    ok = True
    for name, seed, msg, pub, sig in cases:
        got_pub = public_from_seed(seed)
        got_sig = sign(seed, msg)
        good = got_pub == pub and got_sig == sig and verify(pub, sig, msg)
        bad = verify(pub, sig, msg + b"\x00")
        print(("PASS " if good and not bad else "FAIL ") + name)
        if not (good and not bad):
            ok = False
    return 0 if ok else 1


def main(argv):
    if len(argv) == 2 and argv[1] == "--selftest":
        return _selftest()
    print("usage: ota_ed25519.py --selftest", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
