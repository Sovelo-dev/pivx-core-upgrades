// Distributed under the MIT software license, see the accompanying file COPYING.

// Build and run the fuzz target for PoolPart inside the unit tests.
#define POOLPART_DESERIALIZE 1
#include "test/fuzz/deserialize.cpp"

#include "primitives/transaction.h"
#include "consensus/tx_verify.h"
#include "consensus/validation.h"
#include "crypto/common.h"
#include "random.h"
#include "test/test_pivx.h"
#include "utilstrencodings.h"

#include <boost/test/unit_test.hpp>
#include <limits>

namespace {
CMutableTransaction Payment(size_t n = 2, int delta = 0)
{
    CMutableTransaction tx;
    tx.nVersion = CTransaction::POOLS;
    tx.vin.emplace_back(UINT256_ONE, 0);
    tx.vout.emplace_back(1, CScript() << OP_TRUE);
    tx.sapData = nullopt;
    tx.nPoolBranch = 0x32564950;
    tx.vPoolParts.resize(1);
    auto& part = tx.vPoolParts.front();
    part.nPool = 4;
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
    WriteCompactSize(s, n);
    for (size_t i = 0; i < n; ++i) {
        char action[820]{};
        action[32] = i;
        action[96] = i + 10;
        s.write(action, sizeof(action));
    }
    s << uint8_t{3} << CAmount{-COIN} << UINT256_ONE;
    const size_t proofSize = 2720 + 2272 * n + delta;
    WriteCompactSize(s, proofSize);
    part.data.assign(s.begin(), s.end());
    part.data.resize(part.data.size() + proofSize + 64 * n + 64);
    return tx;
}

void Reject(const CMutableTransaction& tx, const std::string& expected)
{
    std::string reason;
    BOOST_CHECK(!CheckPoolParts(CTransaction(tx), COIN, reason));
    BOOST_CHECK_EQUAL(reason, expected);
}

// A second reader, written with the stream code instead of offsets.
bool StreamReader(const std::vector<uint8_t>& data, CAmount max)
{
    try {
        CDataStream s(data, SER_NETWORK, PROTOCOL_VERSION);
        const auto skip = [&](size_t size) {
            std::vector<char> v(size);
            s.read(v.data(), size);
            return std::string(v.begin(), v.end());
        };
        const uint64_t n = ReadCompactSize(s);
        if (n < 1 || n > 50) return false;
        std::set<std::string> marks;
        for (uint64_t i = 0; i < n; ++i) marks.insert(skip(820).substr(32, 32));
        uint8_t flags;
        CAmount balance;
        s >> flags >> balance;
        skip(32);
        const uint64_t proof = ReadCompactSize(s);
        if (proof != 2720 + 2272 * n) return false;
        skip(proof + 64 * n + 64);
        return s.empty() && marks.size() == n && flags < 8 && (flags & 3) &&
               balance >= -max && balance <= max;
    } catch (const std::ios_base::failure&) {
        return false;
    }
}
} // namespace

BOOST_AUTO_TEST_SUITE(poolpart_tests)

BOOST_AUTO_TEST_CASE(unchanged_versions)
{
    const std::string body = "000000010100000000000000000000000000000000000000000000000000000000000000"
                             "0000000000ffffffff010100000000000000015100000000";
    const std::string wire[] = {"01" + body, "02" + body, "03" + body + "00"};
    const char* ids[] = {
        "52440511f3f75e10f4a5cae436fdf0b06da67d497157c9a442d080fb1b65471d",
        "04c3266efbb8221745bda6a972a2706013b5bee2baf42dc92c133289a9b6f8bc",
        "a3100ab6c2aa70f7c2ee00b2da62cc985bc854b07cbdf209f604a62265ea042e"
    };
    for (int i = 0; i < 3; ++i) {
        auto tx = Payment();
        tx.nVersion = i + 1;
        CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
        s << CTransaction(tx);
        BOOST_CHECK_EQUAL(HexStr(s), wire[i]);
        BOOST_CHECK_EQUAL(tx.GetHash().ToString(), ids[i]);
        s >> tx;
        BOOST_CHECK(s.empty() && tx.vPoolParts.empty() && tx.nPoolBranch == 0);
        BOOST_CHECK_EQUAL(CTransaction(tx).GetHash().ToString(), ids[i]);
    }
    auto future = Payment();
    future.nVersion = 5;
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
    s << future;
    BOOST_CHECK_EQUAL(HexStr(s), "05" + body + "00");
}

BOOST_AUTO_TEST_CASE(round_trip)
{
    for (size_t n : {1, 2, 27, 28, 50}) {
        const auto tx = Payment(n);
        const auto& data = tx.vPoolParts[0].data;
        if (n == 2) BOOST_CHECK_EQUAL(data.size(), 9141U);
        if (n == 50) BOOST_CHECK_EQUAL(data.size(), 160631U);
        CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
        s << tx;
        BOOST_CHECK_EQUAL(HexStr(s).substr(124, 14), "50495632010400");
        const CTransaction decoded(deserialize, s);
        BOOST_CHECK(s.empty());
        const CTransaction copy(decoded);
        CMutableTransaction back(copy);
        const CTransaction moved(std::move(back));
        BOOST_CHECK(moved.GetHash() == tx.GetHash());
        BOOST_CHECK(CTransaction(moved).GetHash() == CTransaction(tx).GetHash());
        BOOST_CHECK(moved.DynamicMemoryUsage() >= data.size());
        BOOST_CHECK(moved.ToString().find("vPoolParts.size=1") != std::string::npos);
        std::string reason;
        BOOST_REQUIRE(CheckPoolParts(moved, COIN, reason));
        BOOST_CHECK(moved.vPoolParts[0].data == data);
        const auto view = IronwoodView::Parse(data, COIN, reason);
        BOOST_REQUIRE(view.has_value());
        BOOST_CHECK_EQUAL(view->Count(), n);
        BOOST_CHECK_EQUAL(view->Balance(), -COIN);
        BOOST_CHECK(view->Anchor().data() == data.data() + 1 + 820*n + 9);
        BOOST_CHECK_EQUAL(view->Anchor().size(), 32U);
        for (size_t i = 0; i < n; ++i) {
            BOOST_CHECK_EQUAL(view->Mark(i)[0], i);
            BOOST_CHECK_EQUAL(view->Commitment(i)[0], i + 10);
            BOOST_CHECK_EQUAL(view->Mark(i).size(), 32U);
            BOOST_CHECK_EQUAL(view->Commitment(i).size(), 32U);
        }
        BOOST_CHECK_THROW(view->Mark(n), std::out_of_range);
        BOOST_CHECK_THROW(view->Commitment(n), std::out_of_range);
        CValidationState state;
        BOOST_CHECK(!CheckTransaction(moved, state, false));
        BOOST_CHECK_EQUAL(state.GetRejectReason(), "bad-tx-version-too-high");
    }
}

BOOST_AUTO_TEST_CASE(envelope)
{
    auto tx = Payment();
    tx.nVersion = 3;
    Reject(tx, "bad-pool-version");
    tx = Payment();
    tx.nType = 1;
    Reject(tx, "bad-pool-type");
    tx = Payment();
    tx.nPoolBranch++;
    Reject(tx, "bad-pool-branch");
    tx = Payment();
    tx.vPoolParts[0].nPool = 3;
    Reject(tx, "bad-pool-id");
    tx = Payment();
    tx.vPoolParts[0].nVariant = 1;
    Reject(tx, "bad-pool-variant");
    tx = Payment();
    tx.vPoolParts.push_back(tx.vPoolParts.front());
    Reject(tx, "bad-pool-count");
    tx.vPoolParts.clear();
    Reject(tx, "bad-pool-count");
}

BOOST_AUTO_TEST_CASE(layout)
{
    Reject(Payment(0), "bad-action-count");
    Reject(Payment(51), "bad-action-count");
    Reject(Payment(2, -1), "bad-proof-size");
    Reject(Payment(2, 1), "bad-proof-size");
    auto tx = Payment();
    auto& data = tx.vPoolParts[0].data;
    const auto good = data;
    data.insert(data.begin(), {253, 2});
    data[2] = 0;
    Reject(tx, "bad-action-count");
    data = good;
    constexpr size_t flags = 1 + 2 * 820;
    constexpr size_t proof = flags + 41;
    data[proof] = 254;
    data.insert(data.begin() + proof + 3, 2, 0);
    Reject(tx, "bad-proof-size");
    data = good;
    data.push_back(0);
    Reject(tx, "trailing-pool-data");
    for (size_t length : {good.size() - 1, proof + 2, flags}) {
        data.resize(length);
        Reject(tx, "truncated-pool-data");
    }
    data.clear();
    Reject(tx, "bad-action-count");
    data = good;
    data[33 + 820] = data[33];
    Reject(tx, "duplicate-mark");
    data = good;
    for (int flag : {0, 4, 9, 17, 33, 65, 129}) {
        data[flags] = flag;
        Reject(tx, "bad-pool-flags");
    }
    std::string reason;
    WriteLE64(data.data() + flags + 1, COIN);
    for (int flag : {1, 2, 3, 5, 6, 7}) {
        data[flags] = flag;
        BOOST_CHECK(CheckPoolParts(CTransaction(tx), COIN, reason));
    }
    for (CAmount balance : {COIN + 1, -COIN - 1, std::numeric_limits<CAmount>::min()}) {
        WriteLE64(data.data() + flags + 1, balance);
        Reject(tx, "bad-pool-balance");
    }
}

BOOST_AUTO_TEST_CASE(every_length)
{
    const auto good = Payment().vPoolParts[0].data;
    std::string reason;
    BOOST_CHECK(IronwoodView::Parse(good, COIN, reason).has_value());
    for (size_t size = 0; size < good.size(); ++size) {
        // An exact heap copy, so that a memory checker sees a read past the end.
        const std::vector<uint8_t> cut(good.begin(), good.begin() + size);
        BOOST_REQUIRE(!IronwoodView::Parse(cut, COIN, reason).has_value());
        BOOST_REQUIRE(!reason.empty());
    }
}

BOOST_AUTO_TEST_CASE(two_readers_agree)
{
    FastRandomContext rng(true);
    size_t yes = 0, no = 0;
    for (size_t n : {1, 2, 3, 28, 50}) {
        const auto good = Payment(n).vPoolParts[0].data;
        const size_t flags = 1 + 820 * n;
        const size_t special[] = {0, 1, 33, flags, flags + 1, flags + 6, flags + 8, flags + 9, flags + 41,
                                  flags + 42, flags + 43, flags + 44, flags + 45, good.size() - 1};
        for (int round = 0; round < 1500; ++round) {
            auto data = good;
            for (uint64_t k = rng.randrange(3) + 1; k > 0; --k) {
                const size_t pos = rng.randrange(4) ? special[rng.randrange(14)] : rng.randrange(data.size());
                if (pos >= data.size()) continue;
                switch (rng.randrange(8)) {
                case 0: data.erase(data.begin() + pos); break;
                case 1: data.insert(data.begin() + pos, rng.randrange(256)); break;
                case 2: data.resize(pos); break;
                case 3: data[pos] = 253 + rng.randrange(3); break;
                default: data[pos] = rng.randrange(16); break;
                }
                if (data.empty()) break;
            }
            std::string reason;
            const auto view = IronwoodView::Parse(data, COIN, reason);
            BOOST_REQUIRE_EQUAL(view.has_value(), StreamReader(data, COIN));
            BOOST_REQUIRE_EQUAL(view.has_value(), reason.empty());
            ++(view.has_value() ? yes : no);
        }
    }
    BOOST_CHECK(yes > 100);
    BOOST_CHECK(no > 100);
}

BOOST_AUTO_TEST_CASE(marks_and_limits)
{
    std::string reason;
    auto data = Payment(50).vPoolParts[0].data;
    data[1 + 820 * 49 + 32] = 0; // the last mark is the first one again
    BOOST_CHECK(!IronwoodView::Parse(data, COIN, reason).has_value());
    BOOST_CHECK_EQUAL(reason, "duplicate-mark");

    data = Payment(1).vPoolParts[0].data;
    const CAmount top = std::numeric_limits<CAmount>::max();
    for (CAmount balance : {top, -top}) {
        WriteLE64(data.data() + 822, balance);
        BOOST_CHECK(IronwoodView::Parse(data, top, reason).has_value());
    }
    WriteLE64(data.data() + 822, std::numeric_limits<CAmount>::min());
    BOOST_CHECK(!IronwoodView::Parse(data, top, reason).has_value());
    WriteLE64(data.data() + 822, 0);
    BOOST_CHECK(IronwoodView::Parse(data, 0, reason).has_value());
    BOOST_CHECK(!IronwoodView::Parse(data, -1, reason).has_value());
}

BOOST_AUTO_TEST_CASE(hostile_counts)
{
    auto tx = Payment();
    tx.vPoolParts.clear();
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
    s << tx;
    const std::string wire = s.str();
    // Replace the empty list by a large count without data.
    for (uint64_t count : {uint64_t{1}, uint64_t{MAX_SIZE}, uint64_t{MAX_SIZE} + 1, std::numeric_limits<uint64_t>::max()}) {
        CDataStream bad(SER_NETWORK, PROTOCOL_VERSION);
        bad.write(wire.data(), wire.size() - 1);
        WriteCompactSize(bad, count);
        CMutableTransaction out;
        BOOST_CHECK_THROW(bad >> out, std::ios_base::failure);
        // One part that claims a large size.
        CDataStream part(SER_NETWORK, PROTOCOL_VERSION);
        part.write(wire.data(), wire.size() - 1);
        part << uint8_t{1} << uint8_t{4} << uint8_t{0};
        WriteCompactSize(part, count);
        BOOST_CHECK_THROW(part >> out, std::ios_base::failure);
    }
}

BOOST_FIXTURE_TEST_CASE(field_order_and_all_versions, BasicTestingSetup)
{
    // Version 4 with a payload: the pool fields come last.
    auto tx = Payment();
    tx.nType = CTransaction::TxType::PROREG;
    tx.extraPayload = std::vector<uint8_t>{0xaa, 0xbb};
    tx.vPoolParts[0].nPool = 0;
    tx.vPoolParts[0].data = {0xcc};
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
    s << tx;
    const std::string tail = "0102aabb504956320100" "0001cc";
    const std::string wire = HexStr(s);
    BOOST_REQUIRE(wire.size() > tail.size());
    BOOST_CHECK_EQUAL(wire.substr(wire.size() - tail.size()), tail);
    CMutableTransaction back;
    s >> back;
    BOOST_CHECK(s.empty() && back.GetHash() == tx.GetHash());

    // No other version writes the fields, and the version rule is the old one.
    for (int version = std::numeric_limits<int16_t>::min(); version <= std::numeric_limits<int16_t>::max(); ++version) {
        CMutableTransaction plain;
        plain.nVersion = version;
        plain.vin.emplace_back(UINT256_ONE, 0);
        plain.vout.emplace_back(1, CScript() << OP_TRUE);
        CMutableTransaction pools(plain);
        pools.nPoolBranch = 1;
        pools.vPoolParts.resize(1);
        BOOST_REQUIRE_EQUAL(plain.GetHash() == pools.GetHash(), version != 4);
        CValidationState state;
        BOOST_REQUIRE_EQUAL(CheckTransaction(CTransaction(plain), state, false), version >= 1 && version <= 3);
        if (version < 1 || version > 3) BOOST_REQUIRE_EQUAL(state.GetRejectReason(), "bad-tx-version-too-high");
    }
}

BOOST_AUTO_TEST_CASE(fuzz_target_runs)
{
    FastRandomContext rng(true);
    CDataStream s(SER_NETWORK, PROTOCOL_VERSION);
    s << int{PROTOCOL_VERSION} << Payment().vPoolParts[0];
    const std::vector<uint8_t> seed(s.begin(), s.end());
    test_one_input(seed);
    test_one_input({});
    for (int i = 0; i < 3000; ++i) {
        auto data = seed;
        for (int k = 0; k < 3; ++k) data[rng.randrange(data.size())] = rng.randrange(256);
        if (rng.randrange(2)) data.resize(rng.randrange(data.size()));
        test_one_input(data);
    }
}

BOOST_AUTO_TEST_SUITE_END()
