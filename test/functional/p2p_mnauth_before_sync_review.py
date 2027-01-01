#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.
"""Early masternode greetings: repeated tries, probes and malformed data.

The clock of the restarted masternode R runs a little ahead of the others. So R still counts as
catching up while the others try to link with it, for as long as the test wants.
"""

import os
import time

from p2p_mnauth_before_sync import BeforeSyncTest, GreetingPeer
from test_framework.messages import msg_generic
from test_framework.util import assert_equal, set_node_times, wait_until

CLOSED = "Disconnecting masternode after MNAUTH before chain sync"


class BeforeSyncReviewTest(BeforeSyncTest):
    def set_test_params(self):
        super().set_test_params()
        self.extra_args = [args + ["-debug=net", "-debug=net_mn"] for args in self.extra_args]

    def log_since(self, node, start):
        with open(self.log_path(node), encoding="utf-8") as log:
            log.seek(start)
            return log.read()

    def log_path(self, node):
        return os.path.join(node.datadir, "regtest", "debug.log")

    def log_size(self, node):
        return os.path.getsize(self.log_path(node))

    def run_test(self):
        self.disable_mocktime()
        self.connect_nodes_clique(self.nodes)
        miner = self.nodes[self.minerPos]
        assert_equal(self.set_spork(0, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130), "success")
        wait_until(lambda: all(self.get_spork(i, "SPORK_21_LEGACY_MNS_MAX_HEIGHT") == 130
                               for i in range(self.num_nodes)))
        miner.generate(10)
        self.sync_blocks()
        self.wait_until_mnsync_completed()
        miner.generate(120)
        self.sync_blocks()

        self.mns = []
        self.add_new_dmn("internal")
        self.add_new_dmn("internal")
        miner.generate(1)
        self.sync_blocks()

        def synced(node):
            return node.mnsync("status")["IsBlockchainSynced"]

        def initialize(mn):
            node = self.nodes[mn.idx]
            node.syncwithvalidationinterfacequeue()
            node.initmasternode(mn.operator_sk)
            assert_equal(node.getmasternodestatus()["status"], "Ready")

        a, r = self.mns
        active, restarted = self.nodes[a.idx], self.nodes[r.idx]
        initialize(a)
        initialize(r)

        self.log.info("R gets the blocks after its restart and still counts as catching up")
        self.stop_node(r.idx)
        online = self.nodes[:r.idx]
        set_node_times(online, int(time.time()) + 7200)
        miner.generate(1)
        self.sync_blocks(online)
        tip_time = miner.getblock(miner.getbestblockhash())["time"]
        r_clock = tip_time + 3602
        set_node_times(online, tip_time + 3573)
        self.start_node(r.idx, self.extra_args[r.idx] + ["-mocktime=%d" % r_clock])
        initialize(r)
        # The only peer of R is A, over an ordinary connection that R opened.
        self.connect_nodes(r.idx, a.idx)
        self.sync_blocks()
        time.sleep(7)  # longer than one round of the sync state
        assert all(synced(node) for node in online)
        assert not synced(restarted)
        ordinary_id = restarted.getpeerinfo()[0]["id"]
        start = self.log_size(restarted)

        def closed():
            return self.log_since(restarted, start).count(CLOSED)

        def only_ordinary_left():
            return [p["id"] for p in restarted.getpeerinfo()] == [ordinary_id]

        self.log.info("A probe still gets its answer")
        a_start = self.log_size(active)
        assert active.mnconnect("probe_conn", [r.proTx])
        wait_until(lambda: "Masternode probe successful for " + r.proTx in self.log_since(active, a_start))
        wait_until(only_ordinary_left)
        assert_equal(closed(), 0)

        self.log.info("Each early try is closed once, and the ordinary connection of the same two nodes stays")
        set_node_times(online, tip_time + 3583)
        assert active.mnconnect("quorum_members_conn", [r.proTx], 1, active.getbestblockhash())
        wait_until(lambda: closed() == 1)
        wait_until(only_ordinary_left)
        time.sleep(3)
        assert_equal(closed(), 1)  # no fast loop while the clock stands still
        set_node_times(online, tip_time + 3593)
        wait_until(lambda: closed() == 2)
        wait_until(only_ordinary_left)
        assert not synced(restarted)

        self.log.info("Malformed greetings close only a masternode connection and are never read")
        expected = 2
        for data in (b"", b"\x00", bytes(127), b"\xff" * 128, b"\xff" * 200000):
            silent = restarted.add_p2p_connection(GreetingPeer(), now=r_clock, challenge=7)
            hostile = restarted.add_p2p_connection(GreetingPeer(), now=r_clock, challenge=1)
            ordinary = restarted.add_p2p_connection(GreetingPeer(), now=r_clock, challenge=0)
            hostile.send_message(msg_generic(b"mnauth", data))
            hostile.wait_for_disconnect()
            ordinary.send_and_ping(msg_generic(b"mnauth", data))
            # A masternode connection without a greeting is left alone.
            silent.sync_with_ping()
            expected += 1
            assert_equal(closed(), expected)
            assert_equal([p["banscore"] for p in restarted.getpeerinfo()], [0, 0, 0])
            restarted.disconnect_p2ps()
            wait_until(only_ordinary_left)
        assert "Misbehaving" not in self.log_since(restarted, start)

        self.log.info("A new block makes R up to date, and the next try links both")
        now = tip_time + 3604
        set_node_times(self.nodes, now)
        miner.generate(1)
        self.sync_blocks()
        wait_until(lambda: all(synced(node) for node in self.nodes))
        now += 11
        set_node_times(self.nodes, now)
        self.wait_for_auth_connections(active, [r.proTx])
        self.wait_for_auth_connections(restarted, [a.proTx])

        def link_id(node):
            return [p["id"] for p in node.getpeerinfo() if p["masternode"]]

        links = link_id(active), link_id(restarted)
        assert_equal([len(link) for link in links], [1, 1])
        linked = closed()

        self.log.info("A finished link stays, also after the next block")
        miner.generate(1)
        self.sync_blocks()
        time.sleep(3)
        assert_equal((link_id(active), link_id(restarted)), links)
        self.wait_for_auth_connections(active, [r.proTx])
        self.wait_for_auth_connections(restarted, [a.proTx])
        assert_equal(closed(), linked)

        self.log.info("After the sync a greeting with an empty registration hash costs its points as before")
        hostile = restarted.add_p2p_connection(GreetingPeer(), now=now, challenge=1)
        hostile.send_message(msg_generic(b"mnauth", bytes(128)))
        hostile.wait_for_disconnect()
        wait_until(lambda: "(0 -> 100) BAN THRESHOLD EXCEEDED: empty mnauth proRegTxHash"
                   in self.log_since(restarted, start))
        assert_equal(closed(), linked)


if __name__ == "__main__":
    BeforeSyncReviewTest().main()
