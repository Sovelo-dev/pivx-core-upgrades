// Copyright (c) 2014 The Bitcoin developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef PIVX_CRYPTO_SHA256_H
#define PIVX_CRYPTO_SHA256_H

#include <stdint.h>
#include <stdlib.h>
#include <string>

namespace sha256_implementation {
// Reserve 1 and 2 for SSE4 and AVX2 as in Bitcoin Core.
enum UseImplementation : uint8_t { STANDARD = 0, USE_SHANI = 4, USE_ALL = USE_SHANI };
}

/** Select a tested implementation and return its name for the startup log. */
std::string SHA256AutoDetect(sha256_implementation::UseImplementation use_implementation = sha256_implementation::USE_ALL);

/** A hasher class for SHA-256. */
class CSHA256
{
private:
    uint32_t s[8];
    unsigned char buf[64];
    size_t bytes;

public:
    static const size_t OUTPUT_SIZE = 32;

    CSHA256();
    CSHA256& Write(const unsigned char* data, size_t len);
    void Finalize(unsigned char hash[OUTPUT_SIZE]);
    void FinalizeNoPadding(unsigned char hash[OUTPUT_SIZE], bool enforce_compression = true);
    CSHA256& Reset();
};

#endif // PIVX_CRYPTO_SHA256_H
