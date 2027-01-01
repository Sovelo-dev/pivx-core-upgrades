#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Compare public block filters with full blocks and the outputs they spend."""

from decimal import Decimal
from pathlib import Path
from time import perf_counter

from test_framework.blockfilter import basic_filter, check_vector, matches
from test_framework.messages import CTransaction, CTxOut, FromHex
from test_framework.script import CScript, OP_RETURN
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, set_node_times


def script(output):
    return bytes.fromhex(output["scriptPubKey"]["hex"])


def expected(node, height):
    block = node.getblock(node.getblockhash(height), 2)
    outputs = {script(out) for tx in block["tx"] for out in tx["vout"]}
    spent = set()
    for tx in block["tx"][1:]:
        for vin in tx["vin"]:
            prev = node.getrawtransaction(vin["txid"], True)
            spent.add(script(prev["vout"][vin["vout"]]))
    entry = {"hash": block["hash"], "height": height,
             "filter": basic_filter(block["hash"], outputs, spent)}
    return entry, block.get("previousblockhash"), outputs, spent


def page(records, start, count):
    result = {"filters": [r[0] for r in records[start:start + count]]}
    if start:
        result["previousblockhash"] = records[start][1]
    return result


class BlockFiltersTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-txindex=1"], ["-disablewallet", "-txindex=0"]]

    def payments(self):
        node = self.nodes[0]
        node.generate(240)
        ordinary = node.sendtoaddress(node.getnewaddress(), 10)
        exchange = node.sendtoaddress(node.getnewexchangeaddress(), 11)
        cold = node.delegatestake(node.getnewstakingaddress(), 12, node.getnewaddress())["txid"]
        block = node.getblock(node.generate(1)[0], 2)

        def output(txid, amount):
            tx = next(tx for tx in block["tx"] if tx["txid"] == txid)
            return next(out for out in tx["vout"] if out["value"] == amount)

        coin = output(ordinary, 10)
        assert script(coin).startswith(bytes.fromhex("76a914"))
        assert script(output(exchange, 11)).startswith(bytes.fromhex("e0"))
        assert script(output(cold, 12)).startswith(bytes.fromhex("76a97b63"))

        # Spend exactly the ordinary coin and add a data output.
        raw = node.createrawtransaction([{"txid": ordinary, "vout": coin["n"]}],
                                        {node.getnewaddress(): Decimal("9.99")})
        tx = FromHex(CTransaction(), raw)
        tx.vout.append(CTxOut(0, CScript([OP_RETURN, b"test"])))
        node.sendrawtransaction(node.signrawtransaction(tx.serialize().hex())["hex"])
        node.generate(9)
        self.clock = node.getblock(node.getbestblockhash())["time"] + 60
        set_node_times(self.nodes, self.clock)
        for _ in range(12):
            self.clock = self.generate_pos(0, self.clock)
        self.sync_blocks()
        return script(coin)

    def check_pages(self, records):
        for node in self.nodes:
            scan = node.getblockfilters(0, 1000)
            assert_equal(scan, page(records, 0, 1000))
            for entry, (_, _, outputs, spent) in zip(scan["filters"], records):
                for item in (outputs | spent):
                    if item and item[0] != 0x6a:
                        assert matches(entry["hash"], entry["filter"], item), entry
            for start in range(len(records)):
                assert_equal(node.getblockfilters(start), page(records, start, 1))
            for start in range(0, len(records), 7):
                assert_equal(node.getblockfilters(start, 7), page(records, start, 7))

    def run_test(self):
        check_vector()
        node, peer = self.nodes
        coin = self.payments()
        tip = node.getblockcount()
        assert_equal(tip, 262)
        for bad in (-1, 1.5, "1", "1x", True, None, [], {}, 2147483648):
            assert_raises_rpc_error(-8, "Expected", node.getblockfilters, bad)
            assert_raises_rpc_error(-8, "Expected", node.getblockfilters, 0, bad)
        for count in (0, 1001):
            assert_raises_rpc_error(-8, "Expected", node.getblockfilters, 0, count)
        assert_raises_rpc_error(-8, "out of range", node.getblockfilters, tip + 1)
        assert_raises_rpc_error(-1, "getblockfilters", node.getblockfilters)
        assert_raises_rpc_error(-1, "getblockfilters", node.getblockfilters, 1, 2, 3)

        records = [expected(node, h) for h in range(tip + 1)]
        assert_equal(records[0][0]["filter"], "018f1a30")
        assert coin in records[242][3] and coin not in records[242][2]
        assert any(s.startswith(b"\x6a") for s in records[242][2])
        self.check_pages(records)
        start = perf_counter()
        result = peer.getblockfilters(1, 250)
        self.log.info("One request for 250 blocks took %.3f ms", 1000 * (perf_counter() - start))
        assert_equal(result, page(records, 1, 250))

        self.restart_node(1, self.extra_args[1] + ["-mocktime=%d" % self.clock])
        original = page(records, 0, 1000)
        assert_equal(peer.getblockfilters(0, 1000), original)
        undo = Path(peer.datadir) / "regtest" / "blocks" / "rev00000.dat"
        saved = undo.with_suffix(".saved")
        undo.rename(saved)
        try:
            assert_equal(peer.getblockfilters(0), page(records, 0, 1))
            for height, count in [(0, 2), (1, 1), (240, 7), (tip, 1000)]:
                assert_raises_rpc_error(-32603, "Can't read undo data from disk",
                                        peer.getblockfilters, height, count)
        finally:
            saved.rename(undo)
        assert_equal(peer.getblockfilters(0, 1000), original)

        # The peer stays disconnected. Build a shorter branch so reconsideration
        # selects the original tip again.
        fork = tip - 2
        old = records[fork][0]["hash"]
        node.invalidateblock(old)
        assert_equal(node.getblockfilters(0, 1000), page(records, 0, fork))
        for _ in range(2):
            self.clock = self.generate_pos(0, self.clock)
        replacement = [expected(node, h) for h in range(fork, tip)]
        assert replacement[0][0]["hash"] != old
        assert_equal(node.getblockfilters(0, 1000), page(records[:fork] + replacement, 0, 1000))
        node.reconsiderblock(old)
        assert_equal(node.getblockfilters(0, 1000), original)


if __name__ == '__main__':
    BlockFiltersTest().main()
