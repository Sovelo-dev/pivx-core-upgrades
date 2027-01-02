// Copyright (c) 2018-2020 The Bitcoin Core developers
// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_BLOCKFILTER_H
#define PIVX_BLOCKFILTER_H

#include "uint256.h"

#include <cstdint>
#include <set>
#include <vector>

class CBlock;
class CBlockUndo;

/** BIP 158 Golomb-coded set, adapted from Bitcoin Core 0.21.0. */
class GCSFilter
{
public:
    struct Params {
        uint64_t m_siphash_k0;
        uint64_t m_siphash_k1;
        uint8_t m_P;
        uint32_t m_M;
    };

    using Element = std::vector<unsigned char>;
    using ElementSet = std::set<Element>;

    GCSFilter(const Params& params, const ElementSet& elements);
    GCSFilter(const Params& params, std::vector<unsigned char> encoded);

    uint32_t GetN() const { return m_N; }
    const std::vector<unsigned char>& GetEncoded() const { return m_encoded; }

    /** A match only means the block should be checked. */
    bool Match(const Element& element) const;
    bool MatchAny(const ElementSet& elements) const;

private:
    Params m_params;
    uint32_t m_N;
    uint64_t m_F;
    std::vector<unsigned char> m_encoded;

    uint64_t HashToRange(const Element& element) const;
    std::vector<uint64_t> SortedHashes(const ElementSet& elements) const;
    bool MatchInternal(const uint64_t* query, size_t count) const;
};

static constexpr uint8_t BASIC_FILTER_P = 19;
static constexpr uint32_t BASIC_FILTER_M = 784931;

GCSFilter::Params BasicFilterParams(const uint256& block_hash);
GCSFilter BasicBlockFilter(const CBlock& block, const CBlockUndo& block_undo);

uint256 BlockFilterHash(const std::vector<unsigned char>& encoded);
uint256 BlockFilterHeader(const uint256& hash, const uint256& prev_header);
uint256 BlockFilterHeader(const GCSFilter& filter, const uint256& prev_header);

#endif // PIVX_BLOCKFILTER_H
