// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "arith_uint256.h"
#include "chainparams.h"
#include "coins.h"
#include "consensus/merkle.h"
#include "hash.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "streams.h"
#include "undo.h"
#include "validation.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <thread>

#include <boost/test/unit_test.hpp>

namespace {
UniValue Ask(int height, int count = 1000, const char* method = "getblockfilters")
{
    JSONRPCRequest request;
    request.strMethod = method;
    request.fHelp = false;
    request.params = UniValue(UniValue::VARR);
    request.params.push_back(height);
    request.params.push_back(count);
    try {
        return tableRPC[request.strMethod]->actor(request);
    } catch (const UniValue& error) {
        return error;
    }
}

// As in compactblocks_review_tests, install disk records without connecting blocks.
struct FilterChain : RegTestingSetup {
    CBlockIndex* genesis = WITH_LOCK(cs_main, return chainActive[0]);
    std::deque<uint256> hashes;
    std::deque<CBlockIndex> indexes;
    FlatFilePos data{1, 0}, rev{1, 8};

    ~FilterChain() { WITH_LOCK(cs_main, chainActive.SetTip(genesis)); }

    CBlockIndex* Add(CBlockIndex* prev, size_t bytes = 0, size_t coins = 1, bool damaged = false)
    {
        CBlockUndo undo;
        if (coins) {
            undo.vtxundo.resize(1);
            CScript script(OP_TRUE);
            if (coins > 1) script.resize(10000);
            undo.vtxundo.front().vprevout.resize(coins, Coin(CTxOut(1, script), 1, false, false));
        }

        CBlock block;
        block.hashPrevBlock = prev->GetBlockHash();
        block.nTime = prev->nTime + 60;
        block.nBits = UintToArith256(Params().GetConsensus().powLimit).GetCompact();
        CMutableTransaction reward, payment;
        reward.vout.emplace_back(1, CScript() << int64_t(indexes.size() + 1));
        payment.vin.resize(coins ? coins : 1);
        payment.vout.emplace_back(1, CScript(OP_RETURN));
        auto& padding = payment.vout.front().scriptPubKey;
        if (bytes) padding.resize(70000);
        block.vtx = {MakeTransactionRef(reward), MakeTransactionRef(payment)};
        const size_t undoSize = GetSerializeSize(undo, CLIENT_VERSION);
        if (bytes) {
            // Keep the same CompactSize width while padding this ignored output.
            padding.resize(padding.size() + bytes - GetSerializeSize(block, CLIENT_VERSION) - undoSize);
            block.vtx.back() = MakeTransactionRef(payment);
            BOOST_REQUIRE_EQUAL(GetSerializeSize(block, CLIENT_VERSION) + undoSize, bytes);
        }
        block.hashMerkleRoot = BlockMerkleRoot(block);
        if (damaged) {
            payment.vout.front().nValue++;
            block.vtx.back() = MakeTransactionRef(payment);
        }
        while (UintToArith256(block.GetHash()) > UintToArith256(Params().GetConsensus().powLimit)) ++block.nNonce;

        FlatFilePos pos = data;
        BOOST_REQUIRE(WriteBlockToDisk(block, pos));
        data.nPos = pos.nPos + GetSerializeSize(block, CLIENT_VERSION);
        CAutoFile file(OpenUndoFile(rev), SER_DISK, CLIENT_VERSION);
        BOOST_REQUIRE(!file.IsNull());
        CHashWriter writer(SER_GETHASH, PROTOCOL_VERSION);
        writer << block.hashPrevBlock << undo;
        file << undo << writer.GetHash();

        hashes.push_back(block.GetHash());
        indexes.emplace_back(block);
        auto& index = indexes.back();
        index.phashBlock = &hashes.back();
        index.pprev = prev;
        index.nHeight = prev->nHeight + 1;
        LOCK(cs_main);
        index.nFile = pos.nFile;
        index.nDataPos = pos.nPos;
        index.nUndoPos = rev.nPos;
        index.nStatus |= BLOCK_HAVE_DATA | BLOCK_HAVE_UNDO;
        rev.nPos += undoSize + 32;
        return &index;
    }
};
}

BOOST_FIXTURE_TEST_SUITE(blockfilter_rpc_tests, FilterChain)

BOOST_AUTO_TEST_CASE(limit_includes_undo_and_keeps_the_last_block)
{
    for (size_t total : {9999999U, 10000000U}) {
        auto* tip = genesis;
        for (int i = 0; i < 4; ++i) tip = Add(tip, 2000000);
        tip = Add(tip, total - 8000000);
        tip = Add(tip);
        WITH_LOCK(cs_main, chainActive.SetTip(tip));
        const auto filters = Ask(1)["filters"];
        BOOST_REQUIRE_EQUAL(filters.size(), total < 10000000 ? 6U : 5U);
        const auto header = Ask(1, 1000, "getblockfilterheader");
        const auto& last = filters[filters.size() - 1];
        BOOST_CHECK_EQUAL(header["height"].get_int(), last["height"].get_int());
        BOOST_CHECK_EQUAL(header["hash"].get_str(), last["hash"].get_str());
        BOOST_CHECK_EQUAL(Ask(6)["filters"].size(), 1U);
    }
    auto* large = Add(genesis, 0, 1001);
    auto* tip = Add(large);
    WITH_LOCK(cs_main, chainActive.SetTip(tip));
    BOOST_CHECK_EQUAL(Ask(1)["filters"].size(), 1U);
    BOOST_CHECK_EQUAL(Ask(2)["filters"].size(), 1U);
}

BOOST_AUTO_TEST_CASE(unreadable_or_inconsistent_records)
{
    auto* first = Add(genesis);
    auto* middle = Add(first);
    auto* last = Add(middle);
    WITH_LOCK(cs_main, chainActive.SetTip(last));
    auto check = [](const std::string& kind) {
        for (int start : {1, 2}) {
            for (int end : {2, 3}) {
                const auto answer = Ask(start, end - start + 1);
                BOOST_CHECK_EQUAL(answer["code"].get_int(), RPC_INTERNAL_ERROR);
                BOOST_CHECK_EQUAL(answer["message"].get_str(), "Can't read " + kind + " from disk");
                BOOST_CHECK(answer["filters"].isNull());
            }
        }
        BOOST_CHECK_EQUAL(Ask(1, 1)["filters"].size(), 1U);
        BOOST_CHECK_EQUAL(Ask(3)["filters"].size(), 1U);
    };
    BOOST_REQUIRE_EQUAL(Ask(1)["filters"].size(), 3U);
    WITH_LOCK(cs_main, middle->nStatus &= ~BLOCK_HAVE_UNDO);
    check("undo data");
    WITH_LOCK(cs_main, middle->nStatus |= BLOCK_HAVE_UNDO; ++middle->nUndoPos);
    check("undo data");
    WITH_LOCK(cs_main, middle->nUndoPos = last->nUndoPos);
    check("undo data");
    WITH_LOCK(cs_main, middle->nDataPos = last->nDataPos);
    check("block");
    WITH_LOCK(cs_main, middle->nStatus &= ~BLOCK_HAVE_DATA);
    check("block");
    for (bool damaged : {false, true}) {
        last = Add(Add(first, 0, damaged ? 1 : 0, damaged));
        WITH_LOCK(cs_main, chainActive.SetTip(last));
        check(damaged ? "block" : "undo data");
    }
}

BOOST_AUTO_TEST_CASE(switch_during_read)
{
    auto* one = genesis;
    auto* two = genesis;
    for (int i = 0; i < 150; ++i) {
        one = Add(one);
        two = Add(two);
    }
    WITH_LOCK(cs_main, chainActive.SetTip(one));
    const auto a = Ask(1);
    WITH_LOCK(cs_main, chainActive.SetTip(two));
    const auto b = Ask(1);
    BOOST_REQUIRE_EQUAL(a["filters"].size(), 150U);
    BOOST_REQUIRE_EQUAL(b["filters"].size(), 150U);
    BOOST_REQUIRE(a.write() != b.write());

    bool changed = false, whole = false;
    // Go on until both answers were seen. The tip rests longer from round to round, so a slow computer gets there too.
    const auto limit = std::chrono::steady_clock::now() + std::chrono::minutes(3);
    for (int round = 1; !(whole && changed) && std::chrono::steady_clock::now() < limit; ++round) {
        std::atomic<bool> stop{false};
        std::thread mover([&] {
            for (int i = 0; !stop; ++i) {
                WITH_LOCK(cs_main, chainActive.SetTip(i % 2 ? one : two));
                std::this_thread::sleep_for(std::chrono::milliseconds((1 + 7 * i % 19) * (1 + round % 20)));
            }
        });
        std::vector<UniValue> answers;
        for (int i = 0; i < 16; ++i) answers.push_back(Ask(1));
        stop = true;
        mover.join();
        for (const auto& answer : answers) {
            if (answer["code"].isNull()) {
                BOOST_CHECK(answer.write() == a.write() || answer.write() == b.write());
                whole = true;
            } else {
                BOOST_CHECK_EQUAL(answer["code"].get_int(), RPC_MISC_ERROR);
                BOOST_CHECK_EQUAL(answer["message"].get_str(), "The chain changed, try again");
                changed = true;
            }
        }
    }
    BOOST_CHECK(whole);
    BOOST_CHECK(changed);
}

BOOST_AUTO_TEST_SUITE_END()
