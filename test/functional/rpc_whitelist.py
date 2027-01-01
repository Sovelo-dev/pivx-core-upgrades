#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check command lists for authenticated HTTP RPC users on regtest."""

import hmac
import http.client
import json
from pathlib import Path
from urllib.parse import urlparse

from test_framework.test_framework import PivxTestFramework
from test_framework.test_node import ErrorMatch
from test_framework.util import assert_equal, assert_raises_rpc_error, str_to_b64str


def auth(user, password):
    salt = "ab12cd34"
    digest = hmac.new(salt.encode(), password.encode(), "sha256").hexdigest()
    return f"-rpcauth={user}:{salt}" + "$" + digest


COOKIE = "-rpcwhitelist=__cookie__:getblockcount,getmempoolinfo,stop"
COUNT = {"id": 1, "method": "getblockcount"}
GENERATE = {"id": 2, "method": "generate", "params": [1]}
DUMP = {"id": 3, "method": "dumpprivkey"}
NOTICE = {"jsonrpc": "2.0", "method": "generate", "params": [1]}
UNLISTED = "User is not permitted to call any methods"
SKIPPED = "Not executed because the batch includes methods the user is not permitted to call"


def denied(name):
    return f"User is not permitted to call method '{name}'"


class RPCWhitelistTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True

    def request(self, body, status=200, login="app:first", path="/"):
        url = urlparse(self.nodes[0].url)
        conn = http.client.HTTPConnection(url.hostname, url.port, timeout=30)
        try:
            headers = {"Authorization": "Basic " + str_to_b64str(login)}
            conn.request("POST", path, body if isinstance(body, str) else json.dumps(body), headers)
            response = conn.getresponse()
            data = response.read()
            assert_equal(response.status, status)
            if status == 204:
                assert_equal(data, b"")
            elif status != 401:
                return json.loads(data)
        finally:
            conn.close()

    def refused(self, method, login="app:first", path="/", unlisted=False):
        reply = self.request({"method": method, "id": 7}, 403, login, path)
        assert_equal(reply["id"], 7)
        assert_equal(reply["error"], {"code": -38, "message": UNLISTED if unlisted else denied(method)})

    def check_single(self):
        node = self.nodes[0]
        height = node.getblockcount()
        self.request(COUNT, 401, "app:wrong")
        assert_equal(self.request(COUNT)["result"], height)
        assert_equal(len(self.request(GENERATE)["result"]), 1)
        for path in ("/", "/wallet/"):
            for method in ("dumpprivkey", "sendtoaddress", "stop"):
                self.refused(method, path=path)
        assert_equal(self.request(COUNT, login="app:second")["result"], height + 1)
        self.refused("stop", "app:second")
        reply = self.request(dict(DUMP, jsonrpc="2.0"))
        assert_equal(reply, {"jsonrpc": "2.0", "id": 3, "error": {"code": -38, "message": denied("dumpprivkey")}})
        self.request({"jsonrpc": "2.0", "method": "stop"}, 204)
        assert_equal(node.getblockcount(), height + 1)

        cli = node.cli("-rpcuser=app", "-rpcpassword=first")
        assert_raises_rpc_error(-38, denied("dumpprivkey"), cli.dumpprivkey)
        for name in ("GetBlockCount", "get blockcount", "getblockcount\n", "", "a" * 100000):
            self.refused(name)
        self.refused("getblockcount", "other:test", unlisted=True)
        self.refused("generate", "other:test", unlisted=True)
        log = (Path(node.datadir) / "regtest" / "debug.log").read_text()
        for line in ("RPC User app not allowed to call method dumpprivkey",
                     "RPC User app not allowed to call an unknown method",
                     "RPC User other not allowed to call any methods"):
            assert_equal(log.count(line), 1)
        assert "Warning: unknown RPC method absentmethod" in log
        assert "RPC User app allowed to call generate, getblockcount" in log
        assert "RPC users without a list may call no methods" in log

    def check_batches(self):
        node = self.nodes[0]
        height = node.getblockcount()
        replies = self.request([GENERATE, DUMP, {}, NOTICE])
        assert_equal([r["error"]["code"] for r in replies], [-39, -38, -32600])
        assert_equal([r["id"] for r in replies], [2, 3, None])
        assert_equal(replies[0]["error"]["message"], SKIPPED)
        assert_equal(replies[1]["error"]["message"], denied("dumpprivkey"))
        assert_equal(node.getblockcount(), height)

        # find_value and the dispatcher both take the first occurrence.
        replies = self.request('[{"method":"dumpprivkey","method":"getblockcount","id":1}]')
        assert_equal(replies[0]["error"]["code"], -38)
        replies = self.request('[{"method":"getblockcount","method":"dumpprivkey","id":1}]')
        assert_equal(replies[0]["result"], height)
        replies = self.request([GENERATE] + [COUNT] * 999 + [DUMP])
        assert_equal([r["error"]["code"] for r in replies], [-39] * 1000 + [-38])
        blocked = {"jsonrpc": "2.0", "method": "dumpprivkey"}
        self.request([NOTICE, blocked], 204)
        assert_equal(node.getblockcount(), height)

        replies = self.request([GENERATE, {}, NOTICE])
        assert_equal(len(replies), 2)
        assert_equal(len(replies[0]["result"]), 1)
        assert_equal(replies[1]["error"]["code"], -32600)
        assert_equal(node.getblockcount(), height + 2)

    def run_test(self):
        node = self.nodes[0]
        users = [auth("app", "first"), auth("app", "second"), auth("other", "test")]
        self.restart_node(0, users + [COOKIE, "-debugexclude=rpc",
                                     "-rpcwhitelist=app:,, getblockcount  generate,,",
                                     "-rpcwhitelist=otherunused:absentmethod",
                                     auth("otherunused", "test")])
        self.check_single()
        self.check_batches()

        # Exercise both orders in the same restart with independent logins.
        self.restart_node(0, users + [COOKIE, "-rpcwhitelistdefault=1",
                                     "-rpcwhitelist=app:getblockcount,generate",
                                     "-rpcwhitelist=app:getbestblockhash,getblockcount",
                                     "-rpcwhitelist=other:getbestblockhash,getblockcount",
                                     "-rpcwhitelist=other:getblockcount,generate",
                                     auth("unlisted", "test")])
        self.refused("getblockcount", "unlisted:test", unlisted=True)
        for login in ("app:first", "other:test"):
            assert_equal(self.request(COUNT, login=login)["result"], node.getblockcount())
            self.refused("generate", login)
            self.refused("getbestblockhash", login)

        self.restart_node(0, users + ["-rpcwhitelistdefault=0",
                                     "-rpcwhitelist=app", "-rpcwhitelist=app:getblockcount",
                                     "-rpcwhitelist=other:getblockcount", "-rpcwhitelist=other",
                                     auth("unlisted", "test")])
        for login in ("app:first", "other:test"):
            self.refused("getblockcount", login)
        assert_equal(self.request(COUNT, login="unlisted:test")["result"], node.getblockcount())
        self.restart_node(0, users + ["-rpcwhitelist=app", "-norpcwhitelist"])
        assert_equal(self.request(COUNT)["result"], node.getblockcount())

        self.stop_node(0)
        node.assert_start_raises_init_error(["-rpcwhitelist=missing:getblockcount"],
                                            "Invalid -rpcwhitelist: there is no login missing",
                                            match=ErrorMatch.PARTIAL_REGEX)
        with (Path(node.datadir) / "pivx.conf").open("a") as conf:
            conf.write("\nrpcuser=owner\nrpcpassword=test\n")
        node.assert_start_raises_init_error([COOKIE], "Invalid -rpcwhitelist: there is no login __cookie__",
                                            match=ErrorMatch.PARTIAL_REGEX)
        self.start_node(0, ["-rpcwhitelist=owner:getblockcount,getmempoolinfo,stop"])
        assert_raises_rpc_error(-38, denied("getbestblockhash"), node.getbestblockhash)


if __name__ == "__main__":
    RPCWhitelistTest().main()
