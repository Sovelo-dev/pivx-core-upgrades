# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Independent BIP 158 basic filter encoder and reader for functional tests."""

from io import BytesIO
from struct import unpack

from .messages import deser_compact_size, hash256, ser_compact_size
from .siphash import siphash_round

M = 784931
P = 19


def mapped_hash(block_hash, count, script):
    """SipHash-2-4 on a byte string, then BIP 158 range reduction."""
    k0, k1 = unpack("<QQ", bytes.fromhex(block_hash)[::-1][:16])
    v0, v1 = 0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1
    v2, v3 = 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1
    padded = script + bytes(7 - len(script) % 8) + bytes([len(script) % 256])
    for offset in range(0, len(padded), 8):
        word = int.from_bytes(padded[offset:offset + 8], "little")
        state = siphash_round(v0, v1, v2, v3 ^ word)
        v0, v1, v2, v3 = siphash_round(*state)
        v0 ^= word
    v2 ^= 255
    for _ in range(4):
        v0, v1, v2, v3 = siphash_round(v0, v1, v2, v3)
    return ((v0 ^ v1 ^ v2 ^ v3) * count * M) >> 64


def basic_filter(block_hash, outputs, spent):
    scripts = {s for s in outputs if s and s[0] != 0x6a}
    scripts.update(s for s in spent if s)
    count = len(scripts)
    bits = ""
    last = 0
    for value in sorted(mapped_hash(block_hash, count, s) for s in scripts):
        quotient, remainder = divmod(value - last, 1 << P)
        bits += "1" * quotient + "0" + format(remainder, "019b")
        last = value
    bits += "0" * (-len(bits) % 8)
    return (ser_compact_size(count) + bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))).hex()


def filter_header(filters):
    """Compute the BIP 157 header from zero, reversing only for display."""
    header = bytes(32)
    for entry in filters:
        header = hash256(hash256(bytes.fromhex(entry["filter"])) + header)
    return header[::-1].hex()


def matches(block_hash, encoded, script):
    stream = BytesIO(bytes.fromhex(encoded))
    count = deser_compact_size(stream)
    target = mapped_hash(block_hash, count, script)
    bits = (byte >> shift & 1 for byte in stream.read() for shift in reversed(range(8)))
    value = 0
    for _ in range(count):
        delta = 0
        while next(bits):
            delta += 1
        for _ in range(P):
            delta = 2 * delta + next(bits)
        value += delta
        if value >= target:
            return value == target
    return False


def check_vector():
    # BIP 158 Bitcoin testnet genesis example (CC0-1.0).
    block_hash = "000000000933ea01ad0ee984209779baaec3ced90fa3f408719526f8d77f4943"
    script = bytes.fromhex("4104678afdb0fe5548271967f1a67130b7105cd6a828e03909a67962e0ea1f61"
                           "deb649f6bc3f4cef38c4f35504e51ec112de5c384df7ba0b8d578a4c702b6bf11d5fac")
    assert basic_filter(block_hash, [script], []) == "019dfca8"
    assert matches(block_hash, "019dfca8", script)
