// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/filterchain.h"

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
