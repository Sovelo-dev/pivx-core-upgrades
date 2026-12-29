// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "test/test_pivx.h"

#include "test/data/poolstake_rules.json.h"

#include "consensus/params.h"
#include "consensus/poolstake.h"

#include <limits>
#include <map>
#include <string>

#include <boost/test/unit_test.hpp>

#include <univalue.h>

extern UniValue read_json(const std::string& jsondata);

static const int64_t MAX64 = std::numeric_limits<int64_t>::max();
static const int64_t MIN64 = std::numeric_limits<int64_t>::min();
static const CAmount TARGET = 5000000 * COIN;

static PoolStakeParams SetOf(const UniValue& name)
{
    BOOST_REQUIRE(name.get_str() == "main" || name.get_str() == "regtest");
    return GetPoolStakeParams(name.get_str() == "regtest");
}

BOOST_FIXTURE_TEST_SUITE(poolstake_tests, BasicTestingSetup)

// The table follows contrib/testgen/gen_poolstake_rules.py, which works the rules out without the C++ code
BOOST_AUTO_TEST_CASE(poolstake_table)
{
    const UniValue table = read_json(std::string(json_tests::poolstake_rules, json_tests::poolstake_rules + sizeof(json_tests::poolstake_rules)));
    std::map<std::string, int> count;

    for (unsigned int i = 0; i < table.size(); i++) {
        const UniValue& t = table[i];
        const std::string row = t.write();
        const std::string f = t[0].get_str();
        count[f]++;
        if (f == "last_mark") {
            BOOST_REQUIRE_MESSAGE(t.size() == 4, row);
            BOOST_CHECK_MESSAGE(LastMark(t[2].get_int(), SetOf(t[1])) == t[3].get_int(), row);
        } else if (f == "stake_marks") {
            BOOST_REQUIRE_MESSAGE(t.size() == 5, row);
            BOOST_CHECK_MESSAGE(StakeMarks(t[2].get_int(), SetOf(t[1])) == std::make_pair(t[3].get_int(), t[4].get_int()), row);
        } else if (f == "scale_pay") {
            BOOST_REQUIRE_MESSAGE(t.size() == 5, row);
            BOOST_CHECK_MESSAGE(ScalePay(t[1].get_int64(), t[2].get_int64(), t[3].get_int64()) == t[4].get_int64(), row);
        } else if (f == "measured_stake") {
            BOOST_REQUIRE_MESSAGE(t.size() == 8, row);
            BOOST_CHECK_MESSAGE(MeasuredStake(t[1].get_int(), t[2].get_int(), arith_uint256(t[3].get_str()), arith_uint256(t[4].get_str()),
                                              t[5].get_int64(), t[6].get_int64()) == t[7].get_int64(), row);
        } else if (f == "pool_stake") {
            BOOST_REQUIRE_MESSAGE(t.size() == 4, row);
            BOOST_CHECK_MESSAGE(PoolStake(t[1].get_int64(), t[2].get_int64()) == t[3].get_int64(), row);
        } else if (f == "public_pay") {
            BOOST_REQUIRE_MESSAGE(t.size() == 8, row);
            PoolStakeParams params = SetOf(t[1]);
            params.nLeastPay = t[2].get_int64();
            BOOST_CHECK_MESSAGE(PublicPay(t[3].get_int64(), t[4].get_int64(), t[5].get_int(), t[6].get_int(), params) == t[7].get_int64(), row);
        } else if (f == "stake_size") {
            BOOST_REQUIRE_MESSAGE(t.size() == 3, row);
            BOOST_CHECK_MESSAGE(IsStakeSize(t[1].get_int64()) == t[2].get_bool(), row);
        } else {
            BOOST_ERROR("unknown function in the table: " + row);
        }
    }

    // A cut table must not pass
    BOOST_CHECK_GE(table.size(), 500U);
    BOOST_CHECK_EQUAL(count["last_mark"], 128);
    BOOST_CHECK_EQUAL(count["stake_marks"], 128);
    BOOST_CHECK_EQUAL(count["scale_pay"], 288);
    BOOST_CHECK_EQUAL(count["measured_stake"], 43);
    BOOST_CHECK_EQUAL(count["pool_stake"], 5);
    BOOST_CHECK_EQUAL(count["public_pay"], 19);
    BOOST_CHECK_EQUAL(count["stake_size"], 21);
}

BOOST_AUTO_TEST_CASE(poolstake_params)
{
    const PoolStakeParams main = GetPoolStakeParams(false);
    BOOST_CHECK_EQUAL(main.nMark, 1440);
    BOOST_CHECK_EQUAL(main.nWeek, 10080);
    BOOST_CHECK_EQUAL(main.nQuarter, 129600);
    BOOST_CHECK_EQUAL(main.nTarget, 500000000000000LL);
    BOOST_CHECK_EQUAL(main.nLeastPay, 0);
    BOOST_CHECK_EQUAL(main.nLeastBlocks, 525600);

    const PoolStakeParams regtest = GetPoolStakeParams(true);
    BOOST_CHECK_EQUAL(regtest.nMark, 20);
    BOOST_CHECK_EQUAL(regtest.nWeek, 40);
    BOOST_CHECK_EQUAL(regtest.nQuarter, 120);
    BOOST_CHECK_EQUAL(regtest.nTarget, 50);
    BOOST_CHECK_EQUAL(regtest.nLeastPay, 0);
    BOOST_CHECK_EQUAL(regtest.nLeastBlocks, 525600);

    // Both measures start and end at marks
    for (const PoolStakeParams& params : {main, regtest}) {
        BOOST_CHECK_EQUAL(params.nWeek % params.nMark, 0);
        BOOST_CHECK_EQUAL(params.nQuarter % params.nMark, 0);
    }
}

BOOST_AUTO_TEST_CASE(poolstake_marks)
{
    for (const bool fRegTest : {false, true}) {
        const PoolStakeParams params = GetPoolStakeParams(fRegTest);
        const int n = params.nMark;
        // A mark does not decide for its own block
        BOOST_CHECK_EQUAL(LastMark(1, params), 0);
        BOOST_CHECK_EQUAL(LastMark(n, params), 0);
        BOOST_CHECK_EQUAL(LastMark(n + 1, params), n);
        // For every height: the last mark is a mark, below the block, and the next one is not below it
        for (int h = 1; h <= 3 * n + 1; h++) {
            const int m = LastMark(h, params);
            BOOST_CHECK(m % n == 0 && m < h && m + n >= h);
            const std::pair<int, int> marks = StakeMarks(h, params);
            if (h < n) {
                BOOST_CHECK(marks == std::make_pair(-1, -1));
            } else {
                // The newest one is one to two times nMark old
                BOOST_CHECK(marks.first % n == 0 && h - marks.first >= n && h - marks.first < 2 * n);
                BOOST_CHECK_EQUAL(marks.second, h < 2 * n ? -1 : marks.first - n);
            }
        }
    }
    const PoolStakeParams params = GetPoolStakeParams(false);
    BOOST_CHECK(StakeMarks(1439, params) == std::make_pair(-1, -1));
    BOOST_CHECK(StakeMarks(1440, params) == std::make_pair(0, -1));
    BOOST_CHECK(StakeMarks(2879, params) == std::make_pair(0, -1));
    BOOST_CHECK(StakeMarks(2880, params) == std::make_pair(1440, 0));
}

BOOST_AUTO_TEST_CASE(poolstake_scale)
{
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, 0), COIN);
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, 2500000 * COIN), COIN / 2);
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, 25), 99999999);
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, TARGET - 5000000), 1);
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, TARGET - 4999975), 0);
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, TARGET), 0);
    // The largest amounts
    BOOST_CHECK_EQUAL(ScalePay(MAX64, MAX64, 0), MAX64);
    BOOST_CHECK_EQUAL(ScalePay(MAX64, MAX64, 1), MAX64 - 1);
    BOOST_CHECK_EQUAL(ScalePay(MAX64, TARGET, MAX64), 0);
    // Wrong input never gives a negative pay or more than the full one
    BOOST_CHECK_EQUAL(ScalePay(COIN, TARGET, MIN64), COIN);
    BOOST_CHECK_EQUAL(ScalePay(MIN64, TARGET, 0), 0);
    BOOST_CHECK_EQUAL(ScalePay(COIN, 0, -1), 0);
    BOOST_CHECK_EQUAL(ScalePay(COIN, MIN64, MIN64), 0);
}

BOOST_AUTO_TEST_CASE(poolstake_public_pay)
{
    PoolStakeParams params = GetPoolStakeParams(false);
    const int start = 1000;
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, start - 1, start, params), COIN);
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, start, start, params), 0);
    // A scale without a start height changes nothing
    const int never = Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT;
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, 0, never, params), COIN);
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, std::numeric_limits<int>::max(), never, params), COIN);
    // The option for the first year
    params.nLeastPay = COIN / 4;
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, start + 525599, start, params), COIN / 4);
    BOOST_CHECK_EQUAL(PublicPay(COIN, TARGET, start + 525600, start, params), 0);
    BOOST_CHECK_EQUAL(PublicPay(COIN / 5, TARGET, start, start, params), COIN / 5);
}

BOOST_AUTO_TEST_CASE(poolstake_measure)
{
    // Every tenth block of 90 days from the pool, 60 seconds apart, with 2^60 work each:
    // 1,500 * 2^60 / 600 = 2.5 * 2^60
    const arith_uint256 each = arith_uint256(1) << 60;
    const arith_uint256 before = arith_uint256(1) << 90;
    const CAmount expected = 5 * ((int64_t)1 << 59);
    const CAmount quarter = MeasuredStake(129600, 129600, before + each * 12960, before, 1700000000 + 129600 * 60, 1700000000);
    const CAmount week = MeasuredStake(129600, 10080, before + each * 1008, before, 1700000000 + 10080 * 60, 1700000000);
    BOOST_CHECK_EQUAL(quarter, expected);
    BOOST_CHECK_EQUAL(week, expected);
    BOOST_CHECK_EQUAL(PoolStake(week, 0), 0);
    // Multiply first, divide last
    BOOST_CHECK_EQUAL(MeasuredStake(40, 40, arith_uint256(1), arith_uint256(), 1000, 0), 1);
    // A height without a mark
    BOOST_CHECK_EQUAL(MeasuredStake(LastMark(0, GetPoolStakeParams(true)), 40, arith_uint256(1), arith_uint256(), 1, 0), 0);
}

BOOST_AUTO_TEST_CASE(poolstake_sizes)
{
    for (const CAmount n : {100 * COIN, 1000 * COIN, 5000 * COIN}) {
        BOOST_CHECK(IsStakeSize(n));
        BOOST_CHECK(!IsStakeSize(n - 1));
        BOOST_CHECK(!IsStakeSize(n + 1));
        BOOST_CHECK(!IsStakeSize(-n));
    }
    BOOST_CHECK(!IsStakeSize(2000 * COIN));
    BOOST_CHECK(!IsStakeSize(0));
}

BOOST_AUTO_TEST_CASE(poolstake_review_replacement_history)
{
    const auto p = GetPoolStakeParams(true);
    const arith_uint256 base = (arith_uint256(1) << 255) - 1;
    const int mark = LastMark(121, p);
    BOOST_REQUIRE_EQUAL(mark, 120);
    // The same height on two histories. Cross a word boundary on both.
    for (int delta : {51, 49, 51}) {
        const arith_uint256 end = base + delta;
        const CAmount week = MeasuredStake(mark, p.nWeek, end, base, 500, 0);
        const CAmount quarter = MeasuredStake(mark, p.nQuarter, end, base, 500, -1000);
        BOOST_CHECK_EQUAL(week, 3 * delta);
        BOOST_CHECK_EQUAL(quarter, delta);
        BOOST_CHECK_EQUAL(PublicPay(101, PoolStake(week, quarter), 121, 121, p), delta == 49 ? 2 : 0);
        BOOST_CHECK_EQUAL(MeasuredStake(mark, p.nWeek, base, end, 500, 0), 0);
        BOOST_CHECK_EQUAL(MeasuredStake(mark, p.nWeek, end, base, -1, 0), 0);
    }
    const arith_uint256 span = (arith_uint256(1) << 64) - 1;
    const auto hi = std::numeric_limits<int64_t>::max();
    const auto lo = std::numeric_limits<int64_t>::min();
    BOOST_CHECK_EQUAL(MeasuredStake(mark, p.nWeek, base + span - 1, base, hi, lo), 1499);
    BOOST_CHECK_EQUAL(MeasuredStake(mark, p.nWeek, base + span, base, hi, lo), 1500);

    // Replace the quarter with one of zero duration, then restore it.
    for (int first : {-1000, 500, -1000}) {
        const CAmount quarter = MeasuredStake(mark, p.nQuarter, base + 49, base, 500, first);
        const CAmount stake = PoolStake(147, quarter);
        BOOST_CHECK_EQUAL(PublicPay(MAX64, stake, 121, 121, p), first == 500 ? MAX64 : MAX64 / 50);
    }
}

BOOST_AUTO_TEST_SUITE_END()
