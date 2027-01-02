# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""ZIP 316 revision 2 (MIT) test codec. Allow arbitrary parts for refusal tests."""

from hashlib import blake2b
from io import BytesIO

from .bech32 import CHARSET, bech32_hrp_expand, bech32_polymod, convertbits
from .messages import deser_compact_size, ser_compact_size

BECH32M = 0x2bc830a3


def jumble(data, inverse=False):
    size = min(64, len(data) // 2)
    left, right = data[:size], data[size:]

    def xor(a, b):
        return bytes(x ^ y for x, y in zip(a, b))

    # Each G round masks the right side in 64-byte blocks. H masks the left.
    for step in (reversed(range(4)) if inverse else range(4)):
        index = bytes([step // 2])
        if step % 2:
            person = b'UA_F4Jumble_H' + index + bytes(2)
            left = xor(left, blake2b(right, digest_size=size, person=person).digest())
        else:
            mask = b''.join(blake2b(left, person=b'UA_F4Jumble_G' + index + j.to_bytes(2, 'little')).digest()
                            for j in range((len(right) + 63) // 64))
            right = xor(right, mask)
    return left + right


def encode(name, parts):
    body = b''.join(ser_compact_size(t) + ser_compact_size(len(v)) + v for t, v in sorted(parts.items()))
    data = convertbits(jumble(body + name.encode().ljust(16, b'\0')), 8, 5)
    check = bech32_polymod(bech32_hrp_expand(name) + data + [0] * 6) ^ BECH32M
    data.extend((check >> shift) & 31 for shift in range(25, -1, -5))
    return name + '1' + ''.join(CHARSET[d] for d in data)


def decode(address):
    name, _, text = address.rpartition('1')
    data = [CHARSET.index(c) for c in text]
    assert bech32_polymod(bech32_hrp_expand(name) + data) == BECH32M
    raw = jumble(bytes(convertbits(data[:-6], 5, 8, False)), inverse=True)
    assert raw[-16:] == name.encode().ljust(16, b'\0')
    stream = BytesIO(raw[:-16])
    parts = {}
    while stream.tell() < len(raw) - 16:
        tag = deser_compact_size(stream)
        length = deser_compact_size(stream)
        parts[tag] = stream.read(length)
        assert len(parts[tag]) == length
    assert encode(name, parts) == address
    return name, parts


def check_vectors():
    # zcash/zcash-test-vectors, unified_address (MIT or Apache 2.0).
    def check(parts, address):
        assert encode('u', parts) == address
        assert decode(address) == ('u', parts)

    check({
        2: bytes.fromhex("eee19641bc6b802f353eb793f728b17a277ef0358696a24a7122bc56537b229647f3810d27ce45227c6f39"),
    },
        "u187vrwl4ampyxd5m6aj38n4ndkmj8v6gs97hkt23aps3sn5k89a0gk2smluexgdprcrtm56ezc5c7tjwlrnnl79"
        "tjtrxmqd42c5mpyz7g")
    check({
        2: bytes.fromhex("99ae333db1074fca1a6a94bed3ea548c1db2512dfbe75af9e84c162260b4813bb6bdb4443969daa5713ff1"),
        3: bytes.fromhex("cdf7fed0d0822fd849cffb20a4d5ee701ad8141e66d81ddfabf87875117c05092240603c546b8dc187cd8c"),
        0xfffc: bytes.fromhex(
            "657b43ee8da645443814cc7329f3e9b4e54c236c29af3923101756d9fa4bd0f7d2ddaacb6b0f86a2658e0a07"
            "a05ac5b950051cd24c47a88d13d659ba2a46ca1830816d09cd7646f76f716abec5de"),
    },
        "u1xdrenc94696j8clxa2xnkdg8xd5t3y8s24urctyxu87vggv0u46qr4lkpnh7gqqdev9wwugt6xkv8c8du8ufhf"
        "l8nfjnzusf6cw20wpm85hlshmnmj2lkyhka9rua7qw7kr0xeajk7y2rlsuwl6z6l5l3wq3v6rrqt9e8zy7sc7pww"
        "45jznrj4xy6h9rp4kjy5xtl5upr30u4cyk58kv3t80k3p8w97k3e345h7avmjylxakx6sgyk5ss8th5kqay50ewa"
        "v62eeep7tghzejaflsdstpwz55haex398jqpq27007me2")
