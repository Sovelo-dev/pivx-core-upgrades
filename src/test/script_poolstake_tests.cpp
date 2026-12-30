// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "blocksignature.h"
#include "coins.h"
#include "keystore.h"
#include "policy/policy.h"
#include "primitives/block.h"
#include "script/ismine.h"
#include "script/sign.h"
#include "test/test_pivx.h"
#include "validation.h"

#include <limits>

#include <boost/test/unit_test.hpp>

namespace {
constexpr CAmount stakeAmount = 100 * COIN;
constexpr unsigned int poolFlags = STANDARD_SCRIPT_VERIFY_FLAGS | SCRIPT_VERIFY_POOLSTAKE;

struct PoolStakeSetup : TestingSetup {
    CBasicKeyStore store;
    CKeyID staker;
    CKeyID owner;
    CScript script;
    CMutableTransaction tx;

    PoolStakeSetup()
    {
        CKey stakingKey, ownerKey;
        stakingKey.MakeNewKey(true);
        ownerKey.MakeNewKey(true);
        staker = stakingKey.GetPubKey().GetID();
        owner = ownerKey.GetPubKey().GetID();
        script = GetScriptForPoolStake(staker, owner);
        BOOST_REQUIRE(store.AddKey(ownerKey));
        BOOST_CHECK(IsSolvable(store, script, false));
        BOOST_REQUIRE(store.AddKey(stakingKey));

        tx.vin.emplace_back(uint256S("01"), 0);
        tx.vout.emplace_back(0, CScript());
        tx.vout.emplace_back(stakeAmount, script);
    }

    void CheckSpend(const CMutableTransaction& spend, unsigned int flags, ScriptError expected)
    {
        const CTransaction immutable(spend);
        TransactionSignatureChecker checker(&immutable, 0, stakeAmount);
        ScriptError err = SCRIPT_ERR_UNKNOWN_ERROR;
        BOOST_CHECK_EQUAL(VerifyScript(spend.vin[0].scriptSig, script, flags, checker,
                                      immutable.GetRequiredSigVersion(), &err), expected == SCRIPT_ERR_OK);
        BOOST_CHECK_EQUAL(err, expected);
    }

    void RejectStake(CMutableTransaction spend)
    {
        // Sign each changed transaction so a stale signature cannot explain the rejection.
        BOOST_CHECK(!SignSignature(store, script, spend, 0, stakeAmount, SIGHASH_ALL, true));
        CheckSpend(spend, poolFlags, SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
        CheckSpend(spend, STANDARD_SCRIPT_VERIFY_FLAGS, SCRIPT_ERR_BAD_OPCODE);
    }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(script_poolstake_tests, PoolStakeSetup)

BOOST_AUTO_TEST_CASE(layout_and_destinations)
{
    BOOST_REQUIRE_EQUAL(script.size(), 51U);
    BOOST_CHECK_EQUAL(script[4], 0xd3);
    BOOST_CHECK(script.IsPayToPoolStake());
    BOOST_CHECK(!script.IsPayToColdStaking());
    BOOST_CHECK(!script.IsPayToColdStakingLOF());
    CScript cold = GetScriptForStakeDelegation(staker, owner);
    BOOST_CHECK(!cold.IsPayToPoolStake());
    cold[4] = 0xd3;
    BOOST_CHECK(cold == script);

    CScript wrong = script;
    wrong.pop_back();
    BOOST_CHECK(!wrong.IsPayToPoolStake());
    wrong = script;
    wrong << OP_0;
    BOOST_CHECK(!wrong.IsPayToPoolStake());
    for (unsigned int pos : {0, 1, 2, 3, 4, 5, 26, 27, 48, 49, 50}) {
        wrong = script;
        wrong[pos] = OP_NOP;
        BOOST_CHECK(!wrong.IsPayToPoolStake());
    }

    CTxDestination single;
    BOOST_CHECK(!ExtractDestination(script, single));
    BOOST_CHECK(!ExtractDestination(script, single, true));
    txnouttype type;
    int required = 0;
    std::vector<CTxDestination> destinations;
    BOOST_REQUIRE(ExtractDestinations(script, type, destinations, required));
    BOOST_CHECK_EQUAL(type, TX_POOLSTAKE);
    BOOST_CHECK_EQUAL(required, 2);
    BOOST_REQUIRE_EQUAL(destinations.size(), 2U);
    BOOST_CHECK(destinations[0] == CTxDestination(staker));
    BOOST_CHECK(destinations[1] == CTxDestination(owner));
}

BOOST_AUTO_TEST_CASE(policy_and_ownership)
{
    txnouttype type;
    BOOST_CHECK(!IsStandard(script, type));
    BOOST_CHECK_EQUAL(type, TX_POOLSTAKE);
    tx.vout.erase(tx.vout.begin());
    std::string reason;
    {
        LOCK(cs_main);
        BOOST_CHECK(!IsStandardTx(MakeTransactionRef(tx), 1, reason));
    }
    BOOST_CHECK_EQUAL(reason, "scriptpubkey");
    CCoinsView base;
    CCoinsViewCache coins(&base);
    coins.AddCoin(tx.vin[0].prevout, Coin(tx.vout[0], 1, false, false), false);
    BOOST_CHECK(!AreInputsStandard(CTransaction(tx), coins));
    BOOST_CHECK_EQUAL(IsMine(store, script), ISMINE_NO);
    BOOST_REQUIRE(store.AddWatchOnly(script));
    BOOST_CHECK_EQUAL(IsMine(store, script), ISMINE_WATCH_ONLY);
}

BOOST_AUTO_TEST_CASE(sign_and_verify)
{
    BOOST_CHECK_EQUAL((STANDARD_SCRIPT_VERIFY_FLAGS | MANDATORY_SCRIPT_VERIFY_FLAGS) & SCRIPT_VERIFY_POOLSTAKE, 0U);
    for (bool staking : {true, false}) {
        BOOST_REQUIRE(SignSignature(store, script, tx, 0, stakeAmount, SIGHASH_ALL, staking));
        CheckSpend(tx, poolFlags, SCRIPT_ERR_OK);
        CheckSpend(tx, STANDARD_SCRIPT_VERIFY_FLAGS, staking ? SCRIPT_ERR_BAD_OPCODE : SCRIPT_ERR_OK);

        CScript& sig = tx.vin[0].scriptSig;
        auto combined = CombineSignatures(script, BaseSignatureChecker(), SignatureData(), SignatureData(sig));
        BOOST_CHECK(combined.scriptSig == sig);
        std::vector<valtype> pushes;
        BOOST_REQUIRE(EvalScript(pushes, sig, SCRIPT_VERIFY_NONE, BaseSignatureChecker(), tx.GetRequiredSigVersion()));
        BOOST_REQUIRE_EQUAL(pushes.size(), 3U);
        BOOST_CHECK(pushes[1] == valtype(1, staking ? OP_TRUE : OP_FALSE));

        // Keep the signature and public key, but select the opposite branch.
        sig = CScript() << pushes[0] << valtype(1, staking ? OP_FALSE : OP_TRUE) << pushes[2];
        CheckSpend(tx, poolFlags, SCRIPT_ERR_EQUALVERIFY);
    }
    tx.vout[1].nValue++;
    BOOST_REQUIRE(SignSignature(store, script, tx, 0, stakeAmount, SIGHASH_ALL, true));
    CheckSpend(tx, poolFlags, SCRIPT_ERR_OK);
}

BOOST_AUTO_TEST_CASE(staking_limits)
{
    auto payment = tx;
    payment.vout.erase(payment.vout.begin());
    RejectStake(payment);
    BOOST_REQUIRE(SignSignature(store, script, payment, 0, stakeAmount, SIGHASH_ALL, false));
    CheckSpend(payment, STANDARD_SCRIPT_VERIFY_FLAGS, SCRIPT_ERR_OK);

    auto extraInput = tx;
    extraInput.vin.emplace_back(uint256S("02"), 0);
    RejectStake(extraInput);
    auto extraOutput = tx;
    extraOutput.vout.emplace_back(1, script);
    RejectStake(extraOutput);
    auto changed = tx;
    changed.vout[1].scriptPubKey = GetScriptForPoolStake(owner, staker);
    RejectStake(changed);
    tx.vout[1].nValue--;
    RejectStake(tx);
}

BOOST_AUTO_TEST_CASE(staking_stack)
{
    BOOST_REQUIRE(SignSignature(store, script, tx, 0, stakeAmount, SIGHASH_ALL, true));
    const CTransaction spend(tx);
    TransactionSignatureChecker checker(&spend, 0, stakeAmount);
    std::vector<valtype> stack;
    BOOST_REQUIRE(EvalScript(stack, tx.vin[0].scriptSig, SCRIPT_VERIFY_NONE, checker, spend.GetRequiredSigVersion()));
    BOOST_REQUIRE_EQUAL(stack.size(), 3U);
    stack.erase(stack.begin() + 1);
    ScriptError err;
    BOOST_CHECK(!checker.CheckPoolStake(script, stack, poolFlags, &err));
    stack.push_back(ToByteVector(staker));
    BOOST_REQUIRE(checker.CheckPoolStake(script, stack, poolFlags, &err));
    stack.emplace_back();
    BOOST_CHECK(!checker.CheckPoolStake(script, stack, poolFlags, &err));
    stack.pop_back();
    auto malformed = stack;
    malformed[0] = {1};
    BOOST_CHECK(!checker.CheckPoolStake(script, malformed, poolFlags, &err));
    malformed = stack;
    malformed[1] = {1};
    BOOST_CHECK(!checker.CheckPoolStake(script, malformed, poolFlags, &err));
    stack.back().pop_back();
    BOOST_CHECK(!checker.CheckPoolStake(script, stack, poolFlags, &err));
}

// Tests of the review: nothing that is judged today changes, and hostile stakes are refused.
namespace {
// The flags with which blocks are connected, for every state of the upgrades, and the relay flags.
const std::vector<unsigned int> flagsOfToday = {
    SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_DERSIG,
    SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_DERSIG | SCRIPT_VERIFY_CHECKLOCKTIMEVERIFY,
    SCRIPT_VERIFY_P2SH | SCRIPT_VERIFY_DERSIG | SCRIPT_VERIFY_CHECKLOCKTIMEVERIFY | SCRIPT_VERIFY_EXCHANGEADDR,
    MANDATORY_SCRIPT_VERIFY_FLAGS,
    STANDARD_SCRIPT_VERIFY_FLAGS,
};

// The form of a cold stake, written out as it was before pool stakes shared its layout.
bool ColdStakeAsBefore(const CScript& s)
{
    return (s.size() == 51 &&
            s[0] == OP_DUP && s[1] == OP_HASH160 && s[2] == OP_ROT && s[3] == OP_IF &&
            (s[4] == OP_CHECKCOLDSTAKEVERIFY || s[4] == OP_CHECKCOLDSTAKEVERIFY_LOF) &&
            s[5] == 0x14 && s[26] == OP_ELSE && s[27] == 0x14 &&
            s[48] == OP_ENDIF && s[49] == OP_EQUALVERIFY && s[50] == OP_CHECKSIG);
}

struct ReviewSetup : TestingSetup {
    CBasicKeyStore store;
    CKey stakerKey, ownerKey;
    CKeyID staker, owner;
    CScript script;
    CMutableTransaction stake;

    ReviewSetup()
    {
        stakerKey.MakeNewKey(true);
        ownerKey.MakeNewKey(true);
        staker = stakerKey.GetPubKey().GetID();
        owner = ownerKey.GetPubKey().GetID();
        BOOST_REQUIRE(store.AddKey(stakerKey));
        BOOST_REQUIRE(store.AddKey(ownerKey));
        script = GetScriptForPoolStake(staker, owner);
        stake.vin.emplace_back(uint256S("0a"), 0);
        stake.vout.emplace_back(0, CScript());
        stake.vout.emplace_back(stakeAmount + COIN, script);
    }

    // Signs by hand, without the checks of the signer.
    static CScript Sign(const CMutableTransaction& tx, const CScript& lock, const CKey& key, bool staking, int hashType = SIGHASH_ALL)
    {
        const CTransaction spend(tx);
        std::vector<unsigned char> sig;
        BOOST_REQUIRE(key.Sign(SignatureHash(lock, spend, 0, hashType, stakeAmount, spend.GetRequiredSigVersion()), sig));
        sig.push_back((unsigned char)hashType);
        return CScript() << sig << std::vector<unsigned char>(1, staking ? OP_TRUE : OP_FALSE) << ToByteVector(key.GetPubKey());
    }

    static ScriptError Judge(const CMutableTransaction& tx, const CScript& sig, const CScript& lock, unsigned int flags)
    {
        const CTransaction spend(tx);
        ScriptError err = SCRIPT_ERR_UNKNOWN_ERROR;
        const bool ok = VerifyScript(sig, lock, flags, TransactionSignatureChecker(&spend, 0, stakeAmount), spend.GetRequiredSigVersion(), &err);
        BOOST_CHECK_EQUAL(ok, err == SCRIPT_ERR_OK);
        return err;
    }

    ScriptError JudgeStake(const CMutableTransaction& tx)
    {
        return Judge(tx, Sign(tx, script, stakerKey, true), script, poolFlags);
    }
};
} // namespace

BOOST_FIXTURE_TEST_CASE(review_cold_stake_form_is_the_old_one, ReviewSetup)
{
    unsigned int cold = 0, pool = 0;
    const auto compare = [&](const CScript& s) {
        BOOST_REQUIRE_EQUAL(s.IsPayToColdStaking(), ColdStakeAsBefore(s));
        BOOST_REQUIRE_EQUAL(s.IsPayToColdStakingLOF(), ColdStakeAsBefore(s) && s[4] == OP_CHECKCOLDSTAKEVERIFY_LOF);
        BOOST_REQUIRE(!(s.IsPayToPoolStake() && s.IsPayToColdStaking()));
        txnouttype type = TX_NONSTANDARD; // Solver leaves it as it is for an empty script
        std::vector<std::vector<unsigned char>> solutions;
        const bool solved = Solver(s, type, solutions);
        BOOST_REQUIRE_EQUAL(type == TX_COLDSTAKE, s.IsPayToColdStaking());
        BOOST_REQUIRE_EQUAL(type == TX_POOLSTAKE, s.IsPayToPoolStake());
        BOOST_REQUIRE_EQUAL(solved, type != TX_NONSTANDARD);
        cold += s.IsPayToColdStaking();
        pool += s.IsPayToPoolStake();
    };

    // Every value at every place of all three scripts.
    for (const CScript& start : {script, GetScriptForStakeDelegation(staker, owner), GetScriptForStakeDelegationLOF(staker, owner)}) {
        for (size_t pos = 0; pos < start.size(); pos++) {
            for (int value = 0; value < 256; value++) {
                CScript s = start;
                s[pos] = (unsigned char)value;
                compare(s);
            }
        }
        // Every shorter form, and a longer one.
        for (size_t len = 0; len < start.size(); len++) {
            compare(CScript(start.begin(), start.begin() + len));
        }
        CScript longer = start;
        longer << OP_NOP;
        compare(longer);
    }
    // 40 free bytes with 256 values, 10 fixed bytes, and byte 4, which turns each form into each other one.
    const unsigned int same = 40 * 256 + 10;
    BOOST_CHECK_EQUAL(pool, same + 3);
    BOOST_CHECK_EQUAL(cold, 2 * same + 6);
}

BOOST_FIXTURE_TEST_CASE(review_flags_of_today_refuse_the_opcode, ReviewSetup)
{
    const CScript staking = Sign(stake, script, stakerKey, true);
    const CScript owning = Sign(stake, script, ownerKey, false);
    const CScript wrapped = GetScriptForDestination(CScriptID(script));
    const CScript bare = CScript() << OP_CHECKPOOLSTAKEVERIFY << OP_1;
    const CScript skipped = CScript() << OP_0 << OP_IF << OP_CHECKPOOLSTAKEVERIFY << OP_ENDIF << OP_1;
    BOOST_CHECK_EQUAL(Judge(stake, staking, script, poolFlags), SCRIPT_ERR_OK);

    for (unsigned int flags : flagsOfToday) {
        BOOST_CHECK_EQUAL(flags & SCRIPT_VERIFY_POOLSTAKE, 0U);
        BOOST_CHECK_EQUAL(Judge(stake, staking, script, flags), SCRIPT_ERR_BAD_OPCODE);
        BOOST_CHECK_EQUAL(Judge(stake, owning, script, flags), SCRIPT_ERR_OK);
        BOOST_CHECK_EQUAL(Judge(stake, CScript(), bare, flags), SCRIPT_ERR_BAD_OPCODE);
        BOOST_CHECK_EQUAL(Judge(stake, CScript(), skipped, flags), SCRIPT_ERR_OK);
        BOOST_CHECK_EQUAL(Judge(stake, CScript() << OP_CHECKPOOLSTAKEVERIFY, CScript() << OP_1, flags), SCRIPT_ERR_BAD_OPCODE);
        // The same lock behind a script hash.
        BOOST_CHECK_EQUAL(Judge(stake, CScript(staking) << ToByteVector(script), wrapped, flags), SCRIPT_ERR_BAD_OPCODE);
        BOOST_CHECK_EQUAL(Judge(stake, CScript(owning) << ToByteVector(script), wrapped, flags), SCRIPT_ERR_OK);
    }

    // The signer does not switch the opcode on behind a script hash, and such a coin is not ours.
    BOOST_REQUIRE(store.AddCScript(script));
    BOOST_CHECK(!SignSignature(store, wrapped, stake, 0, stakeAmount, SIGHASH_ALL, true));
    BOOST_CHECK(SignSignature(store, wrapped, stake, 0, stakeAmount, SIGHASH_ALL, false));
    BOOST_CHECK_EQUAL(IsMine(store, wrapped), ISMINE_NO);
    // A question about the staking branch ends with no, not with an assert.
    BOOST_CHECK(!IsSolvable(store, script, true));
    BOOST_CHECK(!IsSolvable(store, wrapped, true));
    BOOST_CHECK(IsSolvable(store, script, false));
}

BOOST_FIXTURE_TEST_CASE(review_block_signature_still_refuses_pool_stakes, ReviewSetup)
{
    const auto makeBlock = [&](const CScript& lock) {
        CMutableTransaction coinbase;
        coinbase.vin.resize(1);
        coinbase.vout.resize(1);
        CMutableTransaction tx = stake;
        tx.vout[1].scriptPubKey = lock;
        tx.vin[0].scriptSig = Sign(tx, lock, stakerKey, true);
        CBlock block;
        block.vtx.emplace_back(MakeTransactionRef(coinbase));
        block.vtx.emplace_back(MakeTransactionRef(tx));
        block.hashMerkleRoot = tx.GetHash();
        BOOST_REQUIRE(block.IsProofOfStake());
        return block;
    };
    // The same block with a cold stake is good, so only the form of the lock decides.
    CBlock block = makeBlock(GetScriptForStakeDelegation(staker, owner));
    BOOST_REQUIRE(SignBlock(block, store));
    BOOST_CHECK(CheckBlockSignature(block));

    block = makeBlock(script);
    BOOST_CHECK(!SignBlock(block, store));
    for (const CKey& key : {stakerKey, ownerKey}) {
        BOOST_REQUIRE(SignBlockWithKey(block, key));
        BOOST_CHECK(!CheckBlockSignature(block));
    }
}

BOOST_FIXTURE_TEST_CASE(review_hostile_stakes, ReviewSetup)
{
    BOOST_CHECK_EQUAL(JudgeStake(stake), SCRIPT_ERR_OK);

    // A signature that leaves the outputs open does not help: the outputs are judged themselves.
    for (int hashType : {(int)SIGHASH_NONE, SIGHASH_NONE | SIGHASH_ANYONECANPAY}) {
        const CScript open = Sign(stake, script, stakerKey, true, hashType);
        BOOST_CHECK_EQUAL(Judge(stake, open, script, poolFlags), SCRIPT_ERR_OK);
        CMutableTransaction stolen = stake;
        stolen.vout[1].scriptPubKey = GetScriptForDestination(staker);
        BOOST_CHECK_EQUAL(Judge(stolen, open, script, poolFlags), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
        stolen = stake;
        stolen.vout.emplace_back(COIN, GetScriptForDestination(staker));
        BOOST_CHECK_EQUAL(Judge(stolen, open, script, poolFlags), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    }

    // The coins may not move to another lock, even with the same two keys.
    for (const CScript& lock : {GetScriptForStakeDelegation(staker, owner), GetScriptForStakeDelegationLOF(staker, owner),
                                GetScriptForPoolStake(staker, staker), CScript(script) << OP_NOP, CScript()}) {
        CMutableTransaction moved = stake;
        moved.vout[1].scriptPubKey = lock;
        BOOST_CHECK_EQUAL(JudgeStake(moved), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    }

    // Amounts at the edge.
    for (CAmount value : {CAmount(-1), CAmount(0), stakeAmount - 1, std::numeric_limits<CAmount>::min()}) {
        CMutableTransaction less = stake;
        less.vout[1].nValue = value;
        BOOST_CHECK_EQUAL(JudgeStake(less), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    }
    CMutableTransaction equal = stake;
    equal.vout[1].nValue = stakeAmount;
    BOOST_CHECK_EQUAL(JudgeStake(equal), SCRIPT_ERR_OK);

    // Not a coinstake: the first output is not empty, or stands behind, or the input is the null input.
    CMutableTransaction noStake = stake;
    noStake.vout[0].nValue = 1;
    BOOST_CHECK_EQUAL(JudgeStake(noStake), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    noStake = stake;
    std::swap(noStake.vout[0], noStake.vout[1]);
    BOOST_CHECK_EQUAL(JudgeStake(noStake), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    noStake = stake;
    noStake.vin[0].prevout.SetNull();
    BOOST_CHECK_EQUAL(JudgeStake(noStake), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
    noStake = stake;
    noStake.vout.clear();
    BOOST_CHECK_EQUAL(JudgeStake(noStake), SCRIPT_ERR_CHECKPOOLSTAKEVERIFY);
}

BOOST_FIXTURE_TEST_CASE(review_hostile_signatures, ReviewSetup)
{
    const CScript good = Sign(stake, script, stakerKey, true);
    // One item too many or too few below the good ones.
    CScript extra = CScript() << OP_1;
    extra.insert(extra.end(), good.begin(), good.end());
    BOOST_CHECK_EQUAL(Judge(stake, extra, script, poolFlags), SCRIPT_ERR_INVALID_STACK_OPERATION);
    const CScript missing = CScript() << std::vector<unsigned char>(1, OP_TRUE) << ToByteVector(stakerKey.GetPubKey());
    BOOST_CHECK_EQUAL(Judge(stake, missing, script, poolFlags), SCRIPT_ERR_INVALID_STACK_OPERATION);
    // No signature, and the signature of the other key.
    const CScript unsignedStake = CScript() << OP_0 << std::vector<unsigned char>(1, OP_TRUE) << ToByteVector(stakerKey.GetPubKey());
    BOOST_CHECK_EQUAL(Judge(stake, unsignedStake, script, poolFlags), SCRIPT_ERR_EVAL_FALSE);
    BOOST_CHECK_EQUAL(Judge(stake, Sign(stake, script, ownerKey, true), script, poolFlags), SCRIPT_ERR_EQUALVERIFY);
    BOOST_CHECK_EQUAL(Judge(stake, Sign(stake, script, stakerKey, false), script, poolFlags), SCRIPT_ERR_EQUALVERIFY);
    // A signature for other outputs.
    CMutableTransaction other = stake;
    other.vout[1].nValue++;
    BOOST_CHECK_EQUAL(Judge(other, good, script, poolFlags), SCRIPT_ERR_EVAL_FALSE);

    // Joining with an empty signature keeps the good one, on both sides.
    const auto joined = [&](const CScript& a, const CScript& b) {
        return CombineSignatures(script, BaseSignatureChecker(), SignatureData(a), SignatureData(b)).scriptSig;
    };
    BOOST_CHECK(joined(good, CScript()) == good);
    BOOST_CHECK(joined(CScript(), good) == good);

    // One key in both places can do both.
    const CScript oneKey = GetScriptForPoolStake(staker, staker);
    CMutableTransaction own = stake;
    own.vout[1].scriptPubKey = oneKey;
    BOOST_CHECK_EQUAL(Judge(own, Sign(own, oneKey, stakerKey, true), oneKey, poolFlags), SCRIPT_ERR_OK);
    BOOST_CHECK_EQUAL(Judge(own, Sign(own, oneKey, stakerKey, false), oneKey, poolFlags), SCRIPT_ERR_OK);
}

BOOST_AUTO_TEST_SUITE_END()
