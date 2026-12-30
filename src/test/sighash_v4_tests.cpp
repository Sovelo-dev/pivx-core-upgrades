// Distributed under the MIT software license, see the accompanying file COPYING.

#include "consensus/tx_verify.h"
#include "consensus/validation.h"
#include "hash.h"
#include "key.h"
#include "script/interpreter.h"
#include "streams.h"
#include "test/data/sighash_v4.json.h"
#include "test/test_pivx.h"
#include "utilstrencodings.h"
#include "version.h"

#include <algorithm>
#include <string.h>

#include <boost/test/unit_test.hpp>
#include <univalue.h>

namespace {
CMutableTransaction Payment(uint32_t seed, unsigned int i)
{
    uint32_t x = seed + i;
    const auto draw = [&]() {
        x = 1664525U * x + 1013904223U;
        return uint8_t(x >> 24);
    };
    uint256 prev;
    for (auto& b : prev) b = draw();
    CMutableTransaction tx;
    tx.nVersion = CTransaction::POOLS;
    tx.vin.emplace_back(prev, i, CScript(), 100 + i);
    tx.vout.emplace_back(200 + i, CScript() << OP_TRUE);
    tx.nLockTime = i;
    if (i % 2) {
        tx.sapData->valueBalance = -1;
        tx.sapData->vShieldedOutput.emplace_back();
    } else {
        tx.sapData = nullopt;
    }
    tx.nPoolBranch = 0x32564950;
    tx.vPoolParts.resize(1);
    auto& part = tx.vPoolParts.front();
    part.nPool = 4;
    const unsigned int n = i < 3 ? 1 : i == 107 ? 50 : 1 + i % 5;
    const uint8_t flags[] = {1, 2, 3, 5, 6, 7};
    CDataStream data(SER_NETWORK, PROTOCOL_VERSION);
    WriteCompactSize(data, n);
    for (unsigned int j = 0; j < 820 * n; ++j) data << draw();
    data << flags[i % 6] << (CAmount(i) - 54);
    for (int j = 0; j < 32; ++j) data << draw();
    const size_t proof = 2720 + 2272 * n;
    WriteCompactSize(data, proof);
    part.data.assign(data.begin(), data.end());
    part.data.resize(data.size() + proof + 64 * (n + 1));
    return tx;
}

uint256 Digest(const CTransaction& tx, unsigned int i = 0)
{
    const int modes[] = {1, 2, 3, 129, 130, 131};
    const unsigned int input = (i / 6) % 2 ? NOT_AN_INPUT : 0;
    const auto sign = [&](const PrecomputedTransactionData* cache) {
        return SignatureHash(CScript() << OP_2, tx, input, modes[i % 6], 300 + i, tx.GetRequiredSigVersion(), cache);
    };
    const PrecomputedTransactionData cache(tx);
    const auto result = sign(nullptr);
    BOOST_CHECK(result == sign(&cache));
    return result;
}

void CheckFallback(const CTransaction& tx)
{
    static constexpr unsigned char PERSONAL[] = "PIVXPoolPartsBad";
    CBLAKE2bWriter raw(SER_GETHASH, 0, PERSONAL);
    raw << tx.vPoolParts;
    BOOST_CHECK(PrecomputedTransactionData(tx).hashPoolParts == raw.GetHash());
    BOOST_CHECK_NO_THROW(Digest(tx));
}

template <typename... Args>
uint256 Blake(const char* personal, const Args&... args)
{
    unsigned char bytes[16] = {};
    memcpy(bytes, personal, std::min<size_t>(strlen(personal), 16));
    CBLAKE2bWriter ss(SER_GETHASH, 0, bytes);
    const int each[] = {0, (ss << args, 0)...};
    (void)each;
    return ss.GetHash();
}

// The part digest of one action, written out apart from the program.
uint256 OneActionDigest(const std::vector<uint8_t>& data)
{
    const auto piece = [&](size_t pos, size_t size) { return MakeSpan(data).subspan(1 + pos, size); };
    return Blake("ZTxIdIronwd_H_v6",
                 Blake("ZTxIdIrnActCH_v6", piece(32, 32), piece(96, 64), piece(160, 52)),
                 Blake("ZTxIdIrnActMH_v6", piece(212, 512)),
                 Blake("ZTxIdIrnActNH_v6", piece(0, 32), piece(64, 32), piece(724, 16), piece(740, 80)),
                 piece(820, 9));
}

// The version 3 digest, written out apart from the program.
uint256 VersionThreeDigest(const CScript& code, const CTransaction& tx, unsigned int input, int mode, CAmount amount)
{
    const bool one = mode & SIGHASH_ANYONECANPAY;
    const int base = mode & 0x1f;
    const bool all = base != SIGHASH_SINGLE && base != SIGHASH_NONE;
    CDataStream prevouts(SER_GETHASH, 0), sequences(SER_GETHASH, 0), outputs(SER_GETHASH, 0);
    for (const auto& txin : tx.vin) {
        prevouts << txin.prevout;
        sequences << txin.nSequence;
    }
    for (const auto& txout : tx.vout) outputs << txout;
    const auto raw = [](const CDataStream& s) { return std::vector<uint8_t>(s.begin(), s.end()); };
    const auto hash = [](const char* personal, const std::vector<uint8_t>& bytes) { return Blake(personal, MakeSpan(bytes)); };

    CDataStream ss(SER_GETHASH, 0);
    ss << tx.nVersion << tx.nType;
    ss << (one ? uint256() : hash("PIVXPrevoutHash", raw(prevouts)));
    ss << (one || !all ? uint256() : hash("PIVXSequencHash", raw(sequences)));
    if (all) {
        ss << hash("PIVXOutputsHash", raw(outputs));
    } else if (base == SIGHASH_SINGLE && input < tx.vout.size()) {
        ss << Blake("PIVXOutputsHash", tx.vout[input]);
    } else {
        ss << uint256();
    }
    if (tx.sapData && !(tx.sapData->vShieldedSpend.empty() && tx.sapData->vShieldedOutput.empty())) {
        CDataStream spends(SER_GETHASH, 0), shielded(SER_GETHASH, 0);
        for (const auto& s : tx.sapData->vShieldedSpend) spends << s.cv << s.anchor << s.nullifier << s.rk << s.zkproof;
        for (const auto& o : tx.sapData->vShieldedOutput) shielded << o;
        ss << (tx.sapData->vShieldedSpend.empty() ? uint256() : hash("PIVXSSpendsHash", raw(spends)));
        ss << (tx.sapData->vShieldedOutput.empty() ? uint256() : hash("PIVXSOutputHash", raw(shielded)));
        ss << tx.sapData->valueBalance;
    }
    if (input != NOT_AN_INPUT) ss << tx.vin[input].prevout << code << amount << tx.vin[input].nSequence;
    if (tx.IsSpecialTx()) ss << *tx.extraPayload;
    ss << tx.nLockTime << mode;
    return hash("PIVXSigHash", raw(ss));
}
} // namespace

BOOST_FIXTURE_TEST_SUITE(sighash_v4_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(python_vectors)
{
    UniValue table;
    const auto& bytes = json_tests::sighash_v4;
    BOOST_REQUIRE(table.read(std::string(bytes, bytes + sizeof(bytes))));
    BOOST_REQUIRE_EQUAL(table["payments"].size(), 3U);
    BOOST_REQUIRE_EQUAL(table["digests"].size(), 108U);
    for (unsigned int i = 0; i < table["digests"].size(); ++i) {
        const CTransaction tx(Payment(table["seed"].get_int(), i));
        std::string reason;
        BOOST_REQUIRE_MESSAGE(CheckPoolParts(tx, COIN, reason), reason);
        if (i < 3) {
            CDataStream wire(SER_NETWORK, PROTOCOL_VERSION);
            wire << tx;
            BOOST_CHECK_MESSAGE(HexStr(wire) == table["payments"][i].get_str(), "payment " << i);
        }
        BOOST_CHECK_EQUAL(Digest(tx, i).GetHex(), table["digests"][i].get_str());
    }
}

BOOST_AUTO_TEST_CASE(signed_fields)
{
    auto tx = Payment(1, 0);
    const CTransaction original(tx);
    const auto expected = Digest(original);
    auto& part = tx.vPoolParts.front();
    for (auto* field : {&part.nPool, &part.nVariant}) {
        *field ^= 1;
        BOOST_CHECK(Digest(CTransaction(tx)) != expected);
        *field ^= 1;
    }
    // Two invalid branches share the same raw fallback. Only the personal
    // string can distinguish them.
    tx.nPoolBranch ^= 1;
    const auto other = Digest(CTransaction(tx));
    BOOST_CHECK(other != expected);
    tx.nPoolBranch ^= 2;
    BOOST_CHECK(Digest(CTransaction(tx)) != other);
    tx.nPoolBranch ^= 3;

    // cv, mark, rk, commitment, ephemeral, enc segment boundaries, out,
    // flags, balance and anchor. Keep the changed flags valid.
    for (int pos : {1, 33, 65, 97, 129, 161, 212, 213, 724, 725, 740, 741, 820, 821, 822, 830, 861}) {
        const int mask = pos == 821 ? 4 : 1;
        part.data[pos] ^= mask;
        BOOST_CHECK_MESSAGE(Digest(CTransaction(tx)) != expected, "offset " << pos);
        part.data[pos] ^= mask;
    }
    // Proof, action signature and binding signature affect only the txid.
    for (int pos : {865, 5857, 5921}) {
        part.data[pos] ^= 1;
        const CTransaction changed(tx);
        BOOST_CHECK(Digest(changed) == expected);
        BOOST_CHECK(changed.GetHash() != original.GetHash());
        part.data[pos] ^= 1;
    }
}

BOOST_AUTO_TEST_CASE(malformed_parts)
{
    auto tx = Payment(2, 0);
    auto& data = tx.vPoolParts.front().data;
    data[862] ^= 1;
    CheckFallback(CTransaction(tx));
    data[862] ^= 1;
    for (size_t length : {5984, 864, 820, 1, 0}) {
        data.resize(length);
        CheckFallback(CTransaction(tx));
    }
    tx.vPoolParts.emplace_back();
    tx.vPoolParts.back().data = {42};
    CheckFallback(CTransaction(tx));
    tx.vPoolParts.clear();
    CheckFallback(CTransaction(tx));
}

BOOST_AUTO_TEST_CASE(earlier_versions_ignore_pool_fields)
{
    for (int version : {1, 2, 3}) {
        auto tx = Payment(3, 0);
        tx.nVersion = version;
        const auto hash = Digest(CTransaction(tx));
        tx.nPoolBranch = 0;
        tx.vPoolParts.clear();
        BOOST_CHECK(Digest(CTransaction(tx)) == hash);
    }
}

// A malformed list can have exactly the bytes that the digest of good parts
// hashes. The two payments must still have different signing digests.
BOOST_AUTO_TEST_CASE(malformed_and_good_parts_differ)
{
    auto good = Payment(1, 0);
    auto& data = good.vPoolParts.front().data;
    std::fill(data.begin() + 822, data.begin() + 862, 0); // balance and anchor
    uint256 digest;
    size_t length = 0;
    // The second byte of the part digest is read as the length of a part.
    for (int balance = 0; balance < 256; ++balance) {
        data[822] = balance;
        digest = OneActionDigest(data);
        length = digest.begin()[1];
        if (length >= 30 && length <= 53) break;
    }
    BOOST_REQUIRE(length >= 30 && length <= 53);
    // Two empty parts and one that takes the rest of the anchor.
    data[830 + length - 30 + 8] = 53 - length;

    CDataStream bytes(SER_NETWORK, PROTOCOL_VERSION);
    bytes << uint8_t(4) << uint8_t(0) << digest;
    for (size_t i = 830; i < 862; ++i) bytes << data[i];
    CMutableTransaction bad(good);
    bytes >> bad.vPoolParts;
    BOOST_REQUIRE(bytes.empty());
    BOOST_REQUIRE_EQUAL(bad.vPoolParts.size(), 4U);

    const CTransaction goodTx(good), badTx(bad);
    std::string reason;
    BOOST_REQUIRE_MESSAGE(CheckPoolParts(goodTx, COIN, reason), reason);
    BOOST_REQUIRE(!CheckPoolParts(badTx, COIN, reason));
    // The bytes are the same, so only the personal string tells them apart.
    BOOST_REQUIRE(PrecomputedTransactionData(goodTx).hashPoolParts == Blake("PIVXPoolPartHash", bad.vPoolParts));
    for (unsigned int i = 0; i < 12; ++i) {
        BOOST_CHECK_MESSAGE(Digest(goodTx, i) != Digest(badTx, i), "mode " << i);
    }
}

BOOST_AUTO_TEST_CASE(every_byte_and_the_order)
{
    auto tx = Payment(4, 0);
    auto& data = tx.vPoolParts.front().data;
    const auto expected = Digest(CTransaction(tx));
    // Everything up to the length of the proof is signed, nothing after it.
    for (size_t pos = 0; pos < data.size(); ++pos) {
        data[pos] ^= 1;
        BOOST_CHECK_MESSAGE((Digest(CTransaction(tx)) != expected) == (pos < 865), "offset " << pos);
        data[pos] ^= 1;
    }

    auto several = Payment(4, 3);
    auto& actions = several.vPoolParts.front().data;
    BOOST_REQUIRE_EQUAL(actions[0], 4);
    const auto before = Digest(CTransaction(several));
    std::swap_ranges(actions.begin() + 1, actions.begin() + 821, actions.begin() + 821);
    BOOST_CHECK(Digest(CTransaction(several)) != before);
}

BOOST_AUTO_TEST_CASE(random_malformed_parts_do_not_throw)
{
    SeedInsecureRand(SeedRand::ZEROS);
    for (int i = 0; i < 2000; ++i) {
        auto tx = Payment(5, i % 6);
        auto& data = tx.vPoolParts.front().data;
        switch (InsecureRandRange(4)) {
        case 0: data.resize(InsecureRandRange(data.size())); break;
        case 1: data = InsecureRandBytes(InsecureRandRange(2000)); break;
        case 2: data[0] = 51 + InsecureRandRange(205); break;
        default: tx.vPoolParts.resize(2 + InsecureRandRange(5)); break;
        }
        const CTransaction bad(tx);
        std::string reason;
        BOOST_REQUIRE(!CheckPoolParts(bad, COIN, reason));
        const int mode = InsecureRand32();
        uint256 plain, cached;
        BOOST_CHECK_NO_THROW(plain = SignatureHash(CScript(), bad, 0, mode, 1, SIGVERSION_SAPLING));
        const PrecomputedTransactionData cache(bad);
        BOOST_CHECK_NO_THROW(cached = SignatureHash(CScript(), bad, 0, mode, 1, SIGVERSION_SAPLING, &cache));
        BOOST_CHECK(plain == cached);
    }
}

BOOST_AUTO_TEST_CASE(a_real_signature)
{
    CKey key;
    key.MakeNewKey(true);
    const CPubKey pubkey = key.GetPubKey();
    const std::vector<unsigned char> pub(pubkey.begin(), pubkey.end());
    const CScript code = CScript() << pub << OP_CHECKSIG;
    const auto tx = Payment(6, 0);
    std::vector<unsigned char> sig;
    BOOST_REQUIRE(key.Sign(SignatureHash(code, CTransaction(tx), 0, SIGHASH_ALL, 7, SIGVERSION_SAPLING), sig));
    sig.push_back(SIGHASH_ALL);
    const auto fits = [&](const CMutableTransaction& m) {
        const CTransaction t(m);
        const PrecomputedTransactionData cache(t);
        const bool plain = TransactionSignatureChecker(&t, 0, 7).CheckSig(sig, pub, code, SIGVERSION_SAPLING);
        BOOST_CHECK_EQUAL(plain, TransactionSignatureChecker(&t, 0, 7, cache).CheckSig(sig, pub, code, SIGVERSION_SAPLING));
        return plain;
    };
    BOOST_CHECK(fits(tx));
    auto other = tx;
    other.nPoolBranch ^= 1;
    BOOST_CHECK(!fits(other));
    other = tx;
    other.vPoolParts[0].data[861] ^= 1; // anchor
    BOOST_CHECK(!fits(other));
    other = tx;
    other.vPoolParts[0].data.pop_back();
    BOOST_CHECK(!fits(other));
    other = tx;
    other.vPoolParts.clear();
    BOOST_CHECK(!fits(other));
    other = tx;
    other.nVersion = CTransaction::SAPLING;
    BOOST_CHECK(!fits(other));

    // Version 4 is still refused.
    CValidationState state;
    BOOST_CHECK(!CheckTransaction(CTransaction(tx), state, false));
    BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-tx-version-too-high");
}

BOOST_AUTO_TEST_CASE(version_3_keeps_the_old_digest)
{
    SeedInsecureRand(SeedRand::ZEROS);
    for (int i = 0; i < 3000; ++i) {
        CMutableTransaction tx;
        tx.nVersion = CTransaction::SAPLING;
        for (int n = InsecureRandRange(3); n >= 0; --n) {
            tx.vin.emplace_back(InsecureRand256(), InsecureRand32(), CScript(), InsecureRand32());
        }
        for (int n = InsecureRandRange(4); n > 0; --n) {
            tx.vout.emplace_back(InsecureRandRange(COIN), CScript() << InsecureRandBytes(20));
        }
        tx.nLockTime = InsecureRand32();
        for (int n = InsecureRandRange(3); n > 0; --n) {
            SpendDescription spend;
            spend.cv = InsecureRand256();
            spend.anchor = InsecureRand256();
            spend.nullifier = InsecureRand256();
            spend.rk = InsecureRand256();
            spend.zkproof[InsecureRandRange(spend.zkproof.size())] = 1;
            tx.sapData->vShieldedSpend.push_back(spend);
        }
        for (int n = InsecureRandRange(3); n > 0; --n) {
            OutputDescription output;
            output.cmu = InsecureRand256();
            output.ephemeralKey = InsecureRand256();
            tx.sapData->vShieldedOutput.push_back(output);
        }
        tx.sapData->valueBalance = InsecureRandRange(COIN);
        if (InsecureRandBool()) {
            tx.nType = CTransaction::PROREG;
            tx.extraPayload = InsecureRandBytes(1 + InsecureRandRange(60));
        }
        // Pool fields in memory must not count.
        if (InsecureRandBool()) {
            tx.nPoolBranch = InsecureRand32();
            tx.vPoolParts.resize(1);
        }
        const CTransaction payment(tx);
        const unsigned int input = InsecureRandBool() ? NOT_AN_INPUT : InsecureRandRange(tx.vin.size());
        const int mode = InsecureRandBool() ? int(InsecureRand32()) : int(1 + InsecureRandRange(3) + 128 * InsecureRandRange(2));
        const CScript code = CScript() << InsecureRandBytes(25);
        const CAmount amount = InsecureRandRange(COIN);
        const auto expected = VersionThreeDigest(code, payment, input, mode, amount);
        const PrecomputedTransactionData cache(payment);
        BOOST_CHECK(SignatureHash(code, payment, input, mode, amount, SIGVERSION_SAPLING) == expected);
        BOOST_CHECK(SignatureHash(code, payment, input, mode, amount, SIGVERSION_SAPLING, &cache) == expected);
    }
}

BOOST_AUTO_TEST_CASE(proof_length_changes_width)
{
    // 27 actions need a three-byte CompactSize, 28 need five bytes.
    for (unsigned int count : {27U, 28U}) {
        CMutableTransaction tx;
        tx.nVersion = CTransaction::POOLS;
        tx.nPoolBranch = 0x32564950;
        tx.vPoolParts.resize(1);
        auto& part = tx.vPoolParts.front();
        part.nPool = 4;
        auto& data = part.data;
        data.resize(1 + 820 * count);
        data[0] = count;
        for (unsigned int i = 0; i < count; ++i) data[33 + 820 * i] = i;
        data.push_back(3);
        data.resize(data.size() + 8 + 32);
        const size_t proofSize = 2720 + 2272 * count;
        CDataStream prefix(SER_NETWORK, PROTOCOL_VERSION);
        WriteCompactSize(prefix, proofSize);
        BOOST_REQUIRE_EQUAL(prefix.size(), count == 27 ? 3U : 5U);
        data.insert(data.end(), prefix.begin(), prefix.end());
        const size_t proofStart = data.size();
        data.resize(proofStart + proofSize + 64 * (count + 1));

        const auto digest = [&](bool valid) {
            const CTransaction payment(tx);
            std::string reason;
            BOOST_REQUIRE_EQUAL(CheckPoolParts(payment, COIN, reason), valid);
            const PrecomputedTransactionData cache(payment);
            const auto plain = SignatureHash(CScript(), payment, NOT_AN_INPUT, SIGHASH_ALL, 0, SIGVERSION_SAPLING);
            BOOST_CHECK(plain == SignatureHash(CScript(), payment, NOT_AN_INPUT, SIGHASH_ALL, 0, SIGVERSION_SAPLING, &cache));
            return plain;
        };
        const auto expected = digest(true);
        data[proofStart] = 1;
        BOOST_CHECK(digest(true) == expected);
        data.push_back(0);
        const auto trailing = digest(false);
        BOOST_CHECK(trailing != expected);
        data[proofStart] = 0;
        BOOST_CHECK(digest(false) != trailing);
        data.resize(proofStart - 1);
        BOOST_CHECK(digest(false) != expected);
    }
}

BOOST_AUTO_TEST_SUITE_END()
