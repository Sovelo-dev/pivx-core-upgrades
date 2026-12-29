#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Move a deterministic masternode from IPv4 to IPv6 on RegTest."""

import socket

from test_framework.test_framework import SkipTest
from test_framework.util import assert_equal, assert_raises_rpc_error, p2p_port, wait_until
from tiertwo_deterministicmns import DIP3Test


def ipv6_loopback():
    if not socket.has_ipv6:
        return False
    try:
        with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as listener:
            listener.bind(("::1", 0))
            listener.listen(1)
            with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as client:
                client.settimeout(2)
                client.connect(listener.getsockname())
        return True
    except OSError:
        return False


class MasternodeIPv6Test(DIP3Test):
    def set_test_params(self):
        super().set_test_params()
        self.num_nodes = 3
        self.extra_args = [args + ["-nuparams=Mn_addresses:134", "-bind=[::1]"]
                           for args in self.extra_args[:self.num_nodes]]

    def setup_network(self):
        if not ipv6_loopback():
            raise SkipTest("IPv6 loopback is unavailable")
        super().setup_network()

    def run_test(self):
        self.disable_mocktime()
        miner, controller, remote = self.nodes
        self.connect_nodes(2, 0)
        self.activate_spork(0, "SPORK_8_MASTERNODE_PAYMENT_ENFORCEMENT")
        assert_equal(self.set_spork(0, "SPORK_21_LEGACY_MNS_MAX_HEIGHT", 130), "success")
        wait_until(lambda: all(self.get_spork(i, "SPORK_21_LEGACY_MNS_MAX_HEIGHT") == 130
                               for i in range(self.num_nodes)))
        miner.generate(130)
        self.sync_blocks()
        self.wait_until_mnsync_completed()

        mn = self.register_new_dmn(2, 0, 1, "internal")
        remote.initmasternode(mn.operator_sk)
        assert_equal(remote.getmasternodestatus()["status"], "Ready")
        service = "[::1]:%d" % p2p_port(2)
        assert_equal(miner.getblockcount(), 132)
        assert_raises_rpc_error(-1, "bad-protx-ipaddr", miner.protx_update_service,
                                mn.proTx, service, "", mn.operator_sk)
        miner.generate(1)
        self.sync_blocks()

        def change_service(address):
            miner.protx_update_service(mn.proTx, address, "", mn.operator_sk)
            miner.generate(1)
            self.sync_blocks()
            remote.syncwithvalidationinterfacequeue()
            return remote.getmasternodestatus()

        # Another listener on loopback belongs to the miner.
        wrong = change_service("[::1]:%d" % p2p_port(0))
        assert "does not match" in wrong["status"], wrong
        status = change_service(service)
        assert_equal(status["status"], "Ready")
        assert_equal(status["netaddr"], service)
        before = self.get_addr_balance(controller, mn.payee)
        miner.generate(1)
        self.sync_blocks()
        assert_equal(self.get_last_paid_mn(), mn.proTx)
        assert_equal(self.get_addr_balance(controller, mn.payee), before + 3)

        self.restart_node(2, extra_args=self.extra_args[2])
        self.connect_nodes(2, 0)
        self.sync_blocks()
        remote.initmasternode(mn.operator_sk)
        status = remote.getmasternodestatus()
        assert_equal(status["status"], "Ready")
        assert_equal(status["netaddr"], service)

        def listed_service():
            return next(m["dmnstate"]["service"] for m in miner.listmasternodes()
                        if m["proTxHash"] == mn.proTx)

        tip = miner.getbestblockhash()
        rollback = miner.getblockhash(133)
        miner.invalidateblock(rollback)
        assert_equal(miner.getblockcount(), 132)
        assert_equal(listed_service(), mn.ipport)
        assert_raises_rpc_error(-1, "bad-protx-ipaddr", miner.protx_update_service,
                                mn.proTx, service, "", mn.operator_sk)
        miner.reconsiderblock(rollback)
        assert_equal(miner.getbestblockhash(), tip)
        assert_equal(listed_service(), service)


if __name__ == '__main__':
    MasternodeIPv6Test().main()
