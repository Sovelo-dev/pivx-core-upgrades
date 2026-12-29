// Distributed under the MIT software license, see the accompanying file COPYING.
// Layout from Zcash ZIP 229 (final), identifiers from ZIP 248 (draft), MIT.

#include "primitives/transaction.h"
#include "crypto/common.h"

#include <stdexcept>

static constexpr size_t ACTION_SIZE = 820;

Span<const uint8_t> IronwoodView::Mark(size_t i) const
{
    if (i >= count) throw std::out_of_range("Ironwood action");
    return bytes.subspan(1 + ACTION_SIZE * i + 32, 32);
}

Span<const uint8_t> IronwoodView::Commitment(size_t i) const
{
    if (i >= count) throw std::out_of_range("Ironwood action");
    return bytes.subspan(1 + ACTION_SIZE * i + 96, 32);
}

CAmount IronwoodView::Balance() const
{
    return static_cast<CAmount>(ReadLE64(bytes.data() + flagsOffset + 1));
}

Optional<IronwoodView> IronwoodView::Parse(Span<const uint8_t> data, CAmount nMaxMoney, std::string& reason)
{
    reason.clear();
    const auto fail = [&](const char* error) {
        reason = error;
        return nullopt;
    };

    // All permitted counts have a one-byte CompactSize encoding.
    if (data.size() == 0 || data[0] == 0 || data[0] > 50) return fail("bad-action-count");
    const size_t n = data[0];
    const size_t flags = 1 + n * ACTION_SIZE;
    const size_t proof = flags + 1 + 8 + 32;
    const size_t proofSize = 2720 + 2272 * n;
    const size_t prefix = GetSizeOfCompactSize(proofSize);
    if (data.size() < proof + prefix) return fail("truncated-pool-data");

    // The expected proof length always takes either three or five bytes.
    const uint8_t* p = data.data() + proof;
    if (prefix == 3 ? (p[0] != 253 || ReadLE16(p + 1) != proofSize)
                    : (p[0] != 254 || ReadLE32(p + 1) != proofSize)) {
        return fail("bad-proof-size");
    }
    const size_t end = proof + prefix + proofSize + 64 * (n + 1);
    if (data.size() < end) return fail("truncated-pool-data");
    if (data.size() > end) return fail("trailing-pool-data");
    if ((data[flags] & 0xf8) || !(data[flags] & 3)) return fail("bad-pool-flags");

    IronwoodView view(data, n, flags);
    if (nMaxMoney < 0 || view.Balance() < -nMaxMoney || view.Balance() > nMaxMoney) {
        return fail("bad-pool-balance");
    }
    // At most 50 actions. Compare in place without allocating a set.
    for (size_t i = 1; i < n; ++i) {
        for (size_t j = 0; j < i; ++j) {
            if (view.Mark(i) == view.Mark(j)) return fail("duplicate-mark");
        }
    }
    return view;
}

bool CheckPoolParts(const CTransaction& tx, CAmount nMaxMoney, std::string& strReason)
{
    const auto fail = [&](const char* error) {
        strReason = error;
        return false;
    };
    if (!tx.IsPoolsVersion()) return fail("bad-pool-version");
    if (!tx.IsNormalType()) return fail("bad-pool-type");
    if (tx.nPoolBranch != 0x32564950) return fail("bad-pool-branch"); // PIV2
    if (tx.vPoolParts.size() != 1) return fail("bad-pool-count");
    const auto& part = tx.vPoolParts.front();
    if (part.nPool != 4) return fail("bad-pool-id");
    if (part.nVariant != 0) return fail("bad-pool-variant");
    return IronwoodView::Parse(part.data, nMaxMoney, strReason).has_value();
}
