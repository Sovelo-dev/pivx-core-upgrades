// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#include "privatebroadcast.h"
#include "masternodeman.h"
#include "netbase.h"
#include "netmessagemaker.h"
#include "random.h"
#include "shutdown.h"
#include "timedata.h"
#include "utiltime.h"

#include <future>

PrivateConversation::PrivateConversation(CTransactionRef txIn) : tx(std::move(txIn))
{
    const int64_t time = ((GetAdjustedTime() + 5) / 10) * 10;
    const std::array<unsigned char, 52> addresses{};
    FastRandomContext rng;
    ping = rng.rand64();
    Queue(CNetMsgMaker(INIT_PROTO_VERSION).Make(NetMsgType::VERSION, PROTOCOL_VERSION,
          uint64_t{0}, time, addresses, rng.rand64(), std::string{}, int32_t{0}, false));
}

void PrivateConversation::Queue(CSerializedNetMsg msg)
{
    CMessageHeader hdr(Params().MessageStart(), msg.command.c_str(), msg.data.size());
    const auto hash = Hash(msg.data.begin(), msg.data.end());
    memcpy(hdr.pchChecksum, hash.begin(), CMessageHeader::CHECKSUM_SIZE);
    CVectorWriter{SER_NETWORK, INIT_PROTO_VERSION, output, output.size(), hdr};
    output.insert(output.end(), msg.data.begin(), msg.data.end());
}

std::vector<unsigned char> PrivateConversation::TakeOutput()
{
    std::vector<unsigned char> bytes;
    bytes.swap(output);
    return bytes;
}

size_t PrivateConversation::Receive(const char* data, size_t size)
{
    if (Failed() || Confirmed() || !size) return 0;
    if (!message) message = std::make_unique<CNetMessage>(Params().MessageStart(), SER_NETWORK, INIT_PROTO_VERSION);
    constexpr size_t limit = 100000;
    const unsigned int count = std::min(size, limit - received);
    int n = message->in_data ? message->readData(data, count) : message->readHeader(data, count);
    if (n <= 0) {
        state = State::FAILED;
        return 0;
    }
    received += n;
    const auto& hdr = message->hdr;
    if (message->in_data && (!hdr.IsValid(Params().MessageStart()) ||
            hdr.nMessageSize - message->nDataPos > limit - received)) {
        state = State::FAILED;
    } else if (message->complete()) {
        try {
            if (memcmp(hdr.pchChecksum, message->GetMessageHash().begin(), CMessageHeader::CHECKSUM_SIZE) ||
                !Process()) state = State::FAILED;
        } catch (const std::ios_base::failure&) {
            state = State::FAILED;
        }
        message.reset();
    }
    return n;
}

bool PrivateConversation::Process()
{
    auto& stream = message->vRecv;
    const auto command = message->hdr.GetCommand();
    CNetMsgMaker maker(PROTOCOL_VERSION);
    if (command == NetMsgType::VERSION) {
        if (state != State::VERSION) return false;
        int32_t version, height;
        std::string name;
        uint8_t relay;
        stream >> version;
        stream.ignore(8 + 8 + 52 + 8); // services, time, addresses and nonce
        stream >> LIMITED_STRING(name, MAX_SUBVERSION_LENGTH) >> height >> relay;
        if (version < ActiveProtocol() || relay != 1) return false;
        Queue(maker.Make(NetMsgType::VERACK));
        state = State::VERACK;
    } else if (command == NetMsgType::VERACK) {
        if (state != State::VERACK || !stream.empty()) return false;
        Queue(maker.Make(NetMsgType::INV, std::vector<CInv>{{MSG_TX, tx->GetHash()}}));
        state = State::REQUEST;
    } else if (command == NetMsgType::GETDATA) {
        if (state != State::REQUEST || ReadCompactSize(stream) != 1) return false;
        CInv inv;
        stream >> inv;
        if (!stream.empty() || inv.type != MSG_TX || inv.hash != tx->GetHash()) return false;
        Queue(maker.Make(NetMsgType::TX, *tx));
        Queue(maker.Make(NetMsgType::PING, ping));
        state = State::PONG;
    } else if (command == NetMsgType::PONG && state == State::PONG) {
        uint64_t nonce;
        stream >> nonce;
        if (nonce == ping && stream.empty()) state = State::DONE;
    }
    return true;
}

static constexpr int CONNECTIONS = 3;

static bool IsPrivateBroadcastReady(std::string& error, std::vector<CService>& addresses)
{
    proxyType proxy;
    if (!g_connman || !g_connman->GetNetworkActive())
        error = "Network is disabled";
    else if (!IsReachable(NET_ONION) || !GetProxy(NET_ONION, proxy))
        error = "No Tor proxy available";
    else {
        addresses = mnodeman.GetTorAddresses();
        if (addresses.size() >= CONNECTIONS) return true;
        error = "Need at least three Tor masternodes";
    }
    return false;
}

bool IsPrivateBroadcastReady(std::string& error)
{
    std::vector<CService> addresses;
    return IsPrivateBroadcastReady(error, addresses);
}

static bool CanContinue()
{
    return !ShutdownRequested() && g_connman->GetNetworkActive();
}

static PrivateBroadcastResult SendToReceiver(const CService& addr, const CTransactionRef& tx)
{
    proxyType proxy;
    if (!GetProxy(NET_ONION, proxy)) return {0, 0, "No Tor proxy available"};
    proxy.randomize_credentials = true;
    struct Connection {
        SOCKET sock;
        ~Connection() { if (sock != INVALID_SOCKET) CloseSocket(sock); }
    } conn{CreateSocket(proxy.proxy)};
    if (conn.sock == INVALID_SOCKET ||
        !ConnectThroughProxy(proxy, addr.ToStringIP(), addr.GetPort(), conn.sock, 10000, nullptr))
        return {0, 0, "Tor connection failed"};

    // Round the time only once Tor has established the circuit.
    PrivateConversation talk(tx);
    const auto end_time = GetSystemTimeInSeconds() + 60;
    int64_t request_deadline = end_time;
    int told = 0;
    char buf[8192];
    size_t pos = 0, end = 0;
    auto bytes = talk.TakeOutput();
    size_t sent = 0;
    while (CanContinue() && GetSystemTimeInSeconds() < (talk.WaitingForRequest() ? request_deadline : end_time)) {
        int n;
        if (sent < bytes.size()) {
            n = send(conn.sock, reinterpret_cast<const char*>(bytes.data() + sent),
                     bytes.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n > 0) {
                sent += n;
                if (sent == bytes.size() && talk.WaitingForRequest()) {
                    told = 1;
                    request_deadline = std::min(end_time, GetSystemTimeInSeconds() + 20);
                }
                continue;
            }
        } else if (pos < end) {
            pos += talk.Receive(buf + pos, end - pos);
            if (talk.Failed()) return {told, 0, "Invalid reply"};
            if (talk.Confirmed()) return {told, 1, {}};
            bytes = talk.TakeOutput();
            sent = 0;
            continue;
        } else {
            n = recv(conn.sock, buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0) {
                pos = 0;
                end = n;
                continue;
            }
        }
        if (!n) break;
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINTR && err != WSAEINPROGRESS) break;
        MilliSleep(20);
    }
    return {told, 0, "Connection closed or timed out"};
}

PrivateBroadcastResult BroadcastThroughTor(const CTransactionRef& tx)
{
    PrivateBroadcastResult result;
    std::vector<CService> addresses;
    if (!IsPrivateBroadcastReady(result.error, addresses)) return result;
    Shuffle(addresses.begin(), addresses.end(), FastRandomContext{});
    const auto deadline = GetSystemTimeInSeconds() + 180;
    std::atomic<size_t> next{0};
    Mutex mutex;
    std::vector<std::future<void>> workers;
    // Finish all three independently, even if the transaction comes back early.
    for (int i = 0; i < CONNECTIONS; ++i) {
        workers.emplace_back(std::async(std::launch::async, [&] {
            for (int attempt = 0; attempt < 10 && CanContinue() && GetSystemTimeInSeconds() < deadline; ++attempt) {
                const size_t index = next++;
                if (index >= addresses.size()) break;
                const auto reply = SendToReceiver(addresses[index], tx);
                LOCK(mutex);
                if (!reply.error.empty()) result.error = reply.error;
                result.told += reply.told;
                result.confirmed += reply.confirmed;
                if (reply.told) break;
            }
        }));
    }
    for (auto& worker : workers) worker.get();
    if (!result.told && result.error.empty()) result.error = "Broadcast interrupted";
    return result;
}

std::string PrivateBroadcastHelp()
{
    return "Experimental. Only sendrawtransaction uses three Tor masternodes. Wallet send commands, "
           "the desktop wallet and protx still announce to peers. While on, the wallet repeats only payments from its send commands and the desktop wallet. "
           "Masternodes see neither your IP nor your onion address. Peers hear from you only after the payment returns. "
           "The payment (including public inputs and amounts), method and time remain visible. Your carrier can see Tor use. "
           "Use your own Tor. Its operator can see your address and payment. It can take about five minutes. "
           "A receipt does not imply acceptance. Until it returns in getrawmempool, spending its outputs gives Missing inputs "
           "and the wallet may show spent coins as available. No pending list is saved. After a stop or ten minutes without "
           "a return, resend identical hex for a fresh draw. It cannot count twice. Keep this on until mined.";
}
