#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Independent PIVX v4 signing vectors using Zcash ZIP 229 and ZIP 244 (MIT)."""

from hashlib import blake2b
import json
from struct import pack


SEED = 140229
RULE = (
    "Zero-based i. Start x = seed+i. Each byte takes the high byte after "
    "x = (1664525*x+1013904223) mod 2^32. Draw prevhash, then each action "
    "(cv, mark, rk, commitment, ephemeral, enc, out), then anchor. "
    "First three counts are 1, last is 50, otherwise 1+i%5. "
    "Flags cycle 1,2,3,5,6,7. Balance i-54. Proof and signatures zero. "
    "One input at index i, empty script, sequence 100+i. One OP_TRUE output "
    "of 200+i. Locktime i. Every odd i includes one zero Sapling output "
    "and value balance -1. Branch PIV2, pool 4, variant 0. "
    "Sign input 0 with OP_2 and amount 300+i for even groups of six, "
    "no input for odd groups. Types cycle 1,2,3,129,130,131. Display hex."
)


def digest(person, *fields):
    assert len(person) == 16
    return blake2b(b"".join(fields), digest_size=32, person=person).digest()


def size(n):
    if n < 253:
        return bytes([n])
    if n <= 65535:
        return b"\xfd" + pack("<H", n)
    return b"\xfe" + pack("<I", n)


def vector(i):
    x = SEED + i

    def draw(length):
        nonlocal x
        result = bytearray()
        for _ in range(length):
            x = (1664525 * x + 1013904223) & 0xffffffff
            result.append(x >> 24)
        return bytes(result)

    header = pack("<hh", 4, 0)
    prev = draw(32) + pack("<I", i)
    seq = pack("<I", 100 + i)
    output = pack("<q", 200 + i) + b"\x01\x51"
    lock = pack("<I", i)
    sap = b"\x00"
    sap_hashes = b""
    if i % 2:
        desc = bytes(32 * 3 + 580 + 80 + 192)
        sap = b"\x01" + pack("<q", -1) + b"\x00\x01" + desc + bytes(64)
        sap_hashes = bytes(32) + digest(b"PIVXSOutputHash" + b"\0", desc) + pack("<q", -1)

    n = 1 if i < 3 else 50 if i == 107 else 1 + i % 5
    actions, compact, memos, rest = [], [], [], []
    for _ in range(n):
        cv, mark, rk, cm, epk = (draw(32) for _ in range(5))
        enc, out = draw(580), draw(80)
        actions.append(cv + mark + rk + cm + epk + enc + out)
        compact.append(mark + cm + epk + enc[:52])
        memos.append(enc[52:564])
        rest.append(cv + rk + enc[564:] + out)
    tail = pack("<Bq", (1, 2, 3, 5, 6, 7)[i % 6], i - 54)
    anchor = draw(32)
    ironwood = digest(b"ZTxIdIronwd_H_v6",
                      digest(b"ZTxIdIrnActCH_v6", *compact),
                      digest(b"ZTxIdIrnActMH_v6", *memos),
                      digest(b"ZTxIdIrnActNH_v6", *rest), tail)
    pool = digest(b"PIVXPoolPartHash", b"\x04\x00", ironwood, anchor)
    mode = (1, 2, 3, 129, 130, 131)[i % 6]
    base = mode & 31
    has_input = (i // 6) % 2 == 0
    prevouts = bytes(32) if mode & 128 else digest(b"PIVXPrevoutHash\0", prev)
    sequences = digest(b"PIVXSequencHash\0", seq) if mode == 1 else bytes(32)
    outputs = bytes(32)
    if base == 1 or (base == 3 and has_input):
        outputs = digest(b"PIVXOutputsHash\0", output)
    signed = prev + b"\x01\x52" + pack("<q", 300 + i) + seq if has_input else b""
    result = digest(b"PIVXSigHash\0PIV2", header, prevouts, sequences, outputs,
                    sap_hashes, pool, signed, lock, pack("<I", mode))

    proof = 2720 + 2272 * n
    data = (size(n) + b"".join(actions) + tail + anchor + size(proof)
            + bytes(proof + 64 * (n + 1)))
    tx = (header + b"\x01" + prev + b"\x00" + seq + b"\x01" + output + lock + sap
          + b"PIV2\x01\x04\x00" + size(len(data)) + data)
    return result[::-1].hex(), tx.hex()


if __name__ == "__main__":
    hashes, payments = zip(*(vector(i) for i in range(108)))
    print(json.dumps(dict(seed=SEED, rule=RULE, payments=payments[:3], digests=hashes), indent=2))
