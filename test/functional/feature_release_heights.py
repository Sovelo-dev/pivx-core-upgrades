#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check release heights at startup and in getblockchaininfo."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal


class ReleaseHeightsTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1

    def run_test(self):
        node = self.nodes[0]
        names = ["Easier_wins", "Split_pay", "Emission_cut", "Mn_addresses",
                 "Shield_v2", "Pool_stakes", "Pay_scale", "Stake_exit"]

        def check_upgrades(heights):
            upgrades = node.getblockchaininfo()["upgrades"]
            for name in names:
                label = name.replace("_", " ")
                if name in heights:
                    assert_equal(upgrades[label]["activationheight"], heights[name])
                else:
                    assert label not in upgrades

        check_upgrades({})
        for heights in [{"Easier_wins": 500},
                        {"Easier_wins": 500, "Split_pay": 500},
                        {name: 500 for name in names[:-1]}]:
            # Put prerequisites last. Check the order only after parsing all arguments.
            args = ["-nuparams=%s:%d" % (name, height) for name, height in reversed(list(heights.items()))]
            self.restart_node(0, args + ["-nuparams=Stake_exit:-1"])
            check_upgrades(heights)

        self.stop_node(0)

        def reject(settings, reason):
            node.assert_start_raises_init_error(
                ["-nuparams=" + setting for setting in settings],
                "Error: bad-release-heights: " + reason)

        pool = ["Easier_wins:500", "Split_pay:500", "Pool_stakes:500"]
        reject(["Emission_cut:500"], "Easier_wins must start at or before Emission_cut")
        reject(["Easier_wins:501", "Split_pay:500", "Pool_stakes:500"],
               "Easier_wins must start at or before Pool_stakes")
        reject(["Easier_wins:500", "Split_pay:501", "Pool_stakes:500"],
               "Split_pay must start at or before Pool_stakes")
        reject(["Pay_scale:600"], "Pool_stakes must start at or before Pay_scale")
        reject(pool + ["Stake_exit:500"], "Pool_stakes must start before Stake_exit")
        reject(pool + ["v5_shield:501"], "v5_shield must start at or before Pool_stakes")

        for name in ["v5_shield", "Easier_wins"]:
            node.assert_start_raises_init_error(
                ["-nuparams=" + name + ":-2"], "Error: Invalid activation height (-2)")


if __name__ == "__main__":
    ReleaseHeightsTest().main()
