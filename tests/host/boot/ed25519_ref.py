"""ed25519_ref.py — signing, in pure Python 3 standard library.

The suites need valid signatures over manifests they build at test time: a manifest
for the wrong board still has to be *correctly signed*, or the test would prove the
signature check instead of the board check. Nothing in this repository ships a
signer — §10.4 compiles exactly one public key into the bootloader and the private
half belongs to the companion — so this exists only to make the tests possible.

§13.13 allows Python 3 standard library only, which is why this is forty lines of
integer arithmetic rather than a package.

It is checked against `cryptography` (OpenSSL's ed25519) before it is trusted; see
check_reference.py. A test signer that is wrong only makes a test pass, which is the
one kind of wrongness a test cannot catch on its own.
"""

import hashlib

P = 2 ** 255 - 19
L = 2 ** 252 + 27742317777372353535851937790883648493
D = (-121665 * pow(121666, P - 2, P)) % P
SQRT_M1 = pow(2, (P - 1) // 4, P)


def _recover_x(y, sign):
    if y >= P:
        return None
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P != 0:
        x = x * SQRT_M1 % P
    if (x * x - x2) % P != 0:
        return None
    if (x & 1) != sign:
        x = P - x
    return x


_BY = 4 * pow(5, P - 2, P) % P
_BX = _recover_x(_BY, 0)
B = (_BX % P, _BY % P, 1, _BX * _BY % P)   # extended coordinates


def _add(p1, p2):
    x1, y1, z1, t1 = p1
    x2, y2, z2, t2 = p2
    a = (y1 - x1) * (y2 - x2) % P
    b = (y1 + x1) * (y2 + x2) % P
    c = t1 * 2 * D * t2 % P
    d = z1 * 2 * z2 % P
    e = (b - a) % P
    f = (d - c) % P
    g = (d + c) % P
    h = (b + a) % P
    return (e * f % P, g * h % P, f * g % P, e * h % P)


def _mul(point, scalar):
    acc = (0, 1, 1, 0)
    # Most significant bit first: double, then add. Reversing this string is the
    # one-character way to get a scalar multiplication that is self-consistent and
    # wrong.
    for bit in bin(scalar)[2:]:
        acc = _add(acc, acc)
        if bit == "1":
            acc = _add(acc, point)
    return acc


def _encode(point):
    x, y, z, _ = point
    zinv = pow(z, P - 2, P)
    x = x * zinv % P
    y = y * zinv % P
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _expand(seed):
    if len(seed) != 32:
        raise ValueError("an ed25519 seed is 32 bytes")
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed):
    a, _ = _expand(seed)
    return _encode(_mul(B, a))


def sign(seed, message):
    a, prefix = _expand(seed)
    big_a = public_key(seed)
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % L
    big_r = _encode(_mul(B, r))
    k = int.from_bytes(hashlib.sha512(big_r + big_a + message).digest(), "little") % L
    s = (r + k * a) % L
    return big_r + int.to_bytes(s, 32, "little")


def verify(public, signature, message):
    """Only used to check this file against itself; the C code is the real verifier."""
    if len(signature) != 64:
        return False
    s = int.from_bytes(signature[32:], "little")
    if s >= L:
        return False
    a = _decode(public)
    r = _decode(signature[:32])
    if a is None or r is None:
        return False
    k = int.from_bytes(hashlib.sha512(signature[:32] + public + message).digest(), "little")
    lhs = _mul(B, s)
    rhs = _add(r, _mul(a, k))
    return _encode(lhs) == _encode(rhs)


def _decode(enc):
    if len(enc) != 32:
        return None
    value = int.from_bytes(enc, "little")
    sign_bit = value >> 255
    y = value & ((1 << 255) - 1)
    x = _recover_x(y, sign_bit)
    if x is None:
        return None
    return (x, y, 1, x * y % P)
