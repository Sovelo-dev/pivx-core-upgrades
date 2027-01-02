// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "test/test_pivx.h"

#include "chainparams.h"
#include "consensus/validation.h"
#include "evo/deterministicmns.h"
#include "validation.h"
#include "validationinterface.h"

#include <boost/test/unit_test.hpp>
#include <set>

namespace {
void CheckSideBlocks()
{
    LOCK(cs_main);
    size_t count = 0;
    for (const auto& entry : mapBlockIndex) {
        const auto* block = entry.second;
        std::set<CBlockIndex*> expected;
        if (block->pprev) {
            if (!chainActive.Contains(block)) ++count;
            for (const auto& other : mapBlockIndex) {
                if (other.second != block && other.second->pprev == block->pprev) {
                    expected.insert(other.second);
                }
            }
        }
        const auto actual = GetCompetingBlocks(block);
        BOOST_REQUIRE_EQUAL(actual.size(), expected.size());
        for (auto* sibling : actual) {
            BOOST_REQUIRE_EQUAL(expected.erase(sibling), 1U);
            if (chainActive.Contains(sibling)) BOOST_CHECK(sibling == actual.front());
        }
    }
    BOOST_REQUIRE_EQUAL(mapPrevBlockIndex.size(), count);
}

void ChangeValidity(CBlockIndex* block, bool reconsider)
{
    CValidationState state;
    {
        LOCK(cs_main);
        if (reconsider) {
            BOOST_REQUIRE(ReconsiderBlock(state, block));
        } else {
            BOOST_REQUIRE(InvalidateBlock(state, Params(), block));
        }
    }
    CheckSideBlocks();
    BOOST_REQUIRE(ActivateBestChain(state));
    CheckSideBlocks();
}

template <typename T>
struct CountingAllocator {
    using value_type = T;
    size_t* bytes;

    explicit CountingAllocator(size_t& count) : bytes(&count) {}
    template <typename U>
    CountingAllocator(const CountingAllocator<U>& other) : bytes(other.bytes) {}

    T* allocate(size_t n)
    {
        T* ptr = std::allocator<T>{}.allocate(n);
        *bytes += n * sizeof(T);
        return ptr;
    }

    void deallocate(T* ptr, size_t n)
    {
        *bytes -= n * sizeof(T);
        std::allocator<T>{}.deallocate(ptr, n);
    }

    template <typename U>
    bool operator==(const CountingAllocator<U>& other) const { return bytes == other.bytes; }
    template <typename U>
    bool operator!=(const CountingAllocator<U>& other) const { return !(*this == other); }
};
} // namespace

BOOST_AUTO_TEST_SUITE(sideblocks_tests)

BOOST_FIXTURE_TEST_CASE(competing_blocks_across_forks_and_reload, TestChain100Setup)
{
    CheckSideBlocks();
    BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return chainActive.Height()), 100);
    BOOST_REQUIRE(WITH_LOCK(cs_main, return mapPrevBlockIndex.empty()));

    int scriptId = 0;
    auto mine = [&](CBlockIndex* parent = nullptr) {
        CScript script = CScript() << ++scriptId << OP_DROP << OP_TRUE;
        return CreateBlock({}, script, true, false, true, parent);
    };
    auto process = [](const CBlock& block) {
        BOOST_REQUIRE(ProcessNewBlock(std::make_shared<const CBlock>(block), nullptr));
        CheckSideBlocks();
        return WITH_LOCK(cs_main, return mapBlockIndex.at(block.GetHash()));
    };
    auto tip = [] { return WITH_LOCK(cs_main, return chainActive.Tip()); };

    const auto a = mine();
    const auto b = mine();
    const auto c = mine();
    auto* first = process(a);
    auto* second = process(b);
    auto* third = process(c);
    {
        LOCK(cs_main);
        BOOST_REQUIRE_EQUAL(mapPrevBlockIndex.size(), 2U);
        for (auto* child : {first, second, third}) {
            BOOST_REQUIRE_EQUAL(GetCompetingBlocks(child).size(), 2U);
        }
    }

    auto* original = tip();
    ChangeValidity(original, false);
    BOOST_REQUIRE(tip() != original);
    BOOST_REQUIRE(tip()->pprev == original->pprev);
    ChangeValidity(original, true);
    auto* fork = tip() == first ? second : first;
    auto* child = process(mine(fork));
    BOOST_REQUIRE(tip() == child);
    auto* grandchild = process(mine(child));
    BOOST_REQUIRE(tip() == grandchild);
    BOOST_REQUIRE(grandchild->pprev->pprev == fork);

    for (int i = 0; i < 100; ++i) {
        const auto action = InsecureRandRange(4);
        if (action == 2 && tip()->nHeight > 10) {
            ChangeValidity(tip()->GetAncestor(tip()->nHeight - InsecureRandRange(10)), false);
        } else if (action == 3) {
            std::vector<CBlockIndex*> refused;
            {
                LOCK(cs_main);
                for (const auto& entry : mapBlockIndex) {
                    // Pick the first block of a refused branch.
                    auto* block = entry.second;
                    if (!(block->nStatus & BLOCK_FAILED_VALID)) continue;
                    auto* ancestor = block->pprev;
                    while (ancestor && !(ancestor->nStatus & BLOCK_FAILED_VALID)) {
                        ancestor = ancestor->pprev;
                    }
                    if (!ancestor) refused.push_back(block);
                }
            }
            if (refused.empty()) {
                process(mine());
            } else {
                ChangeValidity(refused[InsecureRandRange(refused.size())], true);
            }
        } else if (action == 1) {
            const auto left = mine();
            const auto right = mine();
            process(left);
            process(right);
        } else {
            process(mine());
        }
    }

    const auto best = tip()->GetBlockHash();
    const auto known = WITH_LOCK(cs_main, return mapBlockIndex.size());
    FlushStateToDisk();
    SyncWithValidationInterfaceQueue();
    {
        LOCK(cs_main);
        deterministicMNManager->SetTipIndex(nullptr);
        UnloadBlockIndex();
        std::string error;
        BOOST_REQUIRE_MESSAGE(LoadBlockIndex(error), error);
        BOOST_REQUIRE(LoadChainTip(Params()));
        deterministicMNManager->SetTipIndex(chainActive.Tip());
        BOOST_REQUIRE(chainActive.Tip()->GetBlockHash() == best);
        BOOST_REQUIRE_EQUAL(mapBlockIndex.size(), known);
    }
    CheckSideBlocks();
}

BOOST_AUTO_TEST_CASE(parent_index_bytes_per_entry)
{
    using Alloc = CountingAllocator<PrevBlockMap::value_type>;
    using Map = std::unordered_multimap<PrevBlockMap::key_type, PrevBlockMap::mapped_type,
                                        PrevBlockMap::hasher, PrevBlockMap::key_equal, Alloc>;
    size_t bytes = 0;
    Map entries{Alloc(bytes)};
    for (int i = 0; i < 1000000; ++i) entries.emplace(InsecureRand256(), nullptr);
    BOOST_TEST_MESSAGE("Parent index bytes per entry = " << double(bytes) / entries.size());
}

BOOST_AUTO_TEST_SUITE_END()
