// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or https://www.opensource.org/licenses/mit-license.php.

#include "blockassembler.h"
#include "chainparams.h"
#include "checkpoints.h"
#include "consensus/consensus.h"
#include "consensus/validation.h"
#include "evo/deterministicmns.h"
#include "evo/evodb.h"
#include "keystore.h"
#include "llmq/quorums_init.h"
#include "random.h"
#include "sapling/sapling_validation.h"
#include "sapling/transaction_builder.h"
#include "scheduler.h"
#include "script/sigcache.h"
#include "script/sign.h"
#include "sporkdb.h"
#include "streams.h"
#include "txdb.h"
#include "util/system.h"
#include "utilstrencodings.h"
#include "validation.h"
#include "validationinterface.h"

#include <librustzcash.h>

#include <array>
#include <chrono>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>

namespace {
// Pin this workload to a specific serialized format. A format change
// should force an explicit decision before comparing measurements.
constexpr size_t PAYMENT_BYTES = 2365;
constexpr size_t ISOLATED = 16;
constexpr size_t CAPACITY = MAX_BLOCK_SHIELDED_TXES_SIZE / PAYMENT_BYTES;
constexpr size_t RECORDS = CAPACITY + ISOLATED;
constexpr CAmount CHARGE = COIN / 100;
static_assert(CAPACITY > 0, "Payment must fit in one block");

void Expect(bool condition, const char* error)
{
    if (!condition) throw std::runtime_error(error);
}

struct Rate {
    const char* unit;
    size_t count{0};
    std::chrono::duration<double> duration{0};

    template<typename Work>
    void sample(Work work)
    {
        using Timer = std::chrono::steady_clock;
        const auto before = Timer::now();
        const bool accepted = work();
        duration += Timer::now() - before;
        Expect(accepted, "Verification or connection failed");
        ++count;
    }

    void print() const
    {
        Expect(duration.count() > 0 && count, "Empty measurement");
        std::cout << unit << "_per_second=" << count / duration.count()
                  << " count=" << count << " seconds=" << duration.count() << '\n';
    }
};

// All inputs are newly created test notes in a single synthetic tree.
// Build the tree first so every payment spends against the same root.
void WritePayments()
{
    const HDSeed seed(std::vector<unsigned char, secure_allocator<unsigned char>>(32, 7));
    const auto account = libzcash::SaplingExtendedSpendingKey::Master(seed);
    const auto owner = account.DefaultAddress();
    const auto dest = account.Derive(2).DefaultAddress();
    const auto outgoing = account.expsk.full_viewing_key().ovk;
    std::vector<libzcash::SaplingNote> notes;
    std::vector<SaplingWitness> paths;
    SaplingMerkleTree tree;
    for (size_t n = 0; n < RECORDS; ++n) {
        notes.emplace_back(owner, 2 * COIN);
        const auto leaf = notes.back().cmu().get();
        tree.append(leaf);
        for (auto& path : paths) path.append(leaf);
        paths.emplace_back(tree.witness());
    }
    const uint256 root = tree.root();
    for (size_t n = 0; n < RECORDS; ++n) {
        TransactionBuilder payment(Params().GetConsensus());
        payment.SetFee(CHARGE);
        payment.AddSaplingSpend(account.expsk, notes.at(n), root, paths.at(n));
        payment.AddSaplingOutput(outgoing, dest, COIN);
        payment.AddSaplingOutput(outgoing, owner, COIN - CHARGE);
        const CTransaction tx = payment.Build().GetTxOrThrow();
        CDataStream data(SER_NETWORK, PROTOCOL_VERSION);
        data << tx;
        Expect(data.size() == PAYMENT_BYTES, "Fixture layout changed");
        std::cout << HexStr(data) << std::endl;
        Expect(bool(std::cout), "Failed to write payments");
    }
}

using Batch = std::vector<CTransactionRef>;
Batch ReadPayments()
{
    Batch payments;
    std::set<uint256> spent;
    std::set<libzcash::GrothProof> distinct;
    std::array<char, 2 * PAYMENT_BYTES + 1> record{};
    for (size_t n = 0; n < RECORDS; ++n) {
        std::cin.read(record.data(), 2 * PAYMENT_BYTES);
        Expect(bool(std::cin), "Missing payment");
        int end = std::cin.get();
        if (end == '\r') end = std::cin.get();
        const std::string text(record.data(), 2 * PAYMENT_BYTES);
        Expect(end == '\n' && IsHex(text), "Expected a hex transaction followed by a newline");
        CDataStream encoded(ParseHex(text), SER_NETWORK, PROTOCOL_VERSION);
        CMutableTransaction raw;
        encoded >> raw;
        Expect(encoded.empty() && raw.nVersion == CTransaction::TxVersion::SAPLING &&
               raw.vin.empty() && raw.vout.empty() && raw.sapData &&
               raw.sapData->vShieldedSpend.size() == 1 && raw.sapData->vShieldedOutput.size() == 2 &&
               raw.sapData->valueBalance == CHARGE, "Wrong payment shape");
        const auto& input = raw.sapData->vShieldedSpend[0];
        Expect(spent.insert(input.nullifier).second && distinct.insert(input.zkproof).second,
               "Repeated spend or proof");
        for (const auto& output : raw.sapData->vShieldedOutput)
            Expect(distinct.insert(output.zkproof).second, "Repeated output proof");
        payments.emplace_back(MakeTransactionRef(std::move(raw)));
        Expect(payments.back()->GetTotalSize() == PAYMENT_BYTES, "Unexpected payment size");
        Expect(payments.front()->sapData->vShieldedSpend[0].anchor == payments.back()->sapData->vShieldedSpend[0].anchor,
               "Mismatched payment anchors");
    }
    Expect(std::cin.peek() == EOF && !std::cin.bad(), "Excess fixture data");
    return payments;
}

struct Verifier {
    using Dispose = decltype(&librustzcash_sapling_verification_ctx_free);
    std::unique_ptr<void, Dispose> ctx{librustzcash_sapling_verification_ctx_init(),
                                       librustzcash_sapling_verification_ctx_free};
    Verifier() { Expect(ctx != nullptr, "No verification context"); }

    bool spend(const SpendDescription& in, const uint256& digest)
    {
        return librustzcash_sapling_check_spend(ctx.get(), in.cv.begin(), in.anchor.begin(),
            in.nullifier.begin(), in.rk.begin(), in.zkproof.begin(), in.spendAuthSig.begin(), digest.begin());
    }

    bool output(const OutputDescription& out)
    {
        return librustzcash_sapling_check_output(ctx.get(), out.cv.begin(), out.cmu.begin(),
            out.ephemeralKey.begin(), out.zkproof.begin());
    }
};

void MeasurePayments()
{
    const Batch payments = ReadPayments();
    const int activation = Params().GetConsensus().vUpgrades[Consensus::UPGRADE_V5_0].nActivationHeight;
    const auto verify = [&](const CTransaction& tx) {
        CValidationState state;
        return SaplingValidation::ContextualCheckTransaction(tx, state, Params(), activation, true, false);
    };
    Rate spends{"spend_proofs"}, outputs{"output_proofs"}, full{"payments"};
    // Time distinct records once only. These timers exclude signature hashing
    // for isolated checks and include it for whole payment validation.
    for (size_t i = 0; i < payments.size(); ++i) {
        const auto& tx = *payments[i];
        if (i >= ISOLATED) {
            full.sample([&] { return verify(tx); });
            continue;
        }
        const auto digest = SignatureHash(CScript{}, tx, NOT_AN_INPUT, SIGHASH_ALL, 0, SIGVERSION_SAPLING);
        spends.sample([&] { return Verifier{}.spend(tx.sapData->vShieldedSpend.front(), digest); });
        for (const auto& out : tx.sapData->vShieldedOutput)
            outputs.sample([&] { return Verifier{}.output(out); });
    }

    // Withhold all results until the whole isolated sample, including its
    // binding signatures, and a negative control for each proof have passed.
    for (size_t i = 0; i < payments.size(); ++i) {
        const auto& tx = *payments[i];
        if (i < ISOLATED) Expect(verify(tx), "Invalid sample payment");
        const auto digest = SignatureHash(CScript{}, tx, NOT_AN_INPUT, SIGHASH_ALL, 0, SIGVERSION_SAPLING);
        auto copy = tx.sapData->vShieldedSpend.front();
        copy.zkproof[0] ^= 1;
        Expect(!Verifier{}.spend(copy, digest), "Invalid spend control");
        for (auto out : tx.sapData->vShieldedOutput) {
            out.zkproof[0] ^= 1;
            Expect(!Verifier{}.output(out), "Invalid output control");
        }
    }
    std::cout << "spends_per_payment=1 outputs_per_payment=2 control_rejections=" << 3 * RECORDS
              << " payload_bytes=" << CAPACITY * PAYMENT_BYTES << " limit=" << MAX_BLOCK_SHIELDED_TXES_SIZE << '\n';
    spends.print();
    outputs.print();
    full.print();
}

// Dedicated process, one chain, no wallet, peers or existing datadir.
struct LocalChain {
    CScheduler queue;
    std::thread service;
    bool registered{false};
    bool quorums{false};
    fs::path scratch;

    void open()
    {
        auto location = fs::temp_directory_path() / ("regtest-" + GetRandHash().GetHex());
        Expect(fs::create_directory(location), "Cannot allocate scratch space");
        scratch = location;
        for (const auto option : {"-datadir", "-blocksdir"})
            gArgs.ForceSetArg(option, scratch.string());
        ClearDatadirCache();
        InitSignatureCache();
        constexpr size_t cache = 1024 * 1024;
        pblocktree.reset(new CBlockTreeDB(cache, true));
        pcoinsdbview.reset(new CCoinsViewDB(8 * cache, true));
        pcoinsTip.reset(new CCoinsViewCache(pcoinsdbview.get()));
        pSporkDB.reset(new CSporkDB(0, true));
        zerocoinDB.reset(new CZerocoinDB(0, true));
        evoDb.reset(new CEvoDB(cache, true, true));
        deterministicMNManager.reset(new CDeterministicMNManager(*evoDb));
        llmq::InitLLMQSystem(*evoDb, &queue, true);
        quorums = true;
        GetMainSignals().RegisterBackgroundSignalScheduler(queue);
        registered = true;
        service = std::thread(&CScheduler::serviceQueue, &queue);
        CValidationState state;
        Expect(LoadGenesisBlock(), "Could not load genesis");
        Expect(ActivateBestChain(state), "Could not start regtest");
    }

    ~LocalChain()
    {
        queue.stop();
        if (service.joinable()) service.join();
        if (registered) {
            GetMainSignals().FlushBackgroundCallbacks();
            GetMainSignals().UnregisterBackgroundSignalScheduler();
        }
        if (quorums) llmq::DestroyLLMQSystem();
        if (pblocktree) UnloadBlockIndex();
        deterministicMNManager.reset();
        evoDb.reset();
        pcoinsTip.reset();
        pcoinsdbview.reset();
        pblocktree.reset();
        pSporkDB.reset();
        zerocoinDB.reset();
        if (!scratch.empty()) {
            boost::system::error_code error;
            fs::remove_all(scratch, error);
            if (error) std::cerr << "Regtest directory cleanup failed\n";
        }
    }
};

void MeasureConnections()
{
    LocalChain chain;
    chain.open();
    constexpr int samples = 64;
    const auto& rules = Params().GetConsensus();
    const int warmup = rules.nCoinbaseMaturity;
    Expect(warmup >= samples && warmup >= Checkpoints::GetTotalBlocksEstimate() &&
           !rules.NetworkUpgradeActive(warmup + samples, Consensus::UPGRADE_POS),
           "Expected a mature PoW workload with script checks enabled");

    CBasicKeyStore store;
    CKey key;
    key.MakeNewKey(true);
    Expect(store.AddKey(key), "Failed to create test signer");
    const CScript payout = GetScriptForRawPubKey(key.GetPubKey());
    Batch rewards;
    Rate rate{"connected_blocks"};
    auto submit = [&](int height, const CTransactionRef& reward) {
        auto work = BlockAssembler(Params(), false).CreateNewBlock(payout, nullptr, false, nullptr, true, false);
        Expect(work && work->block.vtx.size() == 1 && !work->block.fChecked, "Expected an unchecked template");
        auto block = std::make_shared<CBlock>(work->block);
        if (reward) {
            CMutableTransaction spend;
            spend.vin.emplace_back(reward->GetHash(), 0);
            spend.vout.emplace_back(reward->vout.at(0).nValue, payout);
            Expect(SignSignature(store, *reward, spend, 0, SIGHASH_ALL), "Could not sign benchmark spend");
            block->vtx.push_back(MakeTransactionRef(std::move(spend)));
        }
        Expect(SolveBlock(block, height), "Regtest template could not be solved");
        auto activate = [&] { return ProcessNewBlock(block, nullptr); };
        if (reward) rate.sample(activate);
        else Expect(activate(), "Warmup failed");

        LOCK(cs_main);
        Expect(chainActive.Height() == height && chainActive.Tip()->GetBlockHash() == block->GetHash(),
               "Regtest block was not activated");
        if (reward) {
            Expect(!pcoinsTip->HaveCoin(COutPoint(reward->GetHash(), 0)) &&
                   pcoinsTip->HaveCoin(COutPoint(block->vtx.back()->GetHash(), 0)), "Expected connected spend");
        } else {
            rewards.emplace_back(block->vtx.front());
        }
    };
    for (int h = 1; h <= warmup; ++h) submit(h, {});
    for (int i = 0; i < samples; ++i) submit(warmup + 1 + i, rewards.at(i));
    SyncWithValidationInterfaceQueue();
    std::cout << "warmup_blocks=" << warmup << " transparent_spends_per_block=1\n";
    rate.print();
}
} // namespace

int MeasureThroughput(const std::string& mode)
{
    try {
        SelectParams(CBaseChainParams::REGTEST);
        if (mode == "connect") {
            MeasureConnections();
        } else {
            Expect(mode == "prepare" || mode == "verify", "Choose prepare, verify or connect");
            initZKSNARKS();
            if (mode == "prepare") WritePayments();
            else MeasurePayments();
        }
        std::cout.flush();
        Expect(bool(std::cout), "Output error");
        return EXIT_SUCCESS;
    } catch (const std::exception& e) {
        std::cerr << "Measurement failed: " << e.what() << '\n';
        return EXIT_FAILURE;
    }
}
