// Copyright (c) 2026 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying file COPYING.

#ifndef PIVX_PRIVATEBROADCAST_H
#define PIVX_PRIVATEBROADCAST_H

#include "net.h"

class PrivateConversation
{
public:
    explicit PrivateConversation(CTransactionRef tx);
    // Drain output before supplying more input. Returns bytes consumed.
    std::vector<unsigned char> TakeOutput();
    size_t Receive(const char* data, size_t size);
    bool WaitingForRequest() const { return state == State::REQUEST; }
    bool Confirmed() const { return state == State::DONE; }
    bool Failed() const { return state == State::FAILED; }

private:
    enum class State { VERSION, VERACK, REQUEST, PONG, DONE, FAILED };
    State state{State::VERSION};
    CTransactionRef tx;
    uint64_t ping;
    size_t received{0};
    std::unique_ptr<CNetMessage> message;
    std::vector<unsigned char> output;
    void Queue(CSerializedNetMsg msg);
    bool Process();
};

struct PrivateBroadcastResult {
    int told{0};
    int confirmed{0};
    std::string error;
};

bool IsPrivateBroadcastReady(std::string& error);
PrivateBroadcastResult BroadcastThroughTor(const CTransactionRef& tx);
std::string PrivateBroadcastHelp();

#endif
