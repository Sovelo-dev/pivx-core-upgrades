// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_UNIFIEDADDRESS_H
#define PIVX_UNIFIEDADDRESS_H

#include "sapling/address.h"
#include "script/standard.h"

#include <map>
#include <string>
#include <vector>

class CChainParams;

bool F4Jumble(std::vector<unsigned char>& data);
bool F4JumbleInv(std::vector<unsigned char>& data);

using UnifiedParts = std::map<uint32_t, std::vector<unsigned char>>;

// ZIP 316 format with an explicit lowercase name. Network policy is applied below.
std::string EncodeUnifiedParts(const UnifiedParts& parts, const std::string& name);
bool DecodeUnifiedParts(const std::string& str, const std::string& name, UnifiedParts& parts, std::string& error);

class UnifiedAddress
{
    UnifiedParts parts;
    friend bool DecodeUnifiedAddress(const std::string&, const CChainParams&, UnifiedAddress&, std::string&);
    friend std::string EncodeUnifiedAddress(const UnifiedAddress&, const CChainParams&);

public:
    bool AddTransparent(const CTxDestination& dest);
    bool AddShield(const libzcash::SaplingPaymentAddress& addr);
    CTxDestination GetTransparent() const;
    Optional<libzcash::SaplingPaymentAddress> GetShield() const;
    size_t CountUnknown() const;
};

bool HasUnifiedName(const std::string& str, const CChainParams& params);
std::string EncodeUnifiedAddress(const UnifiedAddress& address, const CChainParams& params);
// A good address may hold no part that this program can pay. Ask GetShield() and GetTransparent() first.
bool DecodeUnifiedAddress(const std::string& str, const CChainParams& params, UnifiedAddress& address, std::string& error);

#endif // PIVX_UNIFIEDADDRESS_H
