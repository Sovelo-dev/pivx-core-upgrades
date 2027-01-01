// Copyright (c) 2015-2017 The Bitcoin Core developers
// Copyright (c) 2017-2021 The PIVX Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "httprpc.h"

#include "chainparams.h"
#include "crypto/hmac_sha256.h"
#include "guiinterface.h"
#include "httpserver.h"
#include "key_io.h"
#include "rpc/protocol.h"
#include "rpc/server.h"
#include "random.h"
#include "sync.h"
#include "util/system.h"
#include "utilstrencodings.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>

#include <boost/algorithm/string.hpp>

/** Simple one-shot callback timer to be used by the RPC mechanism to e.g.
 * re-lock the wellet.
 */
class HTTPRPCTimer : public RPCTimerBase
{
public:
    HTTPRPCTimer(struct event_base* eventBase, std::function<void(void)>& func, int64_t millis) :
        ev(eventBase, false, func)
    {
        struct timeval tv;
        tv.tv_sec = millis/1000;
        tv.tv_usec = (millis%1000)*1000;
        ev.trigger(&tv);
    }
private:
    HTTPEvent ev;
};

class HTTPRPCTimerInterface : public RPCTimerInterface
{
public:
    explicit HTTPRPCTimerInterface(struct event_base* base) : base(base)
    {
    }
    const char* Name()
    {
        return "HTTP";
    }
    RPCTimerBase* NewTimer(std::function<void(void)>& func, int64_t millis)
    {
        return new HTTPRPCTimer(base, func, millis);
    }
private:
    struct event_base* base;
};


/* Pre-base64-encoded authentication token */
static std::string strRPCUserColonPass;
/* Stored RPC timer interface (for unregistration) */
static std::unique_ptr<HTTPRPCTimerInterface> httpRPCTimerInterface;

// Set during authentication setup, before HTTP workers start.
static std::map<std::string, std::set<std::string>> rpc_whitelist;
static bool rpc_whitelist_default;
static Mutex rpc_refusals_mutex;
static std::set<std::string> rpc_refusals GUARDED_BY(rpc_refusals_mutex);

static bool RPCMethodAllowed(const std::string& user, const std::string& method)
{
    const auto it = rpc_whitelist.find(user);
    return it == rpc_whitelist.end() ? !rpc_whitelist_default : it->second.count(method) != 0;
}

static UniValue RPCPermissionError(const JSONRPCRequest& request)
{
    const bool unlisted = !rpc_whitelist.count(request.authUser);
    const auto& method = request.strMethod;
    // Keep arbitrary method names out of the log and the set of seen lines.
    const std::string reason = unlisted ? "any methods" :
        tableRPC[method] ? "method " + method : "an unknown method";
    const std::string line = strprintf("RPC User %s not allowed to call %s", SanitizeString(request.authUser), reason);
    bool first;
    {
        LOCK(rpc_refusals_mutex);
        first = rpc_refusals.insert(line).second;
    }
    if (first) {
        LogPrintf("%s\n", line);
    } else {
        LogPrint(BCLog::RPC, "%s\n", line);
    }
    return JSONRPCError(RPC_METHOD_NOT_PERMITTED, unlisted ?
        "User is not permitted to call any methods" :
        "User is not permitted to call method '" + method + "'");
}

static void JSONErrorReply(HTTPRequest* req, UniValue objError, const JSONRPCRequest& jreq)
{
    // Send error reply from json-rpc error object
    int nStatus = HTTP_INTERNAL_SERVER_ERROR;
    int code = find_value(objError, "code").get_int();

    if (code == RPC_INVALID_REQUEST)
        nStatus = HTTP_BAD_REQUEST;
    else if (code == RPC_METHOD_NOT_FOUND)
        nStatus = HTTP_NOT_FOUND;
    else if (code == RPC_METHOD_NOT_PERMITTED)
        nStatus = HTTP_FORBIDDEN;

    std::string strReply = JSONRPCReplyObj(NullUniValue, std::move(objError), jreq.id, jreq.m_json_version).write() + "\n";

    req->WriteHeader("Content-Type", "application/json");
    req->WriteReply(nStatus, strReply);
}

//This function checks username and password against -rpcauth
//entries from config file.
static bool multiUserAuthorized(std::string strUserPass)
{
    if (strUserPass.find(':') == std::string::npos) {
        return false;
    }
    std::string strUser = strUserPass.substr(0, strUserPass.find(':'));
    std::string strPass = strUserPass.substr(strUserPass.find(':') + 1);

    for (const std::string& strRPCAuth : gArgs.GetArgs("-rpcauth")) {
        //Search for multi-user login/pass "rpcauth" from config
        std::vector<std::string> vFields;
        boost::split(vFields, strRPCAuth, boost::is_any_of(":$"));
        if (vFields.size() != 3) {
            //Incorrect formatting in config file
            continue;
        }

        std::string strName = vFields[0];
        if (!TimingResistantEqual(strName, strUser)) {
            continue;
        }

        std::string strSalt = vFields[1];
        std::string strHash = vFields[2];

        static const unsigned int KEY_SIZE = 32;
        unsigned char out[KEY_SIZE];

        CHMAC_SHA256(reinterpret_cast<const unsigned char*>(strSalt.c_str()), strSalt.size()).Write(reinterpret_cast<const unsigned char*>(strPass.c_str()), strPass.size()).Finalize(out);
        std::vector<unsigned char> hexvec(out, out+KEY_SIZE);
        std::string strHashFromPass = HexStr(hexvec);

        if (TimingResistantEqual(strHashFromPass, strHash)) {
            return true;
        }
    }
    return false;
}

static bool RPCAuthorized(const std::string& strAuth, std::string& strAuthUsernameOut)
{
    if (strRPCUserColonPass.empty()) // Belt-and-suspenders measure if InitRPCAuthentication was not called
        return false;
    if (strAuth.substr(0, 6) != "Basic ")
        return false;
    std::string strUserPass64 = strAuth.substr(6);
    boost::trim(strUserPass64);
    std::string strUserPass = DecodeBase64(strUserPass64);

    if (strUserPass.find(':') != std::string::npos)
        strAuthUsernameOut = strUserPass.substr(0, strUserPass.find(':'));

    //Check if authorized under single-user field
    if (TimingResistantEqual(strUserPass, strRPCUserColonPass)) {
        return true;
    }
    return multiUserAuthorized(strUserPass);
}

static bool HTTPReq_JSONRPC(HTTPRequest* req, const std::string &)
{
    // JSONRPC handles only POST
    if (req->GetRequestMethod() != HTTPRequest::POST) {
        req->WriteReply(HTTP_BAD_METHOD, "JSONRPC server handles only POST requests");
        return false;
    }
    // Check authorization
    std::pair<bool, std::string> authHeader = req->GetHeader("authorization");
    if (!authHeader.first) {
        req->WriteReply(HTTP_UNAUTHORIZED);
        return false;
    }

    JSONRPCRequest jreq;
    if (!RPCAuthorized(authHeader.second, jreq.authUser)) {
        LogPrintf("ThreadRPCServer incorrect password attempt from %s\n", req->GetPeer().ToString());

        /* Deter brute-forcing
           If this results in a DoS the user really
           shouldn't have their RPC port exposed. */
        MilliSleep(250);

        req->WriteReply(HTTP_UNAUTHORIZED);
        return false;
    }

    try {
        // Parse request
        UniValue valRequest;
        if (!valRequest.read(req->ReadBody()))
            throw JSONRPCError(RPC_PARSE_ERROR, "Parse error");

        // Set the URI
        jreq.URI = req->GetURI();

        UniValue reply;

        // singleton request
        if (valRequest.isObject()) {
            jreq.parse(valRequest);

            // Legacy 1.0/1.1 behavior is for failed requests to throw
            // exceptions which return HTTP errors and RPC errors to the client.
            // 2.0 behavior is to catch exceptions and return HTTP success with
            // RPC errors, as long as there is not an actual HTTP server error.
            const bool catch_errors{jreq.m_json_version == JSONRPCVersion::V2};
            if (RPCMethodAllowed(jreq.authUser, jreq.strMethod)) {
                reply = JSONRPCExec(jreq, catch_errors);
            } else {
                UniValue error = RPCPermissionError(jreq);
                if (!catch_errors) throw error;
                reply = JSONRPCReplyObj(NullUniValue, std::move(error), jreq.id, jreq.m_json_version);
            }

            if (jreq.IsNotification()) {
                // Even though we do execute notifications, we do not respond to them
                req->WriteReply(HTTP_NO_CONTENT);
                return true;
            }

        // array of requests
        } else if (valRequest.isArray()) {
            // Use the same lookup as parse(), including for duplicate fields.
            // No command may run before the whole batch has been checked.
            bool refused = false;
            if (rpc_whitelist_default || rpc_whitelist.count(jreq.authUser)) {
                for (const auto& entry : valRequest.getValues()) {
                    const auto& method = find_value(entry, "method");
                    if (method.isStr() && !RPCMethodAllowed(jreq.authUser, method.get_str())) {
                        refused = true;
                        break;
                    }
                }
            }

            reply = UniValue::VARR;
            for (size_t i{0}; i < valRequest.size(); ++i) {
                // Batches never throw HTTP errors, they are always just included
                // in "HTTP OK" responses. Notifications never get any response.
                JSONRPCRequest item{jreq};
                UniValue response;
                try {
                    item.parse(valRequest[i]);
                    if (refused) {
                        UniValue error = RPCMethodAllowed(item.authUser, item.strMethod) ?
                            JSONRPCError(RPC_REQUEST_NOT_EXECUTED, "Not executed because the batch includes methods the user is not permitted to call") :
                            RPCPermissionError(item);
                        response = JSONRPCReplyObj(NullUniValue, std::move(error), item.id, item.m_json_version);
                    } else {
                        response = JSONRPCExec(item, /*catch_errors=*/true);
                    }
                    if (item.IsNotification()) continue;
                } catch (UniValue& e) {
                    response = JSONRPCReplyObj(NullUniValue, std::move(e), item.id, item.m_json_version);
                } catch (const std::exception& e) {
                    response = JSONRPCReplyObj(NullUniValue, JSONRPCError(RPC_PARSE_ERROR, e.what()), item.id, item.m_json_version);
                }
                reply.push_back(std::move(response));
            }
            // An empty batch has no version indicator. Preserve the legacy HTTP 200
            // and [] response. A nonempty batch of notifications gets HTTP 204.
            if (reply.size() == 0 && valRequest.size() > 0) {
                req->WriteReply(HTTP_NO_CONTENT);
                return true;
            }
        } else {
            throw JSONRPCError(RPC_PARSE_ERROR, "Top-level object parse error");
        }

        req->WriteHeader("Content-Type", "application/json");
        req->WriteReply(HTTP_OK, reply.write() + "\n");
    } catch (UniValue& e) {
        JSONErrorReply(req, std::move(e), jreq);
        return false;
    } catch (const std::exception& e) {
        JSONErrorReply(req, JSONRPCError(RPC_PARSE_ERROR, e.what()), jreq);
        return false;
    }
    return true;
}

static bool InitRPCWhitelist()
{
    rpc_whitelist.clear();
    {
        LOCK(rpc_refusals_mutex);
        rpc_refusals.clear();
    }
    const auto entries = gArgs.GetArgs("-rpcwhitelist");
    rpc_whitelist_default = gArgs.GetBoolArg("-rpcwhitelistdefault", !entries.empty());
    if (entries.empty() && !rpc_whitelist_default) return true;

    std::set<std::string> users{strRPCUserColonPass.substr(0, strRPCUserColonPass.find(':'))};
    for (const auto& auth : gArgs.GetArgs("-rpcauth")) {
        std::vector<std::string> fields;
        boost::split(fields, auth, boost::is_any_of(":$"));
        if (fields.size() == 3) users.insert(fields.front());
    }

    for (const auto& entry : entries) {
        const auto colon = entry.find(':');
        const std::string user = entry.substr(0, colon);
        if (!users.count(user)) {
            uiInterface.ThreadSafeMessageBox(
                strprintf("Invalid -rpcwhitelist: there is no login %s", SanitizeString(user)),
                "", CClientUIInterface::MSG_ERROR);
            return false;
        }
        std::set<std::string> methods;
        if (colon != std::string::npos) {
            std::vector<std::string> names;
            const auto list = entry.substr(colon + 1);
            boost::split(names, list, boost::is_any_of(", "), boost::token_compress_on);
            for (const auto& name : names) {
                if (name.empty()) continue;
                if (!tableRPC[name]) {
                    LogPrintf("Warning: unknown RPC method %s in -rpcwhitelist for %s\n", SanitizeString(name), SanitizeString(user));
                }
                methods.insert(name);
            }
        }
        auto it = rpc_whitelist.find(user);
        if (it == rpc_whitelist.end()) {
            rpc_whitelist.emplace(user, std::move(methods));
        } else {
            std::set<std::string> common;
            std::set_intersection(methods.begin(), methods.end(), it->second.begin(), it->second.end(),
                                  std::inserter(common, common.end()));
            it->second = std::move(common);
        }
    }

    for (const auto& entry : rpc_whitelist) {
        LogPrintf("RPC User %s allowed to call %s\n", SanitizeString(entry.first),
                  entry.second.empty() ? "no methods" : SanitizeString(boost::join(entry.second, ", ")));
    }
    LogPrintf("RPC users without a list may call %s\n", rpc_whitelist_default ? "no methods" : "all methods");
    return true;
}

static bool InitRPCAuthentication()
{
    if (gArgs.GetArg("-rpcpassword", "") == "")
    {
        LogPrintf("No rpcpassword set - using random cookie authentication\n");
        if (!GenerateAuthCookie(&strRPCUserColonPass)) {
            uiInterface.ThreadSafeMessageBox(
                _("Error: A fatal internal error occurred, see debug.log for details"), // Same message as AbortNode
                "", CClientUIInterface::MSG_ERROR);
            return false;
        }
    } else {
        LogPrintf("Config options rpcuser and rpcpassword will soon be deprecated. Locally-run instances may remove rpcuser to use cookie-based auth, or may be replaced with rpcauth. Please see share/rpcuser for rpcauth auth generation.\n");
        strRPCUserColonPass = gArgs.GetArg("-rpcuser", "") + ":" + gArgs.GetArg("-rpcpassword", "");
    }
    return InitRPCWhitelist();
}

bool StartHTTPRPC()
{
    LogPrint(BCLog::RPC, "Starting HTTP RPC server\n");
    if (!InitRPCAuthentication())
        return false;

    RegisterHTTPHandler("/", true, HTTPReq_JSONRPC);
#ifdef ENABLE_WALLET
    // ifdef can be removed once we switch to better endpoint support and API versioning
    RegisterHTTPHandler("/wallet/", false, HTTPReq_JSONRPC);
#endif
    assert(EventBase());
    httpRPCTimerInterface = std::make_unique<HTTPRPCTimerInterface>(EventBase());
    RPCSetTimerInterface(httpRPCTimerInterface.get());
    return true;
}

void InterruptHTTPRPC()
{
    LogPrint(BCLog::RPC, "Interrupting HTTP RPC server\n");
}

void StopHTTPRPC()
{
    LogPrint(BCLog::RPC, "Stopping HTTP RPC server\n");
    UnregisterHTTPHandler("/", true);
    if (httpRPCTimerInterface) {
        RPCUnsetTimerInterface(httpRPCTimerInterface.get());
        httpRPCTimerInterface.reset();
    }
}
