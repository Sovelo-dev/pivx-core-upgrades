// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_PRIMITIVES_POOLPART_H
#define PIVX_PRIMITIVES_POOLPART_H

#include "amount.h"
#include "memusage.h"
#include "optional.h"
#include "serialize.h"
#include "span.h"

#include <string>
#include <vector>

class CTransaction;

struct PoolPart
{
    uint8_t nPool{0};
    uint8_t nVariant{0};
    std::vector<uint8_t> data;

    SERIALIZE_METHODS(PoolPart, obj) { READWRITE(obj.nPool, obj.nVariant, obj.data); }
    size_t DynamicMemoryUsage() const { return memusage::DynamicUsage(data); }
};

/** Keep the backing bytes alive and unchanged while using the view. */
class IronwoodView
{
    Span<const uint8_t> bytes;
    size_t count;
    size_t flagsOffset;
    IronwoodView(Span<const uint8_t> data, size_t n, size_t offset)
        : bytes(data), count(n), flagsOffset(offset) {}

public:
    static Optional<IronwoodView> Parse(Span<const uint8_t> data, CAmount nMaxMoney, std::string& reason);
    size_t Count() const { return count; }
    Span<const uint8_t> Mark(size_t i) const;
    Span<const uint8_t> Commitment(size_t i) const;
    Span<const uint8_t> Anchor() const { return bytes.subspan(flagsOffset + 9, 32); }
    CAmount Balance() const;
};

// Format checks only. No proof or signature verification.
bool CheckPoolParts(const CTransaction& tx, CAmount nMaxMoney, std::string& strReason);

#endif
