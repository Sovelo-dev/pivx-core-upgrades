// Copyright (c) 2018 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include <atomic>
#include <boost/test/unit_test.hpp>

#include "blockassembler.h"
#include "chainparams.h"
#include "consensus/merkle.h"
#include "consensus/validation.h"
#include "pow.h"
#include "random.h"
#include "test/test_pivx.h"
#include "validation.h"
#include "validationinterface.h"

BOOST_FIXTURE_TEST_SUITE(validation_block_tests, RegTestingSetup)

struct TestSubscriber : public CValidationInterface {
    uint256 m_expected_tip;

    explicit TestSubscriber(uint256 tip) : m_expected_tip(std::move(tip)) {}

    void UpdatedBlockTip(const CBlockIndex* pindexNew, const CBlockIndex* pindexFork, bool fInitialDownload)
    {
        BOOST_CHECK_EQUAL(m_expected_tip, pindexNew->GetBlockHash());
    }

    void BlockConnected(const std::shared_ptr<const CBlock>& block, const CBlockIndex* pindex)
    {
        BOOST_CHECK_EQUAL(m_expected_tip, block->hashPrevBlock);
        BOOST_CHECK_EQUAL(m_expected_tip, pindex->pprev->GetBlockHash());

        m_expected_tip = block->GetHash();
    }

    void BlockDisconnected(const std::shared_ptr<const CBlock> &block, const uint256& blockHash, int nBlockHeight, int64_t blockTime)
    {
        BOOST_CHECK_EQUAL(m_expected_tip, block->GetHash());

        m_expected_tip = block->hashPrevBlock;
    }
};

std::shared_ptr<CBlock> Block(const uint256& prev_hash, int height)
{
    static int i = 0;
    static uint64_t time = Params().GenesisBlock().nTime;

    CScript pubKey;
    pubKey << i++ << OP_TRUE;

    auto ptemplate = BlockAssembler(Params(), false).CreateNewBlock(pubKey);
    auto pblock = std::make_shared<CBlock>(ptemplate->block);
    pblock->hashPrevBlock = prev_hash;
    pblock->nTime = ++time;

    CMutableTransaction txCoinbase(*pblock->vtx[0]);
    // The assembler builds on the active tip, but this entire tree is generated
    // before submission. Use the synthetic parent's height on each fork.
    txCoinbase.vin[0].scriptSig = CScript() << height << OP_0;
    txCoinbase.vout.resize(1);
    pblock->vtx[0] = MakeTransactionRef(std::move(txCoinbase));

    return pblock;
}

// construct a valid block
const std::shared_ptr<const CBlock> GoodBlock(const uint256& prev_hash, int height)
{
    return FinalizeBlock(Block(prev_hash, height));
}

// construct an invalid block (but with a valid header)
const std::shared_ptr<const CBlock> BadBlock(const uint256& prev_hash, int height)
{
    auto pblock = Block(prev_hash, height);

    CMutableTransaction coinbase_spend;
    coinbase_spend.vin.emplace_back(CTxIn(COutPoint(pblock->vtx[0]->GetHash(), 0), CScript(), 0));
    coinbase_spend.vout.emplace_back(pblock->vtx[0]->vout[0]);

    CTransactionRef tx = MakeTransactionRef(coinbase_spend);
    pblock->vtx.emplace_back(tx);

    auto ret = FinalizeBlock(pblock);
    return ret;
}

void BuildChain(const uint256& root, int height, int max_height, const unsigned int invalid_rate, const unsigned int branch_rate, const unsigned int max_size, std::vector<std::shared_ptr<const CBlock>>& blocks)
{
    if (height > max_height || blocks.size() >= max_size) return;

    bool gen_invalid = GetRand(100) < invalid_rate;
    bool gen_fork = GetRand(100) < branch_rate;

    const std::shared_ptr<const CBlock> pblock = gen_invalid ? BadBlock(root, height) : GoodBlock(root, height);
    blocks.emplace_back(pblock);
    if (!gen_invalid) {
        BuildChain(pblock->GetHash(), height + 1, max_height, invalid_rate, branch_rate, max_size, blocks);
    }

    if (gen_fork) {
        blocks.emplace_back(GoodBlock(root, height));
        BuildChain(blocks.back()->GetHash(), height + 1, max_height, invalid_rate, branch_rate, max_size, blocks);
    }
}

BOOST_AUTO_TEST_CASE(processnewblock_signals_ordering)
{
    // build a large-ish chain that's likely to have some forks
    std::vector<std::shared_ptr<const CBlock>> blocks;
    while (blocks.size() < 50) {
        blocks.clear();
        BuildChain(Params().GenesisBlock().GetHash(), 1, 100, 15, 10, 500, blocks);
    }

    // Connect the genesis block and drain any outstanding events
    BOOST_CHECK_MESSAGE(ProcessNewBlock(std::make_shared<CBlock>(Params().GenesisBlock()), nullptr), "Error: genesis not connected");
    SyncWithValidationInterfaceQueue();

    // subscribe to events (this subscriber will validate event ordering)
    const CBlockIndex* initial_tip = WITH_LOCK(cs_main, return chainActive.Tip());
    TestSubscriber sub(initial_tip->GetBlockHash());
    RegisterValidationInterface(&sub);

    // create a bunch of threads that repeatedly process a block generated above at random
    // this will create parallelism and randomness inside validation - the ValidationInterface
    // will subscribe to events generated during block validation and assert on ordering invariance
    std::atomic<size_t> rejected{blocks.size()};
    boost::thread_group threads;
    for (int i = 0; i < 10; i++) {
        threads.create_thread([&blocks, &rejected]() {
            for (int i = 0; i < 1000; i++) {
                auto block = blocks[GetRand(blocks.size())];
                ProcessNewBlock(block, nullptr);
            }

            // Parents precede children here, so every good block must be accepted
            // (including repeats). Report failures after joining the workers.
            for (size_t index = 0; index < blocks.size(); ++index) {
                const auto& block = blocks[index];
                if (block->vtx.size() == 1 && !ProcessNewBlock(block, nullptr)) {
                    rejected = index;
                }
            }
        });
    }

    threads.join_all();
    while (GetMainSignals().CallbacksPending() > 0) {
        MilliSleep(100);
    }

    SyncWithValidationInterfaceQueue();
    UnregisterValidationInterface(&sub);

    BOOST_CHECK_MESSAGE(rejected == blocks.size(), "Rejected valid block at index " << rejected.load());
    BOOST_CHECK_GT(WITH_LOCK(cs_main, return chainActive.Height()), 1);
    BOOST_CHECK_EQUAL(sub.m_expected_tip, WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash()));
}

/**
 * Invalidates one block of a chain while ActivateBestChain() is still connecting later blocks of it. The
 * callback runs on the scheduler thread, so it can take cs_main between two steps, as an RPC thread can.
 */
struct InvalidateDuringActivation : public CValidationInterface {
    const uint256 m_trigger;
    const uint256 m_invalidate;
    // Checked by the test thread after the queue has drained: only that thread may use Boost.Test.
    bool m_invalidated{false};

    InvalidateDuringActivation(const uint256& trigger, const uint256& invalidate) : m_trigger(trigger), m_invalidate(invalidate) {}

    void BlockConnected(const std::shared_ptr<const CBlock>& block, const CBlockIndex* pindex)
    {
        if (m_invalidated || block->GetHash() != m_trigger) return;
        LOCK(cs_main);
        CValidationState state;
        m_invalidated = InvalidateBlock(state, Params(), mapBlockIndex.at(m_invalidate));
    }
};

BOOST_AUTO_TEST_CASE(invalidateblock_during_activation)
{
    BOOST_REQUIRE(ProcessNewBlock(std::make_shared<CBlock>(Params().GenesisBlock()), nullptr));

    // Connect a chain of 40 blocks; blocks[i] has height i + 1.
    std::vector<std::shared_ptr<const CBlock>> blocks;
    for (int height = 1; height <= 40; ++height) {
        blocks.emplace_back(GoodBlock(blocks.empty() ? Params().GenesisBlock().GetHash() : blocks.back()->GetHash(), height));
        BOOST_REQUIRE(ProcessNewBlock(blocks.back(), nullptr));
    }
    BOOST_REQUIRE_EQUAL(WITH_LOCK(cs_main, return chainActive.Height()), 40);

    // Go back to the genesis block, with the whole chain as the best candidate again.
    {
        LOCK(cs_main);
        CValidationState state;
        CBlockIndex* first = mapBlockIndex.at(blocks[0]->GetHash());
        BOOST_REQUIRE(InvalidateBlock(state, Params(), first));
        BOOST_REQUIRE(ReconsiderBlock(state, first));
        BOOST_REQUIRE_EQUAL(chainActive.Height(), 0);
    }
    SyncWithValidationInterfaceQueue();

    // ActivateBestChain() connects one block per step and waits for the callbacks when more than 10 are
    // pending. So the callback for height 20 always runs before height 40, while the end of the chain is
    // still the target. The chain must then stop below the invalid block.
    InvalidateDuringActivation sub(blocks[19]->GetHash(), blocks[9]->GetHash());
    RegisterValidationInterface(&sub);
    CValidationState state;
    BOOST_CHECK(ActivateBestChain(state));
    SyncWithValidationInterfaceQueue();
    UnregisterValidationInterface(&sub);

    BOOST_CHECK(sub.m_invalidated);
    LOCK(cs_main);
    BOOST_CHECK_EQUAL(chainActive.Height(), 9);
    BOOST_CHECK_EQUAL(chainActive.Tip()->GetBlockHash(), blocks[8]->GetHash());
}

BOOST_AUTO_TEST_SUITE_END()
