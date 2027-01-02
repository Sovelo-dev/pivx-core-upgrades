// Copyright (c) 2027 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "arith_uint256.h"
#include "crypto/sha256.h"
#include "test/test_pivx.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <boost/test/unit_test.hpp>

namespace {
using Digest = std::array<unsigned char, CSHA256::OUTPUT_SIZE>;

/** The first 32 bits behind the point of the square root (power 2) or the cube root (power 3). */
uint32_t RootBits(uint32_t prime, int power)
{
    const arith_uint256 target = arith_uint256(prime) << (32 * power);
    uint64_t root = 0;
    for (int bit = 36; bit >= 0; --bit) {
        const uint64_t candidate = root | (uint64_t{1} << bit);
        arith_uint256 value(candidate);
        for (int i = 1; i < power; ++i) value *= arith_uint256(candidate);
        if (value <= target) root = candidate;
    }
    return static_cast<uint32_t>(root);
}

/** SHA-256 word by word as the standard describes it. It shares no code and no table with the program. */
class Reference
{
    std::array<uint32_t, 64> k;
    std::array<uint32_t, 8> start;

    static uint32_t Rotate(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

public:
    Reference()
    {
        size_t found = 0;
        for (uint32_t n = 2; found < k.size(); ++n) {
            bool prime = true;
            for (uint32_t d = 2; d * d <= n; ++d) prime = prime && n % d != 0;
            if (!prime) continue;
            if (found < start.size()) start[found] = RootBits(n, 2);
            k[found++] = RootBits(n, 3);
        }
    }

    Digest Blocks(const std::vector<unsigned char>& data) const
    {
        std::array<uint32_t, 8> state = start;
        for (size_t pos = 0; pos + 64 <= data.size(); pos += 64) {
            uint32_t w[64];
            for (size_t i = 0; i < 64; ++i) {
                if (i < 16) {
                    const unsigned char* p = data.data() + pos + 4 * i;
                    w[i] = uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | uint32_t{p[3]};
                } else {
                    const uint32_t x = w[i - 15], y = w[i - 2];
                    w[i] = w[i - 16] + w[i - 7] + (Rotate(x, 7) ^ Rotate(x, 18) ^ (x >> 3)) +
                           (Rotate(y, 17) ^ Rotate(y, 19) ^ (y >> 10));
                }
            }
            std::array<uint32_t, 8> v = state;
            for (size_t i = 0; i < 64; ++i) {
                const uint32_t t1 = v[7] + (Rotate(v[4], 6) ^ Rotate(v[4], 11) ^ Rotate(v[4], 25)) +
                                    ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
                const uint32_t t2 = (Rotate(v[0], 2) ^ Rotate(v[0], 13) ^ Rotate(v[0], 22)) +
                                    ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
                v = {t1 + t2, v[0], v[1], v[2], v[3] + t1, v[4], v[5], v[6]};
            }
            for (size_t i = 0; i < 8; ++i) state[i] += v[i];
        }
        Digest out;
        for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<unsigned char>(state[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }

    Digest Hash(std::vector<unsigned char> data) const
    {
        const uint64_t bits = uint64_t{data.size()} * 8;
        data.push_back(0x80);
        while (data.size() % 64 != 56) data.push_back(0);
        for (int shift = 56; shift >= 0; shift -= 8) data.push_back(static_cast<unsigned char>(bits >> shift));
        return Blocks(data);
    }
};

Digest HashBytes(const unsigned char* data, size_t len)
{
    Digest hash;
    CSHA256().Write(data, len).Finalize(hash.data());
    return hash;
}

constexpr auto STANDARD_IMPL = sha256_implementation::STANDARD;
constexpr auto AUTO_IMPL = sha256_implementation::USE_ALL;

/** Puts the choice back, also when a check throws. */
struct ReferenceSetup : public BasicTestingSetup {
    const Reference reference;
    ~ReferenceSetup() { SHA256AutoDetect(); }
};
} // namespace

BOOST_FIXTURE_TEST_SUITE(sha256_reference_tests, ReferenceSetup)

BOOST_AUTO_TEST_CASE(both_forms_agree_with_the_standard)
{
    std::vector<std::vector<unsigned char>> inputs;
    for (size_t len = 0; len <= 260; ++len) inputs.push_back(InsecureRandBytes(len));
    for (size_t blocks : {16, 17, 63, 64, 65, 1000}) {
        inputs.push_back(InsecureRandBytes(blocks * 64));
        inputs.emplace_back(blocks * 64 + 1, 0xff);
        inputs.emplace_back(blocks * 64 - 1, 0x80);
    }
    for (const auto& input : inputs) {
        const Digest expected = reference.Hash(input);
        for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
            SHA256AutoDetect(mode);
            BOOST_CHECK_MESSAGE(HashBytes(input.data(), input.size()) == expected, "length " << input.size());
        }
    }
}

BOOST_AUTO_TEST_CASE(change_of_form_and_copies_inside_one_hash)
{
    for (int round = 0; round < 300; ++round) {
        const auto data = InsecureRandBytes(1 + InsecureRandRange(3000));
        const Digest expected = reference.Hash(data);
        CSHA256 hasher;
        size_t pos = 0;
        while (pos < data.size()) {
            SHA256AutoDetect(InsecureRandBool() ? STANDARD_IMPL : AUTO_IMPL);
            const size_t len = std::min<size_t>(data.size() - pos, InsecureRandRange(200));
            hasher.Write(data.data() + pos, len);
            pos += len;
            hasher.Write(nullptr, 0);
            // What a copy does must not reach the first one.
            CSHA256 copy(hasher);
            copy.Write(data.data(), data.size());
        }
        Digest hash;
        hasher.Finalize(hash.data());
        BOOST_CHECK(hash == expected);
        hasher.Reset().Write(data.data(), data.size()).Finalize(hash.data());
        BOOST_CHECK(hash == expected);
    }
}

BOOST_AUTO_TEST_CASE(change_of_form_while_other_threads_hash)
{
    const auto data = InsecureRandBytes(64 * 9 + 13);
    const Digest expected = reference.Hash(data);
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::atomic<int> done{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; ++i) {
        threads.emplace_back([&] {
            do {
                if (HashBytes(data.data(), data.size()) != expected) ++wrong;
                ++done;
            } while (!stop);
        });
    }
    for (int i = 0; i < 2000; ++i) SHA256AutoDetect(i % 2 ? AUTO_IMPL : STANDARD_IMPL);
    stop = true;
    for (auto& thread : threads) thread.join();
    BOOST_CHECK_EQUAL(wrong.load(), 0);
    BOOST_CHECK(done.load() >= 3);
}

#ifndef WIN32
BOOST_AUTO_TEST_CASE(no_read_outside_the_input)
{
    // The input lies between two pages that nobody may read. One byte too far stops the program.
    const size_t page = sysconf(_SC_PAGESIZE);
    void* mapped = mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    BOOST_REQUIRE(mapped != MAP_FAILED);
    unsigned char* const first = static_cast<unsigned char*>(mapped) + page;
    const auto data = InsecureRandBytes(page);
    std::copy(data.begin(), data.end(), first);
    BOOST_REQUIRE_EQUAL(mprotect(first - page, page, PROT_NONE), 0);
    BOOST_REQUIRE_EQUAL(mprotect(first + page, page, PROT_NONE), 0);
    for (auto mode : {STANDARD_IMPL, AUTO_IMPL}) {
        SHA256AutoDetect(mode);
        for (size_t len = 0; len <= 300; ++len) {
            BOOST_CHECK(HashBytes(first, len) == reference.Hash({data.begin(), data.begin() + len}));
            BOOST_CHECK(HashBytes(first + page - len, len) == reference.Hash({data.end() - len, data.end()}));
        }
        BOOST_CHECK(HashBytes(first, page) == reference.Hash(data));
    }
    BOOST_CHECK_EQUAL(munmap(mapped, 3 * page), 0);
}
#endif

BOOST_AUTO_TEST_SUITE_END()
