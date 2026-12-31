#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Move a deterministic masternode to a synthetic Tor v3 service on RegTest."""

import base64
import hashlib

from tiertwo_deterministicmns import DIP3Test
from test_framework.util import assert_equal, assert_raises_rpc_error, create_new_dmn, wait_until


def onion_service(tag, bad_checksum=False):
    # Tor v3 hostname encoding. No hidden service or Tor process is needed.
    data = bytes([tag]) * 32
    version = bytes([3])
    checksum = hashlib.sha3_256(b".onion checksum" + data + version).digest()[:2]
    if bad_checksum:
        checksum = bytes([checksum[0] ^ 1, checksum[1]])
    return base64.b32encode(data + checksum + version).decode().lower() + ".onion:12345"


class MasternodeOnionTest(DIP3Test):
    def set_test_params(self):
        super().set_test_params()
        self.num_nodes = 3
        self.extra_args = [args + ["-nuparams=Mn_addresses:134"] for args in self.extra_args[:self.num_nodes]]
        # Mark Tor reachable using only loopback. The advertised port differs from the listener.
        self.extra_args[2] += ["-onion=127.0.0.1:1", "-externalip=" + onion_service(2)]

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
        service = onion_service(2)
        for rpc in ("protx_register", "protx_register_fund", "protx_register_prepare", "protx_update_service"):
            assert "name.onion:PORT" in miner.help(rpc)
        # Same text destination path as TierTwoConnMan, without a proxy on the miner.
        with miner.assert_debug_log(["Cannot create socket for " + service + ": unsupported network"]):
            miner.addnode(service, "onetry")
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

        assert_raises_rpc_error(-8, "invalid network address", miner.protx_update_service,
                                mn.proTx, onion_service(2, bad_checksum=True), "", mn.operator_sk)
        assert_raises_rpc_error(-1, "bad-protx-ipaddr", miner.protx_update_service,
                                mn.proTx, "5wyqrzbvrdsumnok.onion:12345", "", mn.operator_sk)
        wrong = change_service(onion_service(3))
        assert "does not match" in wrong["status"], wrong
        status = change_service(service)
        assert_equal(status["status"], "Ready")
        assert_equal(status["netaddr"], service)
        before = self.get_addr_balance(controller, mn.payee)
        miner.generate(1)
        self.sync_blocks()
        assert_equal(self.get_last_paid_mn(), mn.proTx)
        assert_equal(self.get_addr_balance(controller, mn.payee), before + 3)

        def listed_service(pro_tx):
            return next(m["dmnstate"]["service"] for m in miner.listmasternodes()
                        if m["proTxHash"] == pro_tx)

        assert_equal(listed_service(mn.proTx), service)
        # Exercise each registration RPC with a distinct onion service.
        for tag, method in enumerate(("fund", "internal", "external"), start=4):
            collateral = controller.getnewaddress()
            other = create_new_dmn(2, controller, collateral, None)
            other.ipport = onion_service(tag)
            if method == "fund":
                self.protx_register_fund(miner, controller, other, collateral)
            elif method == "internal":
                self.protx_register(miner, controller, other, collateral)
            else:
                self.protx_register_ext(miner, controller, other, None, True)
            self.sync_mempools()
            miner.generate(1)
            self.sync_blocks()
            assert_equal(listed_service(other.proTx), other.ipport)

        self.restart_node(0, extra_args=self.extra_args[0])
        # Discovery can pick another local address first. Prefer the registered one.
        self.restart_node(2, extra_args=self.extra_args[2] + ["-externalip=" + onion_service(1)])
        self.connect_nodes(0, 1)
        self.connect_nodes(2, 0)
        self.sync_blocks()
        remote.initmasternode(mn.operator_sk)
        status = remote.getmasternodestatus()
        assert_equal(status["status"], "Ready")
        assert_equal(status["netaddr"], service)
        assert_equal(listed_service(mn.proTx), service)

        tip = miner.getbestblockhash()
        rollback = miner.getblockhash(133)
        miner.invalidateblock(rollback)
        assert_equal(miner.getblockcount(), 132)
        assert_equal(listed_service(mn.proTx), mn.ipport)
        assert_raises_rpc_error(-1, "bad-protx-ipaddr", miner.protx_update_service,
                                mn.proTx, service, "", mn.operator_sk)
        miner.reconsiderblock(rollback)
        assert_equal(miner.getbestblockhash(), tip)
        assert_equal(listed_service(mn.proTx), service)


if __name__ == '__main__':
    MasternodeOnionTest().main()
