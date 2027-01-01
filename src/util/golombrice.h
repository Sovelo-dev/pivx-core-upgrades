// Copyright (c) 2018-2020 The Bitcoin Core developers
// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_UTIL_GOLOMBRICE_H
#define PIVX_UTIL_GOLOMBRICE_H

#include <algorithm>
#include <cstdint>
#include <ios>
#include <stdexcept>

// BIP 158, adapted from Bitcoin Core 0.21.0.
template <typename Writer>
void GolombRiceEncode(Writer& writer, uint8_t P, uint64_t x)
{
    if (P >= 64) throw std::out_of_range("Invalid Golomb-Rice parameter");
    uint64_t quotient = x >> P;
    while (quotient) {
        const int bits = std::min<uint64_t>(quotient, 64);
        writer.Write(UINT64_MAX, bits);
        quotient -= bits;
    }
    writer.Write(0, 1);
    writer.Write(x, P);
}

template <typename Reader>
uint64_t GolombRiceDecode(Reader& reader, uint8_t P)
{
    if (P >= 64) throw std::out_of_range("Invalid Golomb-Rice parameter");
    uint64_t quotient = 0;
    while (reader.Read(1)) {
        if (quotient == (UINT64_MAX >> P)) throw std::ios_base::failure("Golomb-Rice overflow");
        ++quotient;
    }
    return (quotient << P) | reader.Read(P);
}

#endif // PIVX_UTIL_GOLOMBRICE_H
