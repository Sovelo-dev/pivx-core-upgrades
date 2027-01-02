// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

// Unified address encoding and F4Jumble from ZIP 316, revision 2 (MIT).
#include "unifiedaddress.h"

#include "bech32.h"
#include "chainparams.h"
#include "streams.h"
#include "utilstrencodings.h"

#include <algorithm>
#include <librustzcash.h>
#include <sodium.h>

namespace {
using Bytes = std::vector<unsigned char>;
constexpr size_t MIN_BYTES = 38;
constexpr size_t MAX_BYTES = 512;
constexpr size_t NAME_BYTES = 16;
constexpr uint32_t KEY_HASH = 0;
constexpr uint32_t SCRIPT_HASH = 1;
constexpr uint32_t SAPLING = 2;
constexpr uint32_t ORCHARD = 3;
constexpr auto BECH32M = bech32::Encoding::BECH32M;
constexpr auto WRONG_PARTS = "Wrong parts";
constexpr auto WRONG_NETWORK = "Not a unified address of this network";
constexpr auto WRONG_ENCODING = "Wrong letter or checksum";

// G produces full blocks even for a short last block. H uses the exact left length.
bool XorHash(unsigned char* out, size_t len, const unsigned char* in, size_t inLen,
             unsigned char function, unsigned char round)
{
    unsigned char personal[16] = "UA_F4Jumble_";
    personal[12] = function;
    personal[13] = round;
    unsigned char block[64];
    const size_t hashLen = function == 'G' ? sizeof(block) : len;
    for (size_t offset = 0; offset < len; offset += sizeof(block)) {
        const size_t j = offset / sizeof(block);
        personal[14] = j & 0xff;
        personal[15] = j >> 8;
        crypto_generichash_blake2b_state state;
        if (crypto_generichash_blake2b_init_salt_personal(&state, nullptr, 0, hashLen, nullptr, personal) ||
            crypto_generichash_blake2b_update(&state, in, inLen) ||
            crypto_generichash_blake2b_final(&state, block, hashLen)) return false;
        for (size_t k = 0; k < std::min(len - offset, sizeof(block)); ++k) out[offset + k] ^= block[k];
    }
    return true;
}

bool Jumble(Bytes& data, bool inverse)
{
    if (data.size() < MIN_BYTES || data.size() > MAX_BYTES) return false;
    const size_t l = std::min<size_t>(64, data.size() / 2);
    const size_t r = data.size() - l;
    auto* a = data.data();
    auto* b = a + l;
    auto g = [&](unsigned char i) { return XorHash(b, r, a, l, 'G', i); };
    auto h = [&](unsigned char i) { return XorHash(a, l, b, r, 'H', i); };
    if (inverse) return h(1) && g(1) && h(0) && g(0);
    return g(0) && h(0) && g(1) && h(1);
}

bool ValidShield(const libzcash::SaplingPaymentAddress& addr)
{
    uint256 result;
    return librustzcash_check_diversifier(addr.d.data()) &&
           addr.pk_d != UINT256_ONE &&
           librustzcash_sapling_ka_agree(addr.pk_d.begin(), UINT256_ONE.begin(), result.begin());
}

libzcash::SaplingPaymentAddress ReadShield(const Bytes& bytes)
{
    CDataStream stream(bytes, SER_NETWORK, PROTOCOL_VERSION);
    libzcash::SaplingPaymentAddress addr;
    stream >> addr;
    return addr;
}

bool HasTransparent(const UnifiedParts& parts)
{
    return parts.count(KEY_HASH) || parts.count(SCRIPT_HASH);
}

const char* PartsError(const UnifiedParts& parts)
{
    if (parts.count(KEY_HASH) && parts.count(SCRIPT_HASH)) return WRONG_PARTS;
    bool receiver = false;
    for (const auto& part : parts) {
        const auto type = part.first;
        const auto& bytes = part.second;
        if (type > MAX_SIZE || bytes.size() > MAX_BYTES) return WRONG_PARTS;
        if (type >= 0xe0 && type <= 0xfc) return "This address needs a newer version of the program";
        if (type >= 0xc0 && type <= 0xdf) continue; // Metadata alone cannot receive payments.
        receiver = true;
        switch (type) {
        case KEY_HASH:
        case SCRIPT_HASH:
            if (bytes.size() != 20) return WRONG_PARTS;
            break;
        case SAPLING:
            if (bytes.size() != libzcash::SerializedSaplingPaymentAddressSize ||
                !ValidShield(ReadShield(bytes))) return WRONG_PARTS;
            break;
        case ORCHARD:
            // Preserve the planned pool as opaque data.
            if (bytes.size() != 43) return WRONG_PARTS;
            break;
        case 4:
            return WRONG_PARTS;
        }
    }
    return receiver ? nullptr : WRONG_PARTS;
}

bool ValidName(const std::string& name)
{
    return !name.empty() && name.size() <= NAME_BYTES && name == ToLower(name) &&
           std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= 33 && c <= 126; });
}

Bytes PaddedName(const std::string& name)
{
    Bytes padding(name.begin(), name.end());
    padding.resize(NAME_BYTES);
    return padding;
}

std::string AddressName(const std::string& str)
{
    const auto pos = str.rfind('1');
    return pos <= NAME_BYTES ? ToLower(str.substr(0, pos)) : std::string{};
}

bool Fail(std::string& error, const char* message)
{
    error = message;
    return false;
}
} // namespace

bool F4Jumble(Bytes& data) { return Jumble(data, false); }
bool F4JumbleInv(Bytes& data) { return Jumble(data, true); }

bool UnifiedAddress::AddTransparent(const CTxDestination& dest)
{
    if (HasTransparent(parts)) return false;
    if (const auto* key = boost::get<CKeyID>(&dest)) {
        parts.emplace(KEY_HASH, Bytes(key->begin(), key->end()));
    } else if (const auto* script = boost::get<CScriptID>(&dest)) {
        parts.emplace(SCRIPT_HASH, Bytes(script->begin(), script->end()));
    } else {
        return false;
    }
    return true;
}

bool UnifiedAddress::AddShield(const libzcash::SaplingPaymentAddress& addr)
{
    if (parts.count(SAPLING) || !ValidShield(addr)) return false;
    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    stream << addr;
    parts.emplace(SAPLING, Bytes(stream.begin(), stream.end()));
    return true;
}

CTxDestination UnifiedAddress::GetTransparent() const
{
    if (parts.count(KEY_HASH)) return CKeyID(uint160(parts.at(KEY_HASH)));
    if (parts.count(SCRIPT_HASH)) return CScriptID(uint160(parts.at(SCRIPT_HASH)));
    return CNoDestination();
}

Optional<libzcash::SaplingPaymentAddress> UnifiedAddress::GetShield() const
{
    if (!parts.count(SAPLING)) return nullopt;
    return ReadShield(parts.at(SAPLING));
}

size_t UnifiedAddress::CountUnknown() const
{
    return parts.size() - parts.count(KEY_HASH) - parts.count(SCRIPT_HASH) - parts.count(SAPLING);
}

std::string EncodeUnifiedParts(const UnifiedParts& parts, const std::string& name)
{
    if (!ValidName(name) || PartsError(parts)) return {};
    CDataStream stream(SER_NETWORK, PROTOCOL_VERSION);
    for (const auto& part : parts) {
        WriteCompactSize(stream, part.first);
        stream << part.second; // Vector serialization prefixes a CompactSize length.
        if (stream.size() > MAX_BYTES - NAME_BYTES) return {};
    }
    Bytes data(stream.begin(), stream.end());
    const auto padding = PaddedName(name);
    data.insert(data.end(), padding.begin(), padding.end());
    if (!F4Jumble(data)) return {};
    Bytes words;
    ConvertBits<8, 5, true>([&](unsigned char c) { words.push_back(c); }, data.begin(), data.end());
    return bech32::Encode(name, words, BECH32M);
}

bool DecodeUnifiedParts(const std::string& str, const std::string& name, UnifiedParts& parts, std::string& error)
{
    error.clear();
    if (!ValidName(name) || AddressName(str) != name) return Fail(error, WRONG_NETWORK);
    const auto decoded = bech32::Decode(str, BECH32M);
    Bytes data;
    if (decoded.first != name ||
        !ConvertBits<5, 8, false>([&](unsigned char c) { data.push_back(c); }, decoded.second.begin(), decoded.second.end()))
        return Fail(error, WRONG_ENCODING);
    if (!F4JumbleInv(data)) return Fail(error, "Wrong length");
    const auto padding = PaddedName(name);
    if (!std::equal(padding.begin(), padding.end(), data.end() - NAME_BYTES))
        return Fail(error, "Wrong name inside the address");
    data.resize(data.size() - NAME_BYTES);
    CDataStream stream(data, SER_NETWORK, PROTOCOL_VERSION);
    UnifiedParts parsed;
    try {
        while (!stream.empty()) {
            const auto type = ReadCompactSize(stream);
            const auto length = ReadCompactSize(stream);
            if ((!parsed.empty() && type <= parsed.rbegin()->first) || length > stream.size())
                return Fail(error, WRONG_PARTS);
            parsed.emplace(type, Bytes(stream.begin(), stream.begin() + length));
            stream.ignore(length);
        }
    } catch (const std::ios_base::failure&) {
        return Fail(error, WRONG_PARTS);
    }
    if (const char* reason = PartsError(parsed)) return Fail(error, reason);
    parts = std::move(parsed);
    return true;
}

bool HasUnifiedName(const std::string& str, const CChainParams& params)
{
    const auto name = AddressName(str);
    return name == params.Bech32HRP(CChainParams::UNIFIED_SHIELD_ADDRESS) ||
           name == params.Bech32HRP(CChainParams::UNIFIED_TRANSPARENT_ADDRESS);
}

std::string EncodeUnifiedAddress(const UnifiedAddress& address, const CChainParams& params)
{
    const auto type = HasTransparent(address.parts) ? CChainParams::UNIFIED_TRANSPARENT_ADDRESS :
                                                      CChainParams::UNIFIED_SHIELD_ADDRESS;
    return EncodeUnifiedParts(address.parts, params.Bech32HRP(type));
}

bool DecodeUnifiedAddress(const std::string& str, const CChainParams& params, UnifiedAddress& address, std::string& error)
{
    if (!HasUnifiedName(str, params)) return Fail(error, WRONG_NETWORK);
    const auto name = AddressName(str);
    UnifiedParts parts;
    if (!DecodeUnifiedParts(str, name, parts, error)) return false;
    if (name == params.Bech32HRP(CChainParams::UNIFIED_SHIELD_ADDRESS) && HasTransparent(parts))
        return Fail(error, WRONG_PARTS);
    address.parts = std::move(parts);
    return true;
}
