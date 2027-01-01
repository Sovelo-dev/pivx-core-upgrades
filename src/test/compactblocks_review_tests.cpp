// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "chainparams.h"
#include "pow.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "validation.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <set>
#include <thread>

#include <boost/test/unit_test.hpp>

namespace {
// What a client sees of one answer: the error, or the hashes and nullifiers in their order.
struct Answer {
    int code{0};
    std::string error;
    std::vector<std::string> hashes;
    std::vector<std::string> nullifiers;
    size_t outputs{0};
    int lastHeight{-1};
};

Answer Ask(int start, int count)
{
    JSONRPCRequest request;
    request.strMethod = "getcompactblocks";
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(start);
    request.params.push_back(count);
    request.fHelp = false;
    Answer answer;
    try {
        const UniValue list = tableRPC[request.strMethod]->actor(request);
        for (size_t i = 0; i < list.size(); ++i) {
            const UniValue& entry = list[i];
            answer.hashes.push_back(find_value(entry, "hash").get_str());
            answer.lastHeight = find_value(entry, "height").get_int();
            const UniValue& vtx = find_value(entry, "vtx");
            for (size_t j = 0; j < vtx.size(); ++j) {
                const UniValue& spends = find_value(vtx[j], "spends");
                for (size_t k = 0; k < spends.size(); ++k)
                    answer.nullifiers.push_back(spends[k].get_str());
                answer.outputs += find_value(vtx[j], "outputs").size();
            }
        }
    } catch (const UniValue& error) {
        answer.code = find_value(error, "code").get_int();
        answer.error = find_value(error, "message").get_str();
    }
    return answer;
}

// Blocks on the disk and in the active chain, without the checks of a new block.
struct FakeChainSetup : RegTestingSetup {
    CBlockIndex* const genesis = WITH_LOCK(cs_main, return chainActive[0]);
    std::vector<std::unique_ptr<uint256>> hashes;
    std::vector<std::unique_ptr<CBlockIndex>> indexes;
    FlatFilePos next{1, 0};
    uint64_t number{0};

    ~FakeChainSetup() { WITH_LOCK(cs_main, chainActive.SetTip(genesis)); }

    CBlockIndex* Add(CBlockIndex* prev, size_t spends, size_t outputs, size_t payments = 1)
    {
        CBlock block;
        block.hashPrevBlock = prev->GetBlockHash();
        block.nTime = prev->nTime + 60;
        block.nBits = UintToArith256(Params().GetConsensus().powLimit).GetCompact();
        block.hashMerkleRoot = ArithToUint256(arith_uint256(++number));
        CMutableTransaction plain;
        plain.vout.resize(1);
        block.vtx.push_back(MakeTransactionRef(plain));
        for (size_t i = 0; i < payments && (spends || outputs); ++i) {
            CMutableTransaction mtx;
            mtx.nVersion = CTransaction::SAPLING;
            mtx.sapData->vShieldedSpend.resize(spends);
            for (auto& spend : mtx.sapData->vShieldedSpend)
                spend.nullifier = ArithToUint256(arith_uint256(++number));
            mtx.sapData->vShieldedOutput.resize(outputs);
            block.vtx.push_back(MakeTransactionRef(mtx));
        }
        while (UintToArith256(block.GetHash()) > UintToArith256(Params().GetConsensus().powLimit)) ++block.nNonce;

        FlatFilePos pos = next;
        BOOST_REQUIRE(WriteBlockToDisk(block, pos));
        next.nPos = pos.nPos + GetSerializeSize(block, CLIENT_VERSION);

        hashes.push_back(std::make_unique<uint256>(block.GetHash()));
        indexes.push_back(std::make_unique<CBlockIndex>(block));
        CBlockIndex* index = indexes.back().get();
        index->phashBlock = hashes.back().get();
        index->pprev = prev;
        index->nHeight = prev->nHeight + 1;
        LOCK(cs_main);
        index->nFile = pos.nFile;
        index->nDataPos = pos.nPos;
        index->nStatus |= BLOCK_HAVE_DATA;
        return index;
    }

    static std::vector<std::string> Branch(const CBlockIndex* tip)
    {
        std::vector<std::string> list;
        for (; tip->pprev; tip = tip->pprev) list.push_back(tip->GetBlockHash().GetHex());
        std::reverse(list.begin(), list.end());
        return list;
    }

    // Ask again and again while another thread moves the tip between two branches.
    template <typename Check>
    static void AskWhileSwitching(CBlockIndex* one, CBlockIndex* two, int times, Check check)
    {
        WITH_LOCK(cs_main, chainActive.SetTip(one));
        std::atomic<bool> stop{false};
        std::thread other([&] {
            for (int i = 0; !stop; ++i) {
                WITH_LOCK(cs_main, chainActive.SetTip(i % 2 ? one : two));
                std::this_thread::sleep_for(std::chrono::milliseconds(1 + i * 7 % 23));
            }
        });
        std::vector<Answer> answers;
        for (int i = 0; i < times; ++i) answers.push_back(Ask(1, 1000));
        stop = true;
        other.join();
        for (const Answer& answer : answers) check(answer);
    }
};
}

BOOST_FIXTURE_TEST_SUITE(compactblocks_review_tests, FakeChainSetup)

// The block that reaches 20,000 is complete, and the next request goes on without a gap.
BOOST_AUTO_TEST_CASE(limit_keeps_whole_blocks)
{
    CBlockIndex* tip = genesis;
    for (const auto& size : std::vector<std::pair<size_t, size_t>>{
             {0, 0}, {10000, 0}, {9000, 996}, {0, 0}, {1, 0}, {2, 1}, {20001, 3}, {4, 0}})
        tip = Add(tip, size.first, size.second);
    WITH_LOCK(cs_main, chainActive.SetTip(tip));
    const auto all = Branch(tip);

    const Answer first = Ask(1, 1000);
    BOOST_CHECK_EQUAL(first.code, 0);
    BOOST_CHECK_EQUAL(first.lastHeight, 5);
    BOOST_CHECK_EQUAL(first.nullifiers.size() + first.outputs, 19997U);
    BOOST_CHECK_EQUAL(Ask(1, 4).lastHeight, 4);
    BOOST_CHECK_EQUAL(Ask(2, 1000).lastHeight, 5);
    BOOST_CHECK_EQUAL(Ask(3, 1000).lastHeight, 7);
    // One block alone is over the number.
    const Answer large = Ask(7, 1000);
    BOOST_CHECK_EQUAL(large.lastHeight, 7);
    BOOST_CHECK_EQUAL(large.nullifiers.size(), 20001U);

    std::vector<std::string> seen, nullifiers;
    size_t outputs = 0;
    for (int height = 1; height <= tip->nHeight;) {
        const Answer part = Ask(height, 1000);
        BOOST_REQUIRE_EQUAL(part.code, 0);
        BOOST_REQUIRE(part.lastHeight >= height);
        seen.insert(seen.end(), part.hashes.begin(), part.hashes.end());
        nullifiers.insert(nullifiers.end(), part.nullifiers.begin(), part.nullifiers.end());
        outputs += part.outputs;
        height = part.lastHeight + 1;
    }
    BOOST_CHECK(seen == all);
    BOOST_CHECK_EQUAL(nullifiers.size(), 39008U);
    BOOST_CHECK_EQUAL(std::set<std::string>(nullifiers.begin(), nullifiers.end()).size(), 39008U);
    BOOST_CHECK_EQUAL(outputs, 1000U);
}

// Each listed payment and its single spend count separately toward the limit.
BOOST_AUTO_TEST_CASE(limit_counts_each_payment)
{
    CBlockIndex* tip = genesis;
    for (int i = 0; i < 4; ++i) tip = Add(tip, 1, 0, 5000);
    WITH_LOCK(cs_main, chainActive.SetTip(tip));

    const Answer first = Ask(1, 1000);
    BOOST_REQUIRE_EQUAL(first.code, 0);
    BOOST_CHECK_EQUAL(first.lastHeight, 2);
    BOOST_CHECK_EQUAL(first.nullifiers.size(), 10000U);

    const Answer second = Ask(3, 1000);
    BOOST_REQUIRE_EQUAL(second.code, 0);
    BOOST_CHECK_EQUAL(second.lastHeight, 4);
    BOOST_CHECK_EQUAL(second.nullifiers.size(), 10000U);

    auto seen = first.hashes;
    seen.insert(seen.end(), second.hashes.begin(), second.hashes.end());
    BOOST_CHECK(seen == Branch(tip));
}

// A block that is missing, cut off or another one is an error and never a gap.
BOOST_AUTO_TEST_CASE(unreadable_block_is_an_error)
{
    CBlockIndex* tip = genesis;
    for (int i = 0; i < 5; ++i) tip = Add(tip, 1, 1);
    WITH_LOCK(cs_main, chainActive.SetTip(tip));
    CBlockIndex* bad = indexes[2].get();
    const unsigned int pos = bad->nDataPos;

    const auto check = [&](bool good) {
        for (const auto& range : std::vector<std::pair<int, int>>{{1, 1000}, {3, 1}, {1, 3}, {3, 3}}) {
            const Answer answer = Ask(range.first, range.second);
            BOOST_CHECK_EQUAL(answer.code, good ? 0 : RPC_INTERNAL_ERROR);
            BOOST_CHECK_EQUAL(answer.hashes.empty(), !good);
        }
        BOOST_CHECK_EQUAL(Ask(1, 2).hashes.size(), 2U);
        BOOST_CHECK_EQUAL(Ask(4, 1000).hashes.size(), 2U);
    };
    check(true);
    WITH_LOCK(cs_main, bad->nStatus &= ~BLOCK_HAVE_DATA);
    check(false);
    WITH_LOCK(cs_main, bad->nStatus |= BLOCK_HAVE_DATA; bad->nDataPos = indexes[3]->nDataPos);
    check(false);
    WITH_LOCK(cs_main, bad->nDataPos = pos + 1);
    check(false);
    WITH_LOCK(cs_main, bad->nDataPos = next.nPos + 1000);
    check(false);
    WITH_LOCK(cs_main, bad->nDataPos = pos);
    check(true);
}

// The chain changes while the blocks are read: one whole branch or the error, never a mixture.
BOOST_AUTO_TEST_CASE(switch_during_the_request)
{
    CBlockIndex* one = genesis;
    for (int i = 0; i < 100; ++i) one = Add(one, 10, 0);
    CBlockIndex* two = one;
    for (int i = 0; i < 300; ++i) one = Add(one, 10, 0);
    for (int i = 0; i < 299; ++i) two = Add(two, 10, 0);
    const auto first = Branch(one), second = Branch(two);

    int whole = 0, changed = 0;
    for (int round = 0; round < 20 && !(whole && changed); ++round) {
        AskWhileSwitching(one, two, 20, [&](const Answer& answer) {
            if (answer.code) {
                BOOST_CHECK_EQUAL(answer.code, RPC_MISC_ERROR);
                BOOST_CHECK_EQUAL(answer.error, "The chain changed, try again");
                ++changed;
            } else {
                BOOST_CHECK(answer.hashes == first || answer.hashes == second);
                ++whole;
            }
        });
    }
    BOOST_CHECK(whole > 0);
    BOOST_CHECK(changed > 0);
}

// A change above the last returned block does not disturb the answer.
BOOST_AUTO_TEST_CASE(switch_above_the_answer)
{
    CBlockIndex* base = Add(Add(genesis, 1, 0), 20000, 0);
    CBlockIndex* one = Add(base, 1, 0);
    CBlockIndex* two = Add(Add(base, 1, 0), 1, 0);
    AskWhileSwitching(one, two, 10, [&](const Answer& answer) {
        BOOST_CHECK_EQUAL(answer.code, 0);
        BOOST_CHECK(answer.hashes == Branch(base));
        BOOST_CHECK_EQUAL(answer.nullifiers.size(), 20001U);
    });
}

BOOST_AUTO_TEST_SUITE_END()
