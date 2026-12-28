#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""The reserved release switches change no block and no payment.

Node 0 starts every reserved switch, node 1 none. Both must agree on every
block, across a payment, a change of the chain and a restart with the switches
exchanged. Also try hostile values of -nuparams.
"""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal

SHIELD = ["-nuparams=v5_shield:1"]
NAMES = ["Easier_wins", "Split_pay", "Emission_cut", "Mn_addresses",
         "Shield_v2", "Pool_stakes", "Pay_scale"]
SWITCHES = SHIELD + ["-nuparams=%s:105" % name for name in NAMES] + ["-nuparams=Stake_exit:106"]


class ReleaseHeightsChainTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 2
        self.extra_args = [SWITCHES, SHIELD]

    def assert_same_chain(self):
        self.sync_blocks()
        a, b = [node.gettxoutsetinfo() for node in self.nodes]
        for key in ["height", "bestblock", "transactions", "txouts", "hash_serialized_2", "total_amount"]:
            if key in a or key in b:
                assert_equal(a[key], b[key])

    def run_test(self):
        on, off = self.nodes

        self.log.info("Cross the start heights with payments from both sides")
        on.generate(103)
        self.assert_same_chain()
        on.sendtoaddress(off.getnewaddress(), 50)
        on.generate(4)
        self.assert_same_chain()
        assert_equal(on.getblockchaininfo()["upgrades"]["Stake exit"]["status"], "active")
        assert "Stake exit" not in off.getblockchaininfo()["upgrades"]
        off.sendtoaddress(on.getnewaddress(), 10)
        off.generate(3)
        self.assert_same_chain()

        self.log.info("Go back below the start heights and take a longer chain from the other node")
        self.disconnect_nodes(0, 1)
        off.invalidateblock(off.getblockhash(104))
        assert_equal(off.getblockcount(), 103)
        off.generate(9)
        self.connect_nodes(0, 1)
        self.assert_same_chain()
        assert_equal(on.getblockcount(), 112)

        self.log.info("Restart with the switches exchanged and check all blocks again")
        self.restart_node(0, SHIELD)
        self.restart_node(1, SWITCHES)
        for node in self.nodes:
            assert_equal(node.getblockcount(), 112)
            assert node.verifychain(0)
        self.connect_nodes(0, 1)
        self.nodes[0].generate(2)
        self.assert_same_chain()

        self.log.info("Hostile values")
        self.stop_node(0)
        node = self.nodes[0]
        for height in ["", " 5", "5 ", "1.5", "0x10", "2147483648", "-2147483648", "-2147483649", "-2"]:
            node.assert_start_raises_init_error(
                ["-nuparams=Easier_wins:" + height], "Error: Invalid activation height (%s)" % height)
        for name in ["easier_wins", "Easier wins", "Base", ""]:
            node.assert_start_raises_init_error(
                ["-nuparams=" + name + ":5"], "Error: Invalid network upgrade (%s)" % name)

        self.log.info("Only the last height of a switch counts")
        node.assert_start_raises_init_error(
            SWITCHES + ["-nuparams=Easier_wins:-1"],
            "Error: bad-release-heights: Easier_wins must start at or before Emission_cut")
        node.assert_start_raises_init_error(
            SWITCHES + ["-nuparams=v5_shield:-1"],
            "Error: bad-release-heights: v5_shield must start at or before Pool_stakes")
        self.start_node(0, SHIELD + ["-nuparams=Emission_cut:5", "-nuparams=Emission_cut:2147483647",
                                     "-nuparams=Easier_wins:2147483647"])
        assert_equal(node.getblockchaininfo()["upgrades"]["Emission cut"]["activationheight"], 2147483647)
        self.stop_node(0)

        self.log.info("No other network takes a height")
        for network in [["-regtest=0"], ["-regtest=0", "-testnet=1"]]:
            node.assert_start_raises_init_error(
                network + ["-nuparams=Easier_wins:5"],
                "Error: Network upgrade parameters may only be overridden on regtest.")


if __name__ == "__main__":
    ReleaseHeightsChainTest().main()
