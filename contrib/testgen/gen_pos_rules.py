#!/usr/bin/env python3
# Distributed under the MIT software license. See COPYING.
"""Generate stake cases with exact integer multiplication and division."""

import json
import random

rng = random.Random(7)
space = 1 << 256
rows = []
for i in range(1000):
    exponent = rng.randrange(26, 33)
    mantissa = rng.randrange(0x10000, 0x800000)
    bits = (exponent << 24) | mantissa
    gap = rng.randrange(0, 2200)
    limit = mantissa * 256 ** (exponent - 3)
    for threshold in range(600, 1800, 120):
        if gap > threshold:
            limit = min(limit * 2, space - 1)

    weight = rng.randrange(1, min(10**13, space // limit) + 2)
    value = 100 * weight + rng.randrange(100)
    target = weight * limit
    ticket = rng.randrange(space)
    if i % 2 and target < space:
        ticket = min(space - 1, target + rng.choice([-1, 0, 1]))
    rows.append([bits, gap, value, f"{ticket:064x}", ticket < target, str(space // (limit + 1))])

print("[")
print(",\n".join(map(json.dumps, rows)))
print("]")
