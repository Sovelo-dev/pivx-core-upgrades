#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check a mixed IPv4 and IPv6 quorum with one-way connectivity."""

import socket
import socketserver
import threading

from test_framework.test_framework import ExpectedDKGMessages, SkipTest
from test_framework.util import assert_equal, p2p_port, wait_until
from tiertwo_dkg_pose import DkgPoseTest
from tiertwo_mn_ipv6 import ipv6_loopback


class IPv6Listener(socketserver.TCPServer):
    address_family = socket.AF_INET6
    allow_reuse_address = True


class CloseImmediately(socketserver.BaseRequestHandler):
    def handle(self):
        pass


class MixedDkgTest(DkgPoseTest):
    def set_test_params(self):
        super().set_test_params()
        self.num_nodes = 5  # miner, controller and exactly three masternodes
        self.extra_args = [args + ["-nuparams=Mn_addresses:134"]
                           for args in self.extra_args[:self.num_nodes]]

    def setup_network(self):
        if not ipv6_loopback():
            raise SkipTest("IPv6 loopback is unavailable")
        super().setup_network()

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
        for _ in range(3):
            self.add_new_dmn("internal")
        third = self.mns[2]
        port = p2p_port(third.idx)
        # The framework binds each daemon only to 127.0.0.1. The TCP start
        # check succeeds on ::1, but no peer can authenticate there.
        with IPv6Listener(("::1", port), CloseImmediately) as listener:
            thread = threading.Thread(target=listener.serve_forever)
            thread.start()
            try:
                self.check_mixed_quorums(third, "[::1]:%d" % port)
            finally:
                listener.shutdown()
                thread.join()

    def check_mixed_quorums(self, third, service):
        miner = self.nodes[self.minerPos]
        miner.protx_update_service(third.proTx, service, "", third.operator_sk)
        miner.generate(1)
        self.sync_blocks()
        for mn in self.mns:
            remote = self.nodes[mn.idx]
            remote.syncwithvalidationinterfacequeue()
            remote.initmasternode(mn.operator_sk)
            status = remote.getmasternodestatus()
            assert_equal(status["status"], "Ready")
            assert_equal(status["netaddr"], service if mn == third else mn.ipport)

        def penalties():
            return [miner.listmasternodes(m.proTx)[0]["dmnstate"]["PoSePenalty"] for m in self.mns]

        skipped = [third.proTx + " skipping connection checks for unreachable kind IPv6"]
        with self.nodes[2].assert_debug_log(skipped), self.nodes[3].assert_debug_log(skipped):
            qfc, _ = self.mine_quorum()
        self.check_final_commitment(qfc, valid=[1, 1, 1], signers=[1, 1, 1])
        assert_equal(penalties(), [0, 0, 0])

        self.disable_network_for_node(self.nodes[third.idx])
        messages = [ExpectedDKGMessages(s_complaint=True, r_contrib=2, r_complaint=2, r_commit=2)
                    for _ in range(2)]
        qfc, missing = self.mine_quorum(invalidated_idx=third.idx, skip_bad_member_sync=True,
                                        expected_messages=messages)
        assert_equal(missing.idx, third.idx)
        members = self.get_quorum_members(miner.getblockhash(miner.getblockcount() - 11))
        valid = [int(m.idx != third.idx) for m in members]
        assert_equal(sorted(valid), [0, 1, 1])
        self.check_final_commitment(qfc, valid=valid, signers=valid)
        assert_equal(penalties(), [0, 0, 66])


if __name__ == '__main__':
    MixedDkgTest().main()
