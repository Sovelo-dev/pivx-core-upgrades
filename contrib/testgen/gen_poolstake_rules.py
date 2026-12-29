# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.
"""
Prints the table for src/test/poolstake_tests.cpp: the pay and age rules of
pool stakes, worked out a second time without the C++ code.

Usage:

    python3 gen_poolstake_rules.py > ../../src/test/data/poolstake_rules.json

Each line is [function, inputs ..., answer]. Amounts are in base units, work is
in hex. There is no chance in it: every run prints the same table.
"""

import json

COIN = 100000000
INT_MAX = 2**31 - 1
INT_MIN = -2**31
INT64_MAX = 2**63 - 1
INT64_MIN = -2**63

# set of numbers: (blocks between two marks, target)
SETS = {'main': (1440, 5000000 * COIN), 'regtest': (20, 50)}
LEAST_BLOCKS = 525600


# The rules. Python's // rounds down, also below zero.

def last_mark(mark, h):
    return (h - 1) // mark * mark if h >= 1 else -1


def stake_marks(mark, h):
    newest = (h - mark) // mark * mark
    return [m if m >= 0 else -1 for m in (newest, newest - mark)]


def measured_stake(mark, n, work_last, work_first, time_last, time_first):
    work, seconds = work_last - work_first, time_last - time_first
    if mark < n or work <= 0 or seconds <= 0:
        return 0
    if work >= 2**200:
        return INT64_MAX
    return min(INT64_MAX, 15 * 100 * work // seconds)


def scale_pay(full, target, stake):
    if full <= 0 or stake >= target or target <= 0:
        return 0
    return full * (target - max(stake, 0)) // target


def public_pay(target, least, full, stake, h, start):
    if start < 0 or h < start:
        return full
    pay = scale_pay(full, target, stake)
    if h < start + LEAST_BLOCKS:
        pay = max(pay, min(full, least))
    return pay


# The cases

def around_marks(mark):
    """Both sides of the first 20 marks, and the ends of the range."""
    for k in range(1, 21):
        for h in (k * mark - 1, k * mark, k * mark + 1):
            yield h
    for h in (INT_MIN, 0, 1, INT_MAX):
        yield h


def scale_cases():
    target = SETS['main'][1]
    for i in range(101):                        # the whole scale
        yield COIN, target, target // 100 * i
    step = target // COIN                       # so much stake costs one base unit of pay
    for k in range(1, 21):                      # rounding close to the target
        for r in (-1, 0, 1):
            yield COIN, target, target - (step * k + r)
    for k in range(1, 21):                      # rounding close to zero
        for r in (-1, 0, 1):
            yield COIN, target, step * k + r
    for stake in range(52):                     # the small target of the local test network
        yield 7, SETS['regtest'][1], stake
    for case in ((COIN, target, 25), (COIN, target, target - 4999975), (4 * COIN, target, target // 2),
                 (COIN, target, 3 * target), (COIN, target, INT64_MAX),
                 (INT64_MAX, INT64_MAX, 0), (INT64_MAX, INT64_MAX, 1), (INT64_MAX, INT64_MAX, INT64_MAX - 1),
                 (INT64_MAX, target, target - 1),
                 (COIN, target, -1), (COIN, target, INT64_MIN), (0, target, 0), (-1, target, 0),
                 (COIN, 0, 0), (COIN, -1, -2)):
        yield case


def measured_cases():
    for w in range(1, 21):                      # 1.5 units for each unit of work, rounded down
        yield 10080, 10080, 2**100 + w, 2**100, 1700001000, 1700000000
    for mark, n in ((10079, 10080), (10080, 10080), (129599, 129600), (129600, 129600), (39, 40), (40, 40), (-1, 40)):
        yield mark, n, 1000, 0, 1000, 0
    for work_last, work_first, time_last, time_first in (
            (1000, 1000, 1000, 0), (999, 1000, 1000, 0), (1000, 0, 1000, 1000), (1000, 0, 999, 1000),
            (1, 0, 1500, 0), (1, 0, 1501, 0),
            (2**63 - 2, 0, 1500, 0), (2**63 - 1, 0, 1500, 0), (2**63, 0, 1500, 0), (2**64, 0, 1500, 0),
            (2**200 + 5, 2**200, 10, 0),
            (2**200 - 1, 0, 1, 0), (2**200, 0, 1, 0), (2**254, 0, 1, 0), (2**256 - 1, 0, 1, 0),
            (2**64 - 1, 0, INT64_MAX, INT64_MIN)):
        yield 40, 40, work_last, work_first, time_last, time_first


def public_cases():
    target, first = SETS['main'][1], 1000000
    last = first + LEAST_BLOCKS - 1             # the last block with a least pay
    least = COIN // 4
    for case in ((least, COIN, target, first - 1, first), (least, COIN, target, first, first),
                 (least, COIN, target, last, first), (least, COIN, target, last + 1, first),
                 (least, COIN // 5, target, last, first), (least, COIN, target // 2, last, first),
                 (0, COIN, target // 2, first - 1, first), (0, COIN, target // 2, first, first),
                 (0, COIN, target, first, first), (0, COIN, 3 * target, first, first),
                 (0, COIN, target, 5, -1), (0, COIN, target, 0, 0),
                 (least, COIN, target, INT_MAX - 1, INT_MAX), (least, COIN, target, INT_MAX, INT_MAX)):
        yield ('main',) + case
    for stake, h in ((25, 299), (25, 300), (49, 300), (50, 300), (51, 300)):
        yield 'regtest', 0, 247 * COIN, stake, h, 300


SIZES = (100 * COIN, 1000 * COIN, 5000 * COIN)
OTHER_SIZES = (2000 * COIN, 5000 * COIN + 1, 5000 * COIN - 1, 1000 * COIN + 1, 1000 * COIN - 1, 100 * COIN + 1,
               100 * COIN - 1, 0, -1, -100 * COIN, -1000 * COIN, -5000 * COIN, 10000 * COIN, 100, 1000, 5000,
               INT64_MAX, INT64_MIN)


def rows():
    for name, (mark, _) in SETS.items():
        for h in around_marks(mark):
            yield ['last_mark', name, h, last_mark(mark, h)]
    for name, (mark, _) in SETS.items():
        for h in around_marks(mark):
            yield ['stake_marks', name, h] + stake_marks(mark, h)
    for case in scale_cases():
        yield ['scale_pay', *case, scale_pay(*case)]
    for case in measured_cases():
        mark, n, work_last, work_first, time_last, time_first = case
        yield ['measured_stake', mark, n, '%x' % work_last, '%x' % work_first, time_last, time_first, measured_stake(*case)]
    for week, quarter in ((1, 2), (2, 1), (5, 5), (0, INT64_MAX), (INT64_MAX, 0)):
        yield ['pool_stake', week, quarter, min(week, quarter)]
    for name, *case in public_cases():
        yield ['public_pay', name, *case, public_pay(SETS[name][1], *case)]
    for amount in SIZES + OTHER_SIZES:
        yield ['stake_size', amount, amount in SIZES]


if __name__ == '__main__':
    print('[\n' + ',\n'.join(json.dumps(row) for row in rows()) + '\n]')
