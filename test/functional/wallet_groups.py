#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check which public inputs the wallet spends with and without address grouping."""

from decimal import Decimal

from test_framework.messages import CTransaction, FromHex, ToHex
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


def point(coin):
    return {"txid": coin["txid"], "vout": coin["vout"]}


def inputs(node, txid):
    return [point(v) for v in node.getrawtransaction(txid, True)["vin"]]


def lock_available(node):
    coins = [point(c) for c in node.listunspent()]
    if coins:
        node.lockunspent(False, True, coins)


class WalletGroups(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True
        self.base = ["-nuparams=v5_shield:1"]
        self.extra_args = [self.base, self.base, self.base + ["-avoidpartialspends"]]

    def confirm(self):
        self.sync_mempools()
        self.nodes[0].generate(6)
        self.sync_all()
        assert self.nodes[0].getblockcount() < 250

    def pay(self, node, amounts):
        address = node.getnewaddress()
        for amount in amounts:
            self.nodes[0].sendtoaddress(address, amount)
        return address

    def run_test(self):
        miner, plain, grouped = self.nodes
        miner.generate(120)
        self.sync_all()
        dest = miner.getnewaddress()

        for node in (plain, grouped):
            for _ in range(3):
                self.pay(node, [1, 0.5])
        self.confirm()
        assert_equal(len(inputs(plain, plain.sendtoaddress(dest, 0.2))), 1)
        before = grouped.listunspent()
        spent = inputs(grouped, grouped.sendtoaddress(dest, 0.2))
        assert_equal(len(spent), 2)
        addresses = {c["address"] for c in before if point(c) in spent}
        assert_equal(len(addresses), 1)
        self.confirm()
        assert_equal(grouped.listunspent(1, 999999, list(addresses)), [])

        address = self.pay(grouped, [5, 6, 7])
        self.confirm()
        coins = {c["amount"]: point(c) for c in grouped.listunspent(1, 999999, [address])}
        grouped.lockunspent(False, True, [coins[6]])
        spent = inputs(grouped, grouped.sendtoaddress(dest, 10))
        assert_equal(len(spent), 2)
        assert coins[5] in spent and coins[7] in spent
        self.confirm()
        assert_equal(grouped.listlockunspent()["transparent"], [coins[6]])
        assert_equal(grouped.gettxout(coins[6]["txid"], coins[6]["vout"])["value"], 6)

        address = self.pay(grouped, [30, 100])
        self.confirm()
        small = next(c for c in grouped.listunspent(1, 999999, [address]) if c["amount"] == 30)
        assert_equal(inputs(grouped, grouped.sendtoaddress(dest, 20)), [point(small)])
        self.confirm()

        for node in (plain, grouped):
            lock_available(node)
            self.pay(node, [8, 1])
            self.pay(node, [20])
        self.confirm()
        for node, expected in [(plain, [20]), (grouped, [1, 8])]:
            coins = node.listunspent()
            recipients = [{"address": node.getnewshieldaddress(), "amount": 8.5}]
            spent = inputs(node, node.shieldsendmany("from_transparent", recipients))
            assert_equal(sorted(c["amount"] for c in coins if point(c) in spent), expected)
            assert_equal(len(spent), len(expected))
        self.confirm()

        source = self.pay(grouped, [3, 4])
        self.confirm()
        coins = grouped.listunspent(1, 999999, [source])
        recipients = [{"address": grouped.getnewshieldaddress(), "amount": 2}]
        spent = inputs(grouped, grouped.shieldsendmany(source, recipients))
        assert_equal(len(spent), 2)
        assert all(point(c) in spent for c in coins)
        self.confirm()

        lock_available(grouped)
        source = self.pay(grouped, [1, 15])
        other = self.pay(grouped, [3, 4])
        self.confirm()
        chosen = next(point(c) for c in grouped.listunspent(1, 999999, [source]) if c["amount"] == 1)
        raw = grouped.createrawtransaction([chosen], {dest: 3})
        funded = grouped.decoderawtransaction(grouped.fundrawtransaction(raw)["hex"])
        spent = [point(v) for v in funded["vin"]]
        assert_equal(len(spent), 3)
        assert chosen in spent
        assert all(point(c) in spent for c in grouped.listunspent(1, 999999, [other]))

        # Repeat each output in one raw transaction to avoid hundreds of separate payments.
        lock_available(grouped)
        outputs = {grouped.getnewaddress(): Decimal("0.05") for _ in range(7)}
        tx = FromHex(CTransaction(), miner.createrawtransaction([], outputs))
        tx.vout *= 100
        raw = miner.fundrawtransaction(ToHex(tx))["hex"]
        signed = miner.signrawtransaction(raw)
        assert signed["complete"]
        miner.sendrawtransaction(signed["hex"])
        self.confirm()
        assert_equal(len(grouped.listunspent()), 700)
        pool = grouped.getrawmempool()
        assert_raises_rpc_error(-4, "Transaction too large. The setting -avoidpartialspends spends all coins "
                                "of an address together. Send a smaller amount.", grouped.sendtoaddress, dest, 34)
        assert_equal(grouped.getrawmempool(), pool)
        assert_equal(len(grouped.listunspent()), 700)

        self.restart_node(2, self.base)
        self.connect_nodes(2, 0)
        self.sync_all()
        lock_available(grouped)
        self.pay(grouped, [1, 0.5])
        self.confirm()
        assert_equal(len(inputs(grouped, grouped.sendtoaddress(dest, 0.2))), 1)
        self.confirm()


if __name__ == "__main__":
    WalletGroups().main()
