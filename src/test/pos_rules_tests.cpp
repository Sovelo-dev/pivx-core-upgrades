// Distributed under the MIT software license. See COPYING.

#include "chainparams.h"
#include "data/pos_rules.json.h"
#include "kernel.h"
#include "pow.h"
#include "test/test_pivx.h"
#include "validation.h"

#include <boost/test/unit_test.hpp>
#include <univalue.h>

extern UniValue read_json(const std::string& jsondata);

struct PosRulesSetup : BasicTestingSetup
{
    static constexpr int start = 500;
    static constexpr unsigned int bits = 0x1b0347cd;
    CBlockIndex parent;
    CBlockIndex block;

    PosRulesSetup() : BasicTestingSetup(CBaseChainParams::REGTEST)
    {
        UpdateNetworkUpgradeParameters(Consensus::UPGRADE_EASIER_WINS, start);
        parent.nHeight = start - 1;
        parent.nTime = 10000;
        parent.nBits = block.nBits = bits;
        block.nHeight = start;
        block.pprev = &parent;
        block.nTime = parent.nTime + 900;
    }

    ~PosRulesSetup()
    {
        UpdateNetworkUpgradeParameters(Consensus::UPGRADE_EASIER_WINS, Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT);
        SelectParams(CBaseChainParams::MAIN);
    }
};

BOOST_FIXTURE_TEST_SUITE(pos_rules_tests, PosRulesSetup)

BOOST_AUTO_TEST_CASE(gap_steps)
{
    BOOST_CHECK_EQUAL(EaseSteps(INT64_MIN), 0);
    for (int k = 0; k < 10; ++k) {
        const int edge = 600 + 120 * k;
        BOOST_CHECK_EQUAL(EaseSteps(edge), k);
        BOOST_CHECK_EQUAL(EaseSteps(edge + 1), k + 1);
        BOOST_CHECK_EQUAL(EaseSteps(edge + 15), k + 1);
    }
    BOOST_CHECK_EQUAL(EaseSteps(2 * 86400), 10);
    BOOST_CHECK_EQUAL(EaseSteps(INT64_MAX), 10);
}

BOOST_AUTO_TEST_CASE(activation_and_work)
{
    const arith_uint256 normal = 85803199576301ULL;
    block.nHeight = start - 1;
    BOOST_CHECK(GetBlockProof(block) == normal);
    block.nHeight = start;
    BOOST_CHECK(GetBlockProof(block) == 10725399947037ULL);
    BOOST_CHECK(GetBlockProofNoEase(block) == normal);
    block.pprev = nullptr;
    BOOST_CHECK(GetBlockProof(block) == normal);

    UpdateNetworkUpgradeParameters(Consensus::UPGRADE_EASIER_WINS, 0);
    block.pprev = &parent;
    block.nHeight = Params().GetConsensus().vUpgrades[Consensus::UPGRADE_POS].nActivationHeight - 1;
    BOOST_CHECK(GetBlockProof(block) == normal);
    ++block.nHeight;
    BOOST_CHECK(GetBlockProof(block) == 10725399947037ULL);
}

BOOST_AUTO_TEST_CASE(kernel_activation)
{
    // The old weighted target is exactly 2^256, truncated to zero.
    CTxOut output;
    output.nValue = 400;
    CPivStake input(output, COutPoint(), &parent);
    parent.nHeight = start - 2;
    BOOST_CHECK(!CStakeKernel(&parent, &input, 0x20400000, block.nTime).CheckKernelHash());
    ++parent.nHeight;
    BOOST_CHECK(CStakeKernel(&parent, &input, 0x20400000, block.nTime).CheckKernelHash());
    BOOST_CHECK(CStakeKernel(&parent, &input, 0x20400000, parent.nTime + 60).CheckKernelHash());
}

BOOST_AUTO_TEST_CASE(kernel_uses_parent_time)
{
    CTxOut output;
    output.nValue = 100;
    CBlockIndex origin;
    origin.nTime = 1000;
    CPivStake input(output, COutPoint(), &origin);
    // Keep the ticket fixed. Choose one between the normal and doubled limits.
    const unsigned int target = 0x20400000;
    const auto normal = WinningLimit(target, start, 600);
    const auto doubled = WinningLimit(target, start, 601);
    for (int time = 11000; time < 11100; ++time) {
        parent.nTime = time - 600;
        CStakeKernel onTime(&parent, &input, target, time);
        const auto ticket = UintToArith256(onTime.GetHash());
        if (ticket < normal || ticket >= doubled) continue;
        BOOST_CHECK(!onTime.CheckKernelHash());
        --parent.nTime;
        CStakeKernel late(&parent, &input, target, time);
        BOOST_CHECK(late.GetHash() == onTime.GetHash());
        BOOST_CHECK(late.CheckKernelHash());
        return;
    }
    BOOST_FAIL("Missing ticket between the two limits");
}

BOOST_AUTO_TEST_CASE(strict_limit)
{
    const auto limit = WinningLimit(bits, start, 720);
    const arith_uint256 boundary = limit * 3;
    BOOST_CHECK(CStakeKernel::WinsWithLimit(boundary - 1, limit, 300));
    BOOST_CHECK(!CStakeKernel::WinsWithLimit(boundary, limit, 399));
    BOOST_CHECK(!CStakeKernel::WinsWithLimit(boundary + 1, limit, 300));
    BOOST_CHECK(CStakeKernel::WinsWithLimit(boundary + 1, WinningLimit(bits, start, 721), 300));
    BOOST_CHECK(!CStakeKernel::WinsWithLimit(0, limit, 99));
    for (unsigned int bad : {0U, 0x01000001U, 0x1b8347cdU, 0x23010000U}) {
        block.nBits = bad;
        const auto invalid = WinningLimit(bad, start, 900);
        BOOST_CHECK(invalid.IsNull());
        BOOST_CHECK(!CStakeKernel::WinsWithLimit(0, invalid, 300));
        BOOST_CHECK(GetBlockProof(block).IsNull());
        BOOST_CHECK(GetBlockProofNoEase(block).IsNull());
    }
}

BOOST_AUTO_TEST_CASE(regtest_limit_and_header)
{
    parent.nBits = block.nBits = 0x207fffff;
    block.nTime = parent.nTime + 700;
    BOOST_CHECK(GetBlockProofNoEase(block) == 2);
    BOOST_CHECK(GetBlockProof(block) == 1);
    BOOST_CHECK(WinningLimit(block.nBits, start, 700) == (WinningLimit(block.nBits, start, 0) << 1));
    BOOST_CHECK(WinningLimit(block.nBits, start, 735) == ~ARITH_UINT256_ZERO);
    CBlock candidate;
    candidate.nTime = block.nTime;
    candidate.nBits = parent.nBits;
    BOOST_CHECK(CheckWork(candidate, &parent));
    candidate.nBits = WinningLimit(block.nBits, start, 700).GetCompact();
    BOOST_CHECK(!CheckWork(candidate, &parent));
}

BOOST_AUTO_TEST_CASE(fork_warnings)
{
    const arith_uint256 unit = 85803199576301ULL;
    for (int gap : {900, 1695}) {
        block.nTime = parent.nTime + gap;
        const arith_uint256 lowWork = unit * 100 + GetBlockProof(block);
        BOOST_CHECK(!IsMuchMoreWork(lowWork + unit, lowWork, block, 6));
        BOOST_CHECK(!IsMuchMoreWork(lowWork + unit * 6, lowWork, block, 6));
        BOOST_CHECK(IsMuchMoreWork(lowWork + unit * 7, lowWork, block, 6));
        BOOST_CHECK(!IsMuchMoreWork(lowWork + unit * 7, lowWork, block, 7));
        BOOST_CHECK(IsMuchMoreWork(lowWork + unit * 8, lowWork, block, 7));
    }
}

BOOST_AUTO_TEST_CASE(python_tickets)
{
    const auto rows = read_json(std::string(json_tests::pos_rules, json_tests::pos_rules + sizeof(json_tests::pos_rules)));
    BOOST_REQUIRE_EQUAL(rows.size(), 1000U);
    for (unsigned int i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        block.nBits = row[0].get_int();
        const int gap = row[1].get_int();
        block.nTime = parent.nTime + gap;
        const auto limit = WinningLimit(block.nBits, start, gap);
        BOOST_REQUIRE_EQUAL(row[3].get_str().size(), 64U);
        const arith_uint256 ticket(row[3].get_str());
        BOOST_CHECK_MESSAGE(CStakeKernel::WinsWithLimit(ticket, limit, row[2].get_int64()) == row[4].get_bool(), i);
        BOOST_CHECK_MESSAGE(GetBlockProof(block) == arith_uint256(std::stoull(row[5].get_str())), i);
    }
}

// The cases from here on come from the review.

// The work of a block as it was counted before the rule.
static arith_uint256 OldProof(unsigned int nBits)
{
    arith_uint256 target;
    bool negative;
    bool overflow;
    target.SetCompact(nBits, &negative, &overflow);
    if (negative || overflow || target.IsNull()) return ARITH_UINT256_ZERO;
    return (~target / (target + 1)) + 1;
}

// The winning test as it was before the rule, with the product cut to 256 bits.
static bool OldWins(const uint256& hash, unsigned int nBits, CAmount value)
{
    arith_uint256 target;
    target.SetCompact(nBits);
    target *= (arith_uint256(value) / 100);
    return UintToArith256(hash) < target;
}

static unsigned int RandomBits()
{
    // Every second value is any number at all: negative, zero, overflowing.
    if (InsecureRandBool()) return InsecureRand32();
    return ((0x19 + InsecureRandRange(8)) << 24) | (0x8000 + InsecureRandRange(0x7f8000));
}

BOOST_FIXTURE_TEST_CASE(main_network_is_judged_as_before, BasicTestingSetup)
{
    BOOST_REQUIRE(!Params().IsRegTestNet());
    CBlockIndex parent;
    CBlockIndex block;
    block.pprev = &parent;
    for (int i = 0; i < 100000; ++i) {
        parent.nHeight = InsecureRandRange(6000000);
        block.nHeight = parent.nHeight + 1;
        parent.nTime = 1500000000 + InsecureRandRange(300000000);
        block.nTime = parent.nTime + InsecureRandRange(200000) - 1000;
        block.nBits = RandomBits();
        const arith_uint256 old = OldProof(block.nBits);
        BOOST_REQUIRE(GetBlockProof(block) == old);
        BOOST_REQUIRE(GetBlockProofNoEase(block) == old);
        const arith_uint256 lowWork = UintToArith256(InsecureRand256()) >> 100;
        const arith_uint256 highWork = lowWork + old * InsecureRandRange(12) + InsecureRandRange(2);
        BOOST_REQUIRE_EQUAL(IsMuchMoreWork(highWork, lowWork, block, 6), highWork > lowWork + (old * 6));
        // The second warning subtracted before. Both forms are equal while the sums fit in 256 bits,
        // and the work of a whole chain always does.
        if (old.bits() > 250) continue;
        BOOST_REQUIRE_EQUAL(IsMuchMoreWork(highWork, lowWork, block, 7), highWork - lowWork > (old * 7));
    }

    int wins = 0;
    const int rounds = 50000;
    for (int i = 0; i < rounds; ++i) {
        parent.nHeight = 1967000 + InsecureRandRange(4000000);
        parent.nTime = 1500000000 + InsecureRandRange(300000000);
        const int time = parent.nTime + InsecureRandRange(4000);
        CTxOut output;
        output.nValue = 1 + InsecureRandRange(100000 * COIN);
        CPivStake input(output, COutPoint(InsecureRand256(), 1), &parent);
        const unsigned int target = RandomBits();
        CStakeKernel kernel(&parent, &input, target, time);
        const bool expected = OldWins(kernel.GetHash(), target, output.nValue);
        BOOST_REQUIRE_EQUAL(kernel.CheckKernelHash(), expected);
        wins += expected;
    }
    // Both answers were seen often.
    BOOST_CHECK(wins > rounds / 100);
    BOOST_CHECK(wins < rounds - rounds / 100);
}

// A ticket that needs k + 1 doublings loses at the last second of k doublings
// and wins one second later. The times lie above 2^31 as well.
BOOST_AUTO_TEST_CASE(one_step_too_few_is_refused)
{
    CBlockIndex origin;
    origin.nTime = 1000;
    CTxOut output;
    output.nValue = 199; // weight 1
    CPivStake input(output, COutPoint(), &origin);
    const arith_uint256 lower = arith_uint256(1) << 254;
    const arith_uint256 upper = arith_uint256(1) << 255;
    for (const uint32_t base : {1800000000U, 3000000000U}) {
        for (int k = 0; k < 10; ++k) {
            const unsigned int target = arith_uint256(arith_uint256(1) << (254 - k)).GetCompact();
            const uint32_t edge = 600 + 120 * k;
            int found = 0;
            for (uint32_t time = base; time < base + 200; ++time) {
                parent.nTime = time - edge;
                const CStakeKernel early(&parent, &input, target, time);
                const arith_uint256 ticket = UintToArith256(early.GetHash());
                if (ticket < lower || ticket >= upper) continue;
                ++found;
                BOOST_CHECK(!early.CheckKernelHash());
                parent.nTime = time - edge - 1;
                BOOST_CHECK(CStakeKernel(&parent, &input, target, time).CheckKernelHash());
                // A block older than its parent gets no help.
                parent.nTime = time + 5000;
                BOOST_CHECK(!CStakeKernel(&parent, &input, target, time).CheckKernelHash());
            }
            BOOST_CHECK(found > 0);
        }
    }
}

BOOST_AUTO_TEST_CASE(bad_bits_never_win)
{
    parent.nTime = 1800000000;
    CTxOut output;
    output.nValue = 20000000 * COIN;
    CPivStake input(output, COutPoint(), &parent);
    for (const unsigned int bad : {0U, 0x00ffffffU, 0x01000001U, 0x1b8347cdU, 0x20ffffffU, 0x23010000U, 0xff7fffffU, 0xffffffffU}) {
        for (const int gap : {60, 601, 1695, 200000}) {
            BOOST_CHECK(!CStakeKernel(&parent, &input, bad, parent.nTime + gap).CheckKernelHash());
        }
    }
}

// The rule with the numbers of the main network, where the difficulty moves.
struct EasierWinsMainSetup : BasicTestingSetup
{
    static constexpr int start = 5000000;
    CBlockIndex grandparent;
    CBlockIndex parent;

    EasierWinsMainSetup() : BasicTestingSetup(CBaseChainParams::MAIN)
    {
        SetStart(start);
        grandparent.nHeight = start;
        grandparent.nTime = 1800000000;
        parent.nHeight = start + 1;
        parent.pprev = &grandparent;
    }

    ~EasierWinsMainSetup()
    {
        SetStart(Consensus::NetworkUpgrade::NO_ACTIVATION_HEIGHT);
    }

    // The program itself allows this on the local test network only. The test
    // changes the height in its own copy of the main network's numbers.
    static void SetStart(int height)
    {
        auto& consensus = const_cast<Consensus::Params&>(Params().GetConsensus());
        consensus.vUpgrades[Consensus::UPGRADE_EASIER_WINS].nActivationHeight = height;
    }

    // May a block that comes nGap seconds after the parent state these bits?
    bool MayState(unsigned int parentBits, int parentGap, int nGap, unsigned int bits)
    {
        parent.nBits = parentBits;
        parent.nTime = grandparent.nTime + parentGap;
        CBlock block;
        block.nTime = parent.nTime + nGap;
        block.nBits = bits;
        return CheckWork(block, &parent);
    }
};

BOOST_FIXTURE_TEST_CASE(difficulty_stays_normal, EasierWinsMainSetup)
{
    BOOST_REQUIRE(EasierWinsActive(start));
    BOOST_REQUIRE(!EasierWinsActive(start - 1));

    // A late block states the normal limit, not the eased one.
    BOOST_CHECK(MayState(0x1b0347cd, 60, 1695, 0x1b0347cd));
    BOOST_CHECK(!MayState(0x1b0347cd, 60, 1695, 0x1c0d1f34));
    // After a late block the limit rises as after 600 seconds, and no more.
    for (const int gap : {600, 1695, 200000}) {
        BOOST_CHECK(MayState(0x1b0347cd, gap, 60, 0x1b052f6d));
        BOOST_CHECK(!MayState(0x1b0347cd, gap, 60, 0x1b090c39));
    }
    // The easiest limit there is stays.
    BOOST_CHECK(MayState(0x1e0fffff, 600, 60, 0x1e0fffff));
    BOOST_CHECK(!MayState(0x1e0fffff, 600, 60, 0x1e194a51));
}

BOOST_FIXTURE_TEST_CASE(waiting_gives_no_weight, EasierWinsMainSetup)
{
    CBlockIndex block;
    block.pprev = &parent;
    block.nHeight = start + 2;
    parent.nTime = 1800000000;

    block.nTime = parent.nTime + 60;
    block.nBits = 0x1d010000;
    BOOST_CHECK(GetBlockProof(block) == 4294967295ULL);
    block.nBits = 0x1e0fffff;
    BOOST_CHECK(GetBlockProof(block) == 1048577);

    // With k doublings a win comes 2^k times as often. The work must fall as much.
    for (int i = 0; i < 20000; ++i) {
        block.nBits = ((0x19 + InsecureRandRange(5)) << 24) | (0x8000 + InsecureRandRange(0x7f8000));
        block.nTime = parent.nTime + 60;
        const arith_uint256 normal = GetBlockProof(block);
        const int k = InsecureRandRange(11);
        if (k > 0) block.nTime = parent.nTime + 600 + 120 * (k - 1) + 1 + InsecureRandRange(120);
        const arith_uint256 eased = GetBlockProof(block);
        BOOST_REQUIRE(eased >= (normal >> k));
        BOOST_REQUIRE((eased << k) <= normal + 1);
        BOOST_REQUIRE(!eased.IsNull());
    }
}

// 100,000 PIV at today's difficulty with ten doublings: the weighted limit is
// larger than 2^256. The coin must win with every ticket. The old way of
// multiplying cuts the product and refuses most of them.
BOOST_FIXTURE_TEST_CASE(large_coin_after_a_long_wait, EasierWinsMainSetup)
{
    CTxOut output;
    output.nValue = 100000 * COIN;
    parent.nTime = 1800000000;
    int refusedBefore = 0;
    for (int i = 0; i < 1000; ++i) {
        CPivStake input(output, COutPoint(InsecureRand256(), 0), &grandparent);
        const CStakeKernel late(&parent, &input, 0x1b0347cd, parent.nTime + 1695);
        BOOST_REQUIRE(late.CheckKernelHash());
        const arith_uint256 cut = WinningLimit(0x1b0347cd, start, 1695) * arith_uint256(output.nValue / 100);
        if (UintToArith256(late.GetHash()) >= cut) ++refusedBefore;
    }
    BOOST_CHECK(refusedBefore > 0);

    // In time the same coin wins about once in 850 tries.
    int inTime = 0;
    for (int i = 0; i < 1000; ++i) {
        CPivStake input(output, COutPoint(InsecureRand256(), 0), &grandparent);
        inTime += CStakeKernel(&parent, &input, 0x1b0347cd, parent.nTime + 600).CheckKernelHash();
    }
    BOOST_CHECK(inTime < 50);
}

BOOST_AUTO_TEST_SUITE_END()
