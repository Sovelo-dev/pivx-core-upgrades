#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check that quorum peers authenticate both ways after a restart and chain sync."""

import os
import time

from p2p_quorum_connect import DMNConnectionTest
from test_framework.messages import NODE_BLOOM, NODE_NETWORK, msg_generic
from test_framework.mininode import P2PInterface
from test_framework.util import assert_equal, set_node_times, wait_until


class GreetingPeer(P2PInterface):
    def peer_connect(self, *args, now, challenge, **kwargs):
        connect = super().peer_connect(*args, services=NODE_NETWORK | NODE_BLOOM, **kwargs)
        self.on_connection_send_msg.nTime = now
        self.on_connection_send_msg.mn_auth_challenge = challenge
        return connect


class BeforeSyncTest(DMNConnectionTest):
    def set_test_params(self):
        super().set_test_params()
        self.num_nodes = 4
        self.extra_args = self.extra_args[:self.num_nodes]
        self.extra_args[3] = self.extra_args[3] + ["-debug=net_mn"]

    def run_test(self):
        self.disable_mocktime()
        self.connect_nodes_clique(self.nodes)
        miner = self.nodes[self.minerPos]
        self.activate_spork(0, "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT")
        assert_equal(self.set_spork(0, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130), "success")
        wait_until(lambda: all(self.get_spork(i, "SPORK_21_LEGACY_MNS_MAX_HEIGHT") == 130
                               for i in range(self.num_nodes)))
        miner.generate(10)
        self.sync_blocks()
        self.wait_until_mnsync_completed()
        miner.generate(120)
        self.sync_blocks()
        self.assert_equal_for_all(130, "getblockcount")

        self.mns = []
        self.add_new_dmn("internal")
        self.add_new_dmn("internal")
        miner.generate(1)
        self.sync_blocks()

        def initialize(mn):
            node = self.nodes[mn.idx]
            node.syncwithvalidationinterfacequeue()
            node.initmasternode(mn.operator_sk)
            assert_equal(node.getmasternodestatus()["status"], "Ready")

        def synced(node):
            return node.mnsync("status")["IsBlockchainSynced"]

        a, r = self.mns
        active, restarted = self.nodes[a.idx], self.nodes[r.idx]
        initialize(a)
        initialize(r)

        self.log.info("Restart R with its tip two hours behind")
        self.stop_node(r.idx)
        now = int(time.time()) + 7200
        online = self.nodes[:r.idx]
        set_node_times(online, now)
        miner.generate(1)
        self.sync_blocks(online)
        wait_until(lambda: all(synced(node) for node in online))
        self.start_node(r.idx, self.extra_args[r.idx] + ["-mocktime=%d" % now])
        initialize(r)
        assert_equal(restarted.getconnectioncount(), 0)
        assert not synced(restarted)

        self.log.info("R closes the early quorum connection while A's retry clock is frozen")
        with open(os.path.join(restarted.datadir, "regtest", "debug.log"), encoding="utf-8") as log:
            log.seek(0, os.SEEK_END)
            assert active.mnconnect("quorum_members_conn", [r.proTx], 1, active.getbestblockhash())
            wait_until(lambda: "Disconnecting masternode after MNAUTH before chain sync" in log.read())
        wait_until(lambda: restarted.getconnectioncount() == 0)

        self.log.info("Only the peer with a masternode challenge is disconnected")
        mn_peer = restarted.add_p2p_connection(GreetingPeer(), now=now, challenge=1)
        ordinary = restarted.add_p2p_connection(GreetingPeer(), now=now, challenge=0)
        greeting = msg_generic(b"mnauth", bytes(128))
        mn_peer.send_message(greeting)
        mn_peer.wait_for_disconnect()
        ordinary.send_and_ping(greeting)
        wait_until(lambda: restarted.getconnectioncount() == 1)
        assert_equal(restarted.getpeerinfo()[0]["banscore"], 0)
        restarted.disconnect_p2ps()

        self.log.info("Let R catch up and allow A to retry after the RegTest timeout")
        self.connect_nodes(r.idx, self.minerPos)
        self.sync_blocks()
        wait_until(lambda: synced(restarted))
        set_node_times(self.nodes, now + 11)
        self.wait_for_auth_connections(active, [r.proTx])
        self.wait_for_auth_connections(restarted, [a.proTx])


if __name__ == "__main__":
    BeforeSyncTest().main()
