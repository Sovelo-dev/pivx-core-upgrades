#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Command lists of RPC logins: lists in pivx.conf, odd requests, help, parallel logins and restarts."""

from concurrent.futures import ThreadPoolExecutor
import hmac
import http.client
import json
from pathlib import Path
from urllib.parse import urlparse

from test_framework.test_framework import PivxTestFramework
from test_framework.test_node import ErrorMatch
from test_framework.util import assert_equal, str_to_b64str


def rpcauth(user, password):
    salt = "0f1e2d3c"
    digest = hmac.new(salt.encode(), password.encode(), "sha256").hexdigest()
    return f"rpcauth={user}:{salt}" + "$" + digest


class RPCWhitelistReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True

    def post(self, body, login):
        url = urlparse(self.nodes[0].url)
        conn = http.client.HTTPConnection(url.hostname, url.port, timeout=60)
        try:
            conn.request("POST", "/", body if isinstance(body, str) else json.dumps(body),
                         {"Authorization": "Basic " + str_to_b64str(login)})
            response = conn.getresponse()
            data = response.read()
            return response.status, json.loads(data) if data else None
        finally:
            conn.close()

    def codes(self, body, login="reader:one"):
        status, reply = self.post(body, login)
        assert_equal(status, 200)
        return [r["error"]["code"] if r.get("error") else 0 for r in reply]

    def check_odd_requests(self):
        height = self.nodes[0].getblockcount()
        generate = {"id": 1, "method": "generate", "params": [1]}
        count = {"id": 2, "method": "getblockcount"}

        # Other ways to write a name. Only the decoded, exact name counts.
        assert_equal(self.post('{"id":1,"method":"\\u0067enerate","params":[1]}', "reader:one")[0], 403)
        assert_equal(self.post('{"id":1,"\\u006dethod":"generate","params":[1]}', "reader:one")[0], 403)
        assert_equal(self.post('{"id":1,"method":"getblockcount\\u0000"}', "reader:one")[0], 403)
        assert_equal(self.post('{"id":1,"method":"\\u0067etblockcount"}', "reader:one")[1]["result"], height)
        assert_equal(self.post({"id": 1, "method": "generate", "params": {"nblocks": 1}}, "reader:one")[0], 403)
        # The first of two names counts, also in a single call.
        assert_equal(self.post('{"id":1,"method":"generate","method":"getblockcount","params":[1]}', "reader:one")[0], 403)
        assert_equal(self.post('{"id":1,"method":"getblockcount","method":"generate"}', "reader:one")[1]["result"], height)

        # Entries that are no calls stay errors of their own. A list in a list is no call.
        assert_equal(self.codes([[generate], 5, None, "generate", {"method": ["generate"]}, count]), [-32600] * 5 + [0])
        assert_equal(self.codes([[generate], 5, None, {"method": 1}, count, generate]), [-32600] * 4 + [-39, -38])
        # A broken entry with a refused name also stops the list.
        broken = {"id": 3, "method": "generate", "params": "x"}
        assert_equal(self.codes([count, broken]), [-39, -32600])
        assert_equal(self.codes([count, {"id": 4, "jsonrpc": "3.0", "method": "generate"}]), [-39, -32600])
        assert_equal(self.post([], "reader:one"), (200, []))

        # A login is its exact name.
        for login in ("Reader:one", "reader :one", "reader\0:one", "reader:", "reader", ":one", "writer:one"):
            assert_equal(self.post(count, login)[0], 401)
        assert_equal(self.nodes[0].getblockcount(), height)

    def check_help(self):
        # A login with only "help" can read the text of each command and run none.
        node = self.nodes[0]
        height = node.getblockcount()
        names = [line.split()[0] for line in node.help().splitlines() if line and not line.startswith("==")]
        assert len(names) > 100
        for name in names + ["generate", "invalidateblock", "setmocktime"]:
            status, reply = self.post({"id": 1, "method": "help", "params": [name]}, "helper:three")
            assert_equal(status, 200)
            assert name in reply["result"], name
        assert_equal(node.getblockcount(), height)
        assert_equal(self.post({"id": 1, "method": "stop"}, "helper:three")[0], 403)

    def check_parallel(self):
        # Two logins with different lists at the same time never get the list of the other one.
        height = self.nodes[0].getblockcount()
        batch = [{"id": 1, "method": "getblockcount"}, {"id": 2, "method": "getbestblockhash"}]

        def ask(i):
            if i % 2:
                return self.codes(batch, "reader:one") == [-39, -38]
            return self.codes(batch, "writer:two") == [0, 0]
        with ThreadPoolExecutor(max_workers=4) as pool:
            assert all(pool.map(ask, range(200)))
        assert_equal(self.nodes[0].getblockcount(), height)

    def run_test(self):
        node = self.nodes[0]
        conf = Path(node.datadir) / "pivx.conf"
        before = conf.read_text()
        logins = "\n".join([rpcauth("reader", "one"), rpcauth("writer", "two"), rpcauth("helper", "three")])
        lists = "\n".join(["rpcwhitelistdefault=0",
                           "rpcwhitelist = reader: getblockcount , ,getblockcount",
                           "rpcwhitelist=writer:getblockcount,getbestblockhash,generate",
                           "rpcwhitelist=helper:help"])
        conf.write_text(before + "\n" + logins + "\n" + lists + "\n")
        self.restart_node(0)
        self.check_odd_requests()
        self.check_help()
        self.check_parallel()

        # The chain grows and goes back. The lists stay the same, also after a restart.
        status, reply = self.post({"id": 1, "method": "generate", "params": [2]}, "writer:two")
        assert_equal(status, 200)
        tip = reply["result"][-1]
        for login in ("reader:one", "writer:two"):
            assert_equal(self.post({"id": 1, "method": "invalidateblock", "params": [tip]}, login)[0], 403)
        height = node.getblockcount()
        node.invalidateblock(tip)
        assert_equal(self.post({"id": 1, "method": "getblockcount"}, "reader:one")[1]["result"], height - 1)
        self.restart_node(0)
        assert_equal(self.post({"id": 1, "method": "getblockcount"}, "reader:one")[1]["result"], height - 1)
        assert_equal(self.post({"id": 1, "method": "generate", "params": [1]}, "reader:one")[0], 403)
        # A list on the command line comes on top of the file and can only take commands away.
        self.restart_node(0, ["-rpcwhitelist=reader:getblockcount,generate", "-rpcwhitelist=writer:generate,stop"])
        assert_equal(self.post({"id": 1, "method": "generate", "params": [1]}, "reader:one")[0], 403)
        assert_equal(self.post({"id": 1, "method": "getblockcount"}, "reader:one")[0], 200)
        for method in ("getblockcount", "stop"):
            assert_equal(self.post({"id": 1, "method": method}, "writer:two")[0], 403)

        # A list for a login that can never sign in stops the start. The next good start works.
        self.stop_node(0)
        for entry in ("Reader:getblockcount", "", "broken:getblockcount"):
            # A good entry with one field too many can never sign in.
            node.assert_start_raises_init_error(["-rpcwhitelist=" + entry, "-" + rpcauth("broken", "four") + "$more"],
                                                "Invalid -rpcwhitelist: there is no login",
                                                match=ErrorMatch.PARTIAL_REGEX)
        # Without the lists each login has every command again.
        conf.write_text(before + "\n" + logins + "\n")
        self.start_node(0)
        assert_equal(self.post({"id": 1, "method": "generate", "params": [1]}, "reader:one")[0], 200)

        # The guide says: a word as the default counts as 0. The login with a list keeps its list.
        self.restart_node(0, ["-rpcwhitelist=reader:getblockcount", "-rpcwhitelistdefault=true"])
        generate = {"id": 1, "method": "generate", "params": [1]}
        assert_equal(self.post(generate, "writer:two")[0], 200)
        assert_equal(self.post(generate, "reader:one")[0], 403)


if __name__ == "__main__":
    RPCWhitelistReviewTest().main()
