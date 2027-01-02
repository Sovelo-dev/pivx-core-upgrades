// Copyright (c) 2018-2020 The Bitcoin Core developers
// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "blockfilter.h"

#include "coins.h"
#include "crypto/siphash.h"
#include "hash.h"
#include "primitives/block.h"
#include "streams.h"
#include "undo.h"
#include "util/golombrice.h"

#include <algorithm>
#include <utility>

static GCSFilter::Params CheckedParams(const GCSFilter::Params& params)
{
    if (params.m_P >= 64 || params.m_M == 0) throw std::invalid_argument("Invalid GCS parameters");
    return params;
}

uint64_t GCSFilter::HashToRange(const Element& element) const
{
    const uint64_t hash = CSipHasher(m_params.m_siphash_k0, m_params.m_siphash_k1)
                              .Write(element.data(), element.size()).Finalize();

    // High half of hash * F. Carry the middle 32-bit column into the high half.
    const uint64_t a = hash >> 32, b = uint32_t(hash);
    const uint64_t c = m_F >> 32, d = uint32_t(m_F);
    const uint64_t ad = a * d, bc = b * c;
    const uint64_t middle = ((b * d) >> 32) + uint32_t(ad) + uint32_t(bc);
    return a * c + (ad >> 32) + (bc >> 32) + (middle >> 32);
}

std::vector<uint64_t> GCSFilter::SortedHashes(const ElementSet& elements) const
{
    std::vector<uint64_t> hashes;
    hashes.reserve(elements.size());
    for (const auto& element : elements) hashes.push_back(HashToRange(element));
    std::sort(hashes.begin(), hashes.end());
    return hashes;
}

GCSFilter::GCSFilter(const Params& params, const ElementSet& elements) : m_params(CheckedParams(params))
{
    if (elements.size() > MAX_SIZE) throw std::ios_base::failure("Too many filter elements");
    m_N = elements.size();
    m_F = uint64_t{m_N} * params.m_M;

    CVectorWriter stream(SER_NETWORK, 0, m_encoded, 0);
    WriteCompactSize(stream, m_N);
    BitStreamWriter<CVectorWriter> writer(stream);
    uint64_t previous = 0;
    for (uint64_t value : SortedHashes(elements)) {
        GolombRiceEncode(writer, params.m_P, value - previous);
        previous = value;
    }
    writer.Flush();
}

GCSFilter::GCSFilter(const Params& params, std::vector<unsigned char> encoded)
    : m_params(CheckedParams(params)), m_encoded(std::move(encoded))
{
    CDataStream stream(m_encoded, SER_NETWORK, 0);
    m_N = ReadCompactSize(stream);
    m_F = uint64_t{m_N} * params.m_M;

    BitStreamReader<CDataStream> reader(stream);
    uint64_t value = 0;
    for (uint32_t i = 0; i < m_N; ++i) {
        const uint64_t delta = GolombRiceDecode(reader, params.m_P);
        if (delta >= m_F - value) throw std::ios_base::failure("Filter value out of range");
        value += delta;
    }
    if (!stream.empty()) throw std::ios_base::failure("Excess filter data");
}

bool GCSFilter::MatchInternal(const uint64_t* query, size_t count) const
{
    if (count == 0 || m_N == 0) return false;
    CDataStream stream(m_encoded, SER_NETWORK, 0);
    ReadCompactSize(stream);
    BitStreamReader<CDataStream> reader(stream);
    uint64_t value = 0;
    size_t pos = 0;
    for (uint32_t i = 0; i < m_N; ++i) {
        value += GolombRiceDecode(reader, m_params.m_P);
        while (query[pos] < value) {
            if (++pos == count) return false;
        }
        if (query[pos] == value) return true;
    }
    return false;
}

bool GCSFilter::Match(const Element& element) const
{
    const uint64_t hash = HashToRange(element);
    return MatchInternal(&hash, 1);
}

bool GCSFilter::MatchAny(const ElementSet& elements) const
{
    const auto hashes = SortedHashes(elements);
    return MatchInternal(hashes.data(), hashes.size());
}

GCSFilter::Params BasicFilterParams(const uint256& block_hash)
{
    return {block_hash.GetUint64(0), block_hash.GetUint64(1), BASIC_FILTER_P, BASIC_FILTER_M};
}

GCSFilter BasicBlockFilter(const CBlock& block, const CBlockUndo& block_undo)
{
    GCSFilter::ElementSet elements;
    for (const auto& tx : block.vtx) {
        for (const auto& output : tx->vout) {
            const auto& script = output.scriptPubKey;
            if (!script.empty() && script[0] != OP_RETURN) elements.emplace(script.begin(), script.end());
        }
    }
    for (const auto& undo : block_undo.vtxundo) {
        for (const auto& coin : undo.vprevout) {
            const auto& script = coin.out.scriptPubKey;
            if (!script.empty()) elements.emplace(script.begin(), script.end());
        }
    }
    return GCSFilter(BasicFilterParams(block.GetHash()), elements);
}

// BIP 157 Filter Headers, adapted from Bitcoin Core 0.21.0 (MIT).
uint256 BlockFilterHash(const std::vector<unsigned char>& encoded)
{
    return Hash(encoded.begin(), encoded.end());
}

uint256 BlockFilterHeader(const uint256& hash, const uint256& prev_header)
{
    return Hash(hash.begin(), hash.end(), prev_header.begin(), prev_header.end());
}

uint256 BlockFilterHeader(const GCSFilter& filter, const uint256& prev_header)
{
    return BlockFilterHeader(BlockFilterHash(filter.GetEncoded()), prev_header);
}
