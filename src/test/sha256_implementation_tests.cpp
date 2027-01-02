// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "crypto/sha256.h"
#include "test/test_pivx.h"
#include "utilstrencodings.h"

#include <array>
#include <chrono>
#include <stdexcept>
#include <vector>

#include <boost/test/unit_test.hpp>

namespace {
using Digest = std::array<unsigned char, CSHA256::OUTPUT_SIZE>;

Digest HashBytes(const unsigned char* data, size_t len)
{
    Digest hash;
    CSHA256().Write(data, len).Finalize(hash.data());
    return hash;
}

constexpr auto STANDARD_IMPL = sha256_implementation::STANDARD;
constexpr auto AUTO_IMPL = sha256_implementation::USE_ALL;
} // namespace

BOOST_FIXTURE_TEST_SUITE(sha256_implementation_tests, BasicTestingSetup)

BOOST_AUTO_TEST_CASE(block_states_and_padding)
{
    static const char* const states[] = {
        "6a09e667bb67ae853c6ef372a54ff53a510e527f9b05688c1f83d9ab5be0cd19",
        "525fe3fb74db73fc09ad8cc052f58946d95b6e42c930744427c6cf1cfba8f818",
        "3834b2548c1ef4c798ae8c6d8c058c48f5779f66e3222ab9fdf3a2d694a97596",
        "28961c8917b70097622cfae3bdf8f224c001bc6b888a2cdad029061a8ca0e1a4",
        "7e1681d3df8d20c1323c8d518a2433236dbe7d9c1f0f49728bd7feaafac9f38a",
        "9ed480bb6c578b8a8cf43c51ab69261d970e8f46077b45739ffcdd59f2b06343",
        "97b3863c7df4d98f101b12c46b61331daa161076b8dc417f4f8669de07f3f951",
        "f3a228572f690e8eed67f12ad155e4d4daa744c73481e304b4f0b6c109cb3810",
        "af417347af16bc524f11d890f56409ef9f4bd9451e80047c1b9a45a062b9a0e2",
    };
    static const struct {
        size_t len;
        const char* hash;
    } padded[] = {
        {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {1, "e77b9a9ae9e30b0dbdb6f510a264ef9de781501d7b6b92ae89eb059c5ab743db"},
        {55, "8505f38ccb6f75a286101591d6b5f3e6847867e3e703dcfd71441124d00118d5"},
        {56, "f37c351303211d36e5a28251f8e1725789d2a2ed7b469ecd9531db12cd455028"},
        {63, "ba168618ceafbcded5613b5ae273bff1d2e8061b9b169cabdf02f6023cc6a4d9"},
        {64, "a0d687ef74371a82cd2239e27738b294ea0eaab5c721b1d11b16f9fb1522532f"},
        {65, "62534f151038c84925ff4cb6b38a9a4f66cabf925ec5cdc6144c7c6b535f72b7"},
        {119, "c02e775b0d6ae267e658cf0609e57aed0906b1a304a709810dab4e1480398029"},
        {120, "480169894f0bd0eb2cca864ec6e02fc2a04fdee4f970da8166b79fbde325ac0a"},
        {512, "5e47ed9a7786ade6d447893fd723c099232653b68d0239e174a9e79113ad5b2e"},
    };

    for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
        const auto name = SHA256AutoDetect(mode);
        if (mode == STANDARD_IMPL) BOOST_CHECK_EQUAL(name, "standard");
        else BOOST_CHECK(name == "standard" || name == "arm_shani(1way)");

        alignas(16) unsigned char storage[512 + 15];
        for (size_t offset = 0; offset < 16; ++offset) {
            auto* data = storage + offset;
            for (size_t i = 0; i < 512; ++i) {
                data[i] = static_cast<unsigned char>(31 * i + 7 * (i / 64) + 5);
            }
            for (size_t n = 0; n <= 8; ++n) {
                Digest hash;
                CSHA256().Write(data, n * 64).FinalizeNoPadding(hash.data(), false);
                BOOST_CHECK_EQUAL(HexStr(hash), states[n]);
            }
            for (const auto& item : padded) {
                BOOST_CHECK_EQUAL(HexStr(HashBytes(data, item.len)), item.hash);
            }
        }
    }
}

BOOST_AUTO_TEST_CASE(known_hashes_and_compression)
{
    const unsigned char abc[] = "abc";
    const std::vector<unsigned char> million(1000000, 'a');
    const unsigned char zeros[128] = {};
    for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
        SHA256AutoDetect(mode);
        BOOST_CHECK_EQUAL(HexStr(HashBytes(abc, 3)), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        BOOST_CHECK_EQUAL(HexStr(HashBytes(million.data(), million.size())), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

        Digest hash;
        CSHA256 hasher;
        for (int i = 0; i < 64; ++i) hasher.Write(zeros, 1);
        hasher.FinalizeNoPadding(hash.data());
        BOOST_CHECK_EQUAL(HexStr(hash), "da5698be17b9b46962335799779fbeca8ce5d491c0d26243bafef9ea1837a9d8");
        for (size_t len : {0, 63, 65, 128}) {
            BOOST_CHECK_THROW(CSHA256().Write(zeros, len).FinalizeNoPadding(hash.data()), std::length_error);
        }
    }
}

BOOST_AUTO_TEST_CASE(split_writes)
{
    for (size_t len = 0; len <= 1000; ++len) {
        const auto data = InsecureRandBytes(len + 1);
        const size_t split = InsecureRandRange(len + 1);
        Digest expected;
        for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
            SHA256AutoDetect(mode);
            const Digest whole = HashBytes(data.data(), len);
            if (mode == STANDARD_IMPL) expected = whole;
            Digest parts;
            CSHA256().Write(data.data(), split).Write(data.data() + split, len - split).Finalize(parts.data());
            BOOST_CHECK(whole == expected);
            BOOST_CHECK(parts == expected);
        }
    }
}

BOOST_AUTO_TEST_CASE(timings)
{
    using namespace std::chrono;
    const std::vector<unsigned char> data(20000000, 0);
    Digest expected_long, expected_short;
    for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
        const auto name = SHA256AutoDetect(mode);
        const auto start = steady_clock::now();
        const Digest large = HashBytes(data.data(), data.size());
        const auto middle = steady_clock::now();
        Digest small{};
        for (int i = 0; i < 200000; ++i) small = HashBytes(small.data(), small.size());
        const auto end = steady_clock::now();
        BOOST_TEST_MESSAGE(name << " 20000000 bytes " << duration_cast<microseconds>(middle - start).count()
                                << " us, 200000 hashes of 32 bytes " << duration_cast<microseconds>(end - middle).count() << " us");
        if (mode == STANDARD_IMPL) {
            expected_long = large;
            expected_short = small;
        } else {
            BOOST_CHECK(large == expected_long);
            BOOST_CHECK(small == expected_short);
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
