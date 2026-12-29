#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .
"""Supply of a freshly synced node after a restart, a reorg and a reindex.

With --tamper=NAME one supply report is falsified. The base test must then fail
at the comparison that is meant to notice it.
"""

from decimal import Decimal
import traceback

from sapling_supply import SaplingSupplyTest
from test_framework.util import assert_equal, assert_true

UNIT = Decimal("0.00000001")

# name: (index of the falsified node, field, shift, function that must notice)
TAMPER = {
    "fresh_public_unit": (1, "transparentsupply", UNIT, "check_fresh_sync"),
    "fresh_shield_unit": (1, "shieldsupply", -UNIT, "check_fresh_sync"),
    "fresh_total_unit": (1, "totalsupply", UNIT, "check_fresh_sync"),
    "public_fee_kept": (0, "transparentsupply", Decimal("0.05"), "staked_payments"),
    "public_fee_twice": (0, "transparentsupply", Decimal("-0.05"), "staked_payments"),
    "shield_fee_kept": (0, "shieldsupply", Decimal("0.06"), "staked_payments"),
    "shield_fee_twice": (0, "shieldsupply", Decimal("-0.06"), "staked_payments"),
}


class SaplingSupplyReviewTest(SaplingSupplyTest):

    def add_options(self, parser):
        parser.add_option("--tamper", dest="tamper", default=None,
                          help="falsify one supply report: " + ", ".join(TAMPER))

    def falsify(self, node, field, shift):
        def getsupplyinfo(*args):
            info = node.rpc.getsupplyinfo(*args)
            info[field] += shift
            # Keep the sum right, so that only the real comparison can notice.
            if field != "totalsupply":
                info["totalsupply"] += shift
            return info
        node.getsupplyinfo = getsupplyinfo

    def generate_pos(self, node_id, btime=None):
        mixed = len(self.nodes[0].getrawmempool()) == 2 and any(
            tx["fee"] == Decimal("0.06") for tx in self.nodes[0].getrawmempool(True).values())
        result = super().generate_pos(node_id, btime)
        if self.options.tamper and mixed:
            index, field, shift, _ = TAMPER[self.options.tamper]
            self.falsify(self.nodes[0] if index == 0 else self.fresh_node, field, shift)
            self.falsified = True
        return result

    def compare(self):
        source, fresh = self.nodes
        assert_equal(source.getbestblockhash(), fresh.getbestblockhash())
        supply = source.getsupplyinfo(True)
        assert_equal(supply["updateheight"], source.getblockcount())
        assert_equal(fresh.getsupplyinfo(True), supply)
        # The set of coins itself, not only the sum
        ours, theirs = source.gettxoutsetinfo(), fresh.gettxoutsetinfo()
        for key in ("height", "bestblock", "txouts", "hash_serialized_2", "total_amount"):
            assert_equal(ours[key], theirs[key])
        assert_equal(ours["total_amount"], supply["transparentsupply"])
        return supply

    def check_fresh_sync(self, block, clock):
        super().check_fresh_sync(block, clock)
        if self.options.tamper:
            return
        source, fresh = self.nodes
        first = self.compare()

        self.log.info("Review: restart of the fresh node")
        args = self.extra_args[1]
        self.restart_node(1, args + ["-mocktime=%d" % clock])
        assert_equal(fresh.getsupplyinfo(), first)
        assert_equal(self.compare(), first)

        self.log.info("Review: the fresh node leaves the block with both transfers")
        # The fresh node is alone and does not know that the block goes away.
        source.invalidateblock(block["hash"])
        parent = source.getsupplyinfo(True)
        assert_equal(sorted(source.getrawmempool()), sorted(t["txid"] for t in block["tx"][2:]))
        for _ in range(3):
            clock = self.generate_pos(0, clock)
        assert_equal(source.getrawmempool(), [])
        assert_equal(fresh.getbestblockhash(), block["hash"])
        self.connect_nodes(1, 0)
        self.sync_blocks()
        assert_true(fresh.getblockheader(block["hash"])["confirmations"] < 0)
        second = self.compare()
        # Three rewards, and both fees burned once on the new branch too
        assert_equal(second["totalsupply"], parent["totalsupply"] + 30 - Decimal("0.11"))
        assert_equal(second["shieldsupply"], parent["shieldsupply"] - Decimal("0.06"))

        self.log.info("Review: the fresh node builds its chain state again")
        self.restart_node(1, args + ["-mocktime=%d" % clock, "-reindex"])
        self.connect_nodes(1, 0)
        self.sync_blocks()
        assert_equal(self.compare(), second)

    def run_test(self):
        if not self.options.tamper:
            super().run_test()
            return
        self.falsified = False
        noticed = TAMPER[self.options.tamper][3]
        try:
            super().run_test()
        except AssertionError as e:
            frames = traceback.extract_tb(e.__traceback__)
            assert_true(self.falsified, "failed before the report was falsified")
            inner = [f for f in frames if f.filename.endswith("sapling_supply.py")][-1]
            assert_equal(inner.name, noticed)
            self.log.info("%s: noticed in %s line %d: %s | %s",
                          self.options.tamper, inner.name, inner.lineno, inner.line, e)
            return
        raise AssertionError("%s was not noticed" % self.options.tamper)


if __name__ == '__main__':
    SaplingSupplyReviewTest().main()
