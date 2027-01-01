// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

// Tests of the review: only the exact form of a pool stake gets the new answers,
// every other script is judged as before, and a real chain agrees with it.

#include "test/test_pivx.h"

#include "budget/budgetmanager.h"
#include "budget/budgetproposal.h"
#include "chainparams.h"
#include "evo/deterministicmns.h"
#include "evo/providertx.h"
#include "evo/specialtx_validation.h"
#include "messagesigner.h"
#include "netbase.h"
#include "script/sign.h"
#include "script/standard.h"
#include "txmempool.h"
#include "validation.h"

#include <functional>

#include <boost/test/unit_test.hpp>

BOOST_AUTO_TEST_SUITE(poolstake_payee_review_tests)

namespace {

CKeyID RandomID()
{
    CKey key;
    key.MakeNewKey(true);
    return key.GetPubKey().GetID();
}

// The common form of cold and pool stakes, written out here a second time. Gives the deciding opcode or -1.
int StakeOpcode(const CScript& s)
{
    const bool form = s.size() == 51 && s[0] == OP_DUP && s[1] == OP_HASH160 && s[2] == OP_ROT && s[3] == OP_IF &&
                      s[5] == 20 && s[26] == OP_ELSE && s[27] == 20 &&
                      s[48] == OP_ENDIF && s[49] == OP_EQUALVERIFY && s[50] == OP_CHECKSIG;
    return form ? s[4] : -1;
}

std::string ProposalAnswer(const CScript& script)
{
    CBudgetProposal proposal("payee", "", 1, script, 10 * COIN, 43200, UINT256_ONE);
    const bool valid = proposal.IsWellFormed(100 * COIN);
    BOOST_CHECK_EQUAL(valid, proposal.IsInvalidReason().empty());
    return proposal.IsInvalidReason();
}

struct CollateralCheck {
    ProRegPL pl;

    CollateralCheck()
    {
        CBLSSecretKey op;
        op.MakeNewKey();
        pl.keyIDOwner = RandomID();
        pl.keyIDVoting = RandomID();
        pl.pubKeyOperator = op.GetPublicKey();
        pl.scriptPayout = GetScriptForDestination(RandomID());
        pl.collateralOutpoint.n = 1; // not the first output
    }

    std::string Answer(const CScript& script, CAmount amount = 10000 * COIN)
    {
        CMutableTransaction tx;
        tx.nVersion = CTransaction::TxVersion::SAPLING;
        tx.nType = CTransaction::TxType::PROREG;
        tx.vin.emplace_back(UINT256_ONE, 0);
        tx.vout.emplace_back(COIN, GetScriptForDestination(pl.keyIDVoting));
        tx.vout.emplace_back(amount, script);
        pl.inputsHash = CalcTxInputsHash(CTransaction(tx));
        SetTxPayload(tx, pl);
        CValidationState state;
        const bool valid = WITH_LOCK(cs_main, return CheckSpecialTxNoContext(CTransaction(tx), state));
        BOOST_CHECK_EQUAL(valid, state.GetRejectReason().empty());
        return state.GetRejectReason();
    }
};

} // namespace

// Every script that is one byte away from a stake gets the answer of today.
BOOST_FIXTURE_TEST_CASE(review_near_misses, TestingSetup)
{
    CollateralCheck collateral;
    unsigned int pools = 0, colds = 0, others = 0;

    auto judge = [&](const CScript& script, bool withCollateral) {
        const int op = StakeOpcode(script);
        std::string payee = "Invalid script", coin = "bad-protx-collateral-dest";
        if (op == OP_CHECKPOOLSTAKEVERIFY) {
            payee = "bad-payout-is-stake";
            coin = "bad-collateral-is-stake";
            pools++;
        } else if (op == OP_CHECKCOLDSTAKEVERIFY || op == OP_CHECKCOLDSTAKEVERIFY_LOF) {
            payee = coin = "";
            colds++;
        } else {
            others++;
        }
        BOOST_CHECK_EQUAL(ProposalAnswer(script), payee);
        if (withCollateral) BOOST_CHECK_EQUAL(collateral.Answer(script), coin);
    };

    const CKeyID staker = RandomID(), owner = RandomID();
    for (const CScript& start : {GetScriptForPoolStake(staker, owner), GetScriptForStakeDelegation(staker, owner),
                                 GetScriptForStakeDelegationLOF(staker, owner)}) {
        judge(start, true);
        for (size_t pos = 0; pos < start.size(); pos++) {
            for (int value = 0; value < 256; value++) {
                CScript script = start;
                script[pos] = value;
                judge(script, pos == 4 || value == 0 || value == 0xff || value == (start[pos] ^ 1));
            }
        }
        for (size_t size = 1; size < start.size(); size++) {
            judge(CScript(start.begin(), start.begin() + size), true);
        }
        for (int extra : {0x00, 0x51, 0x61, 0xac}) {
            CScript longer = start;
            longer.push_back(static_cast<unsigned char>(extra));
            judge(longer, true);
            CScript before(start);
            before.insert(before.begin(), static_cast<unsigned char>(extra));
            judge(before, true);
        }
    }
    BOOST_CHECK(pools > 10000 && colds > 20000 && others > 6000);
}

BOOST_FIXTURE_TEST_CASE(review_other_kinds, TestingSetup)
{
    CollateralCheck collateral;
    CKey key;
    key.MakeNewKey(true);
    const CPubKey pub = key.GetPubKey();
    const CScript pool = GetScriptForPoolStake(RandomID(), pub.GetID());
    const struct { CScript script; std::string payee, coin; } kinds[] = {
        {GetScriptForDestination(pub.GetID()), "", ""},
        {GetScriptForRawPubKey(pub), "", ""},
        {GetScriptForDestination(CExchangeKeyID(pub.GetID())), "", ""},
        // The hash of a pool stake as a redeem script is a plain script hash
        {GetScriptForDestination(CScriptID(pool)), "Multisig is not currently supported.", ""},
        {GetScriptForMultisig(1, {pub}), "Invalid script", "bad-protx-collateral-dest"},
        {GetScriptForOpReturn(UINT256_ONE), "Invalid script", "bad-protx-collateral-dest"},
        // A pool stake that is only pushed as data is no pool stake
        {CScript() << ToByteVector(pool), "Invalid script", "bad-protx-collateral-dest"},
        {CScript(), "Invalid script", "bad-protx-collateral-dest"},
        {pool, "bad-payout-is-stake", "bad-collateral-is-stake"},
    };
    for (const auto& kind : kinds) {
        BOOST_CHECK_EQUAL(ProposalAnswer(kind.script), kind.payee);
        BOOST_CHECK_EQUAL(collateral.Answer(kind.script), kind.coin);
    }

    // The new reason comes before the reuse of a key and before every amount; a cold stake keeps its reasons.
    for (const CKeyID& id : {collateral.pl.keyIDOwner, collateral.pl.keyIDVoting}) {
        BOOST_CHECK_EQUAL(collateral.Answer(GetScriptForStakeDelegation(RandomID(), id)), "bad-protx-collateral-reuse");
        BOOST_CHECK_EQUAL(collateral.Answer(GetScriptForPoolStake(RandomID(), id)), "bad-collateral-is-stake");
        BOOST_CHECK_EQUAL(collateral.Answer(GetScriptForPoolStake(id, RandomID())), "bad-collateral-is-stake");
    }
    for (CAmount amount : {CAmount(0), CAmount(1), 10000 * COIN - 1, 10000 * COIN + 1}) {
        BOOST_CHECK_EQUAL(collateral.Answer(pool, amount), "bad-collateral-is-stake");
        BOOST_CHECK_EQUAL(collateral.Answer(GetScriptForStakeDelegation(RandomID(), RandomID()), amount), "bad-protx-collateral-amount");
    }
}

// A proposal as a stranger would send it.
BOOST_FIXTURE_TEST_CASE(review_proposal_from_a_peer, TestingSetup)
{
    for (const bool stake : {false, true}) {
        const CScript payee = stake ? GetScriptForPoolStake(RandomID(), RandomID()) : GetScriptForDestination(RandomID());
        const CBudgetProposal sent("payee", "", 1, payee, 10 * COIN, 43200, UINT256_ONE);
        CDataStream wire = sent.GetBroadcast();
        CBudgetProposal received;
        BOOST_REQUIRE(received.ParseBroadcast(wire));
        BOOST_REQUIRE(received.GetPayee() == payee);
        BOOST_CHECK(!g_budgetman.AddProposal(received));
        // The ordinary one gets as far as its missing fee, the stake does not.
        if (stake) {
            BOOST_CHECK_EQUAL(received.IsInvalidReason(), "bad-payout-is-stake");
        } else {
            BOOST_CHECK_MESSAGE(received.IsInvalidReason().find("Can't find collateral tx") != std::string::npos, received.IsInvalidReason());
        }
        BOOST_CHECK(!g_budgetman.HaveProposal(received.GetHash()));
    }
}

namespace {

struct StakeCoinSetup : TestChain400Setup {
    CBasicKeyStore store;
    CKey ownerKey; // holds the ordinary coin and the owner key of the stake
    CScript poolScript;
    size_t nextCoin{0};
    const int oldV6 = Params().GetConsensus().vUpgrades[Consensus::UPGRADE_V6_0].nActivationHeight;
    const int oldThreads = nScriptCheckThreads;

    StakeCoinSetup()
    {
        ownerKey.MakeNewKey(true);
        poolScript = GetScriptForPoolStake(RandomID(), ownerKey.GetPubKey().GetID());
        store.AddKeyPubKey(coinbaseKey, coinbaseKey.GetPubKey());
        UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V6_0, chainActive.Height() + 1);
        nScriptCheckThreads = 0;
        CreateAndProcessBlock({}, coinbaseKey);
    }

    ~StakeCoinSetup()
    {
        nScriptCheckThreads = oldThreads;
        UpdateNetworkUpgradeParameters(Consensus::UPGRADE_V6_0, oldV6);
    }

    // Spends one block reward into the outputs and gives the rest back.
    CMutableTransaction Spend(const std::vector<CTxOut>& outs)
    {
        const CTransaction& from = coinbaseTxns.at(nextCoin++);
        CMutableTransaction tx;
        tx.vin.emplace_back(from.GetHash(), 0);
        CAmount rest = from.vout[0].nValue - COIN;
        for (const CTxOut& out : outs) {
            tx.vout.push_back(out);
            rest -= out.nValue;
        }
        BOOST_REQUIRE(rest > 0);
        tx.vout.emplace_back(rest, GetScriptForDestination(coinbaseKey.GetPubKey().GetID()));
        return tx;
    }

    void Sign(CMutableTransaction& tx)
    {
        BOOST_REQUIRE(SignSignature(store, coinbaseTxns.at(nextCoin - 1), tx, 0, SIGHASH_ALL));
    }

    template <typename Payload>
    CMutableTransaction Special(int type, Payload& pl, const std::vector<CTxOut>& outs, const std::function<void()>& sign)
    {
        CMutableTransaction tx = Spend(outs);
        tx.nVersion = CTransaction::TxVersion::SAPLING;
        tx.nType = type;
        pl.inputsHash = CalcTxInputsHash(CTransaction(tx));
        sign();
        SetTxPayload(tx, pl);
        Sign(tx);
        return tx;
    }

    ProRegPL Registration(const CBLSSecretKey& op)
    {
        ProRegPL pl;
        pl.keyIDOwner = RandomID();
        pl.keyIDVoting = RandomID();
        pl.pubKeyOperator = op.GetPublicKey();
        pl.scriptPayout = GetScriptForDestination(RandomID());
        pl.collateralOutpoint.n = 0;
        return pl;
    }

    CMutableTransaction Register(const COutPoint& coin)
    {
        CBLSSecretKey op;
        op.MakeNewKey();
        ProRegPL pl = Registration(op);
        pl.collateralOutpoint = coin;
        // The signature is right, so it is never the reason of a refusal.
        return Special(CTransaction::TxType::PROREG, pl, {}, [&] {
            BOOST_REQUIRE(CMessageSigner::SignMessage(pl.MakeSignString(), pl.vchSig, ownerKey));
        });
    }

    std::string Context(const CMutableTransaction& tx)
    {
        LOCK(cs_main);
        CValidationState state;
        const bool valid = CheckSpecialTx(CTransaction(tx), chainActive.Tip(), pcoinsTip.get(), state);
        BOOST_CHECK_EQUAL(valid, state.GetRejectReason().empty());
        return state.GetRejectReason();
    }

    // The same refusal in the mempool and in a block, and the chain goes on after it.
    void CheckRefused(const CMutableTransaction& tx, const std::string& reason)
    {
        const CBlock block = CreateBlock({tx}, coinbaseKey);
        const uint256 tip = WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash());
        {
            LOCK(cs_main);
            CValidationState relay;
            BOOST_CHECK(!AcceptToMemoryPool(mempool, relay, MakeTransactionRef(tx), false, nullptr));
            BOOST_CHECK_EQUAL(relay.GetRejectReason(), reason);
            int score = 0;
            BOOST_CHECK(relay.IsInvalid(score));
            BOOST_CHECK_EQUAL(score, 10);
            CValidationState mined;
            BOOST_CHECK(!TestBlockValidity(mined, block, chainActive.Tip()));
            BOOST_CHECK_EQUAL(mined.GetRejectReason(), reason);
        }
        ProcessNewBlock(std::make_shared<const CBlock>(block), nullptr);
        BOOST_CHECK(WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash()) == tip);
        BOOST_CHECK(!deterministicMNManager->GetListAtChainTip().HasMN(tx.GetHash()));
        Mine({});
    }

    void Mine(const std::vector<CMutableTransaction>& txs)
    {
        const CBlock block = CreateAndProcessBlock(txs, coinbaseKey);
        BOOST_REQUIRE(WITH_LOCK(cs_main, return chainActive.Tip()->GetBlockHash()) == block.GetHash());
    }
};

} // namespace

BOOST_FIXTURE_TEST_CASE(review_stake_coin_in_the_chain, StakeCoinSetup)
{
    const CAmount amount = Params().GetConsensus().nMNCollateralAmt;
    // Pool stakes are off here, so a block can still hold this output. That is the oldest possible stake coin.
    CMutableTransaction coins = Spend({CTxOut(amount, poolScript), CTxOut(amount, GetScriptForDestination(ownerKey.GetPubKey().GetID()))});
    Sign(coins);
    Mine({coins});
    CBlockIndex* made = WITH_LOCK(cs_main, return chainActive.Tip());

    const auto withStake = Register(COutPoint(coins.GetHash(), 0));
    const auto ordinary = Register(COutPoint(coins.GetHash(), 1));
    CheckRefused(withStake, "bad-collateral-is-stake");
    BOOST_CHECK_EQUAL(Context(ordinary), "");

    // The block with both coins goes away and comes back.
    {
        LOCK(cs_main);
        CValidationState state;
        BOOST_REQUIRE(InvalidateBlock(state, Params(), made));
    }
    BOOST_CHECK_EQUAL(Context(withStake), "bad-protx-collateral");
    BOOST_CHECK_EQUAL(Context(ordinary), "bad-protx-collateral");
    {
        CValidationState state;
        BOOST_REQUIRE(WITH_LOCK(cs_main, return ReconsiderBlock(state, made)));
        BOOST_REQUIRE(ActivateBestChain(state));
    }
    BOOST_REQUIRE(WITH_LOCK(cs_main, return chainActive.Contains(made)));
    BOOST_CHECK_EQUAL(Context(withStake), "bad-collateral-is-stake");

    // The last blocks are read again as at a start of the program.
    FlushStateToDisk();
    {
        LOCK(cs_main);
        BOOST_CHECK(CVerifyDB().VerifyDB(pcoinsTip.get(), 4, 3));
    }
    BOOST_CHECK_EQUAL(Context(withStake), "bad-collateral-is-stake");
    Mine({ordinary});
    BOOST_CHECK(deterministicMNManager->GetListAtChainTip().HasMN(ordinary.GetHash()));
    BOOST_CHECK_EQUAL(deterministicMNManager->GetListAtChainTip().GetAllMNsCount(), 1U);
}

// The one payout script that is only checked against the list of masternodes.
BOOST_FIXTURE_TEST_CASE(review_operator_update, StakeCoinSetup)
{
    CBLSSecretKey op;
    op.MakeNewKey();
    ProRegPL reg = Registration(op);
    reg.nOperatorReward = 500;
    const auto registration = Special(CTransaction::TxType::PROREG, reg,
                                      {CTxOut(Params().GetConsensus().nMNCollateralAmt, GetScriptForDestination(ownerKey.GetPubKey().GetID()))}, [] {});
    Mine({registration});
    BOOST_REQUIRE(deterministicMNManager->GetListAtChainTip().HasMN(registration.GetHash()));

    auto update = [&](const CScript& payout) {
        ProUpServPL pl;
        pl.proTxHash = registration.GetHash();
        pl.addr = LookupNumeric("1.1.1.1", 1000);
        pl.scriptOperatorPayout = payout;
        return Special(CTransaction::TxType::PROUPSERV, pl, {}, [&] { pl.sig = op.Sign(GetProTxSignatureHash(pl)); });
    };
    CheckRefused(update(poolScript), "bad-protx-operator-payee");
    const auto good = update(GetScriptForDestination(RandomID()));
    BOOST_CHECK_EQUAL(Context(good), "");
    Mine({good});
}

BOOST_AUTO_TEST_SUITE_END()
