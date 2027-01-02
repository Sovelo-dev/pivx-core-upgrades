#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Grouping of public coins with many tiny coins from a stranger, tiny change, a removed block and a restart."""

from collections import defaultdict
from decimal import Decimal

from test_framework.messages import CTransaction, FromHex, ToHex
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error

TINY = Decimal("0.0001")
DEPOSIT = 100


def point(coin):
    return (coin["txid"], coin["vout"])


class WalletGroupsReview(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        base = ["-nuparams=v5_shield:1"]
        self.extra_args = [base, base + ["-avoidpartialspends"]]

    def confirm(self, blocks=6):
        self.sync_mempools()
        self.nodes[0].generate(blocks)
        self.sync_all()

    def pay(self, amounts, address=None):
        address = address or self.nodes[1].getnewaddress()
        for amount in amounts:
            self.nodes[0].sendtoaddress(address, amount)
        return address

    def pay_tiny(self, address, count):
        miner = self.nodes[0]
        tx = FromHex(CTransaction(), miner.createrawtransaction([], {address: TINY}))
        tx.vout *= count
        signed = miner.signrawtransaction(miner.fundrawtransaction(ToHex(tx))["hex"])
        assert signed["complete"]
        miner.sendrawtransaction(signed["hex"])

    def lock_all(self):
        wallet = self.nodes[1]
        coins = [{"txid": c["txid"], "vout": c["vout"]} for c in wallet.listunspent(0)]
        if coins:
            wallet.lockunspent(False, True, coins)

    def coins_of(self, address):
        return {point(c): c["amount"] for c in self.nodes[1].listunspent(0, 9999999, [address])}

    def spent_by(self, txid):
        return {point(v) for v in self.nodes[1].getrawtransaction(txid, True)["vin"]}

    def fund(self, amount):
        """Let the wallet choose, send nothing. No coin may get lost between inputs, outputs and fee."""
        wallet = self.nodes[1]
        raw = wallet.createrawtransaction([], {self.dest: amount})
        funded = wallet.fundrawtransaction(raw)
        tx = wallet.decoderawtransaction(funded["hex"])
        spent = [point(v) for v in tx["vin"]]
        assert_equal(len(spent), len(set(spent)))
        value = sum(wallet.gettxout(txid, n)["value"] for txid, n in spent)
        assert_equal(value, sum(o["value"] for o in tx["vout"]) + funded["fee"])
        return set(spent)

    def shield(self, amount):
        wallet = self.nodes[1]
        recipients = [{"address": wallet.getnewshieldaddress(), "amount": amount}]
        return wallet.shieldsendmany("from_transparent", recipients, 1, Decimal("0.1"))

    def run_test(self):
        miner, wallet = self.nodes
        miner.generate(120)
        self.sync_all()
        self.dest = miner.getnewaddress()

        self.log.info("A stranger sends many tiny coins to an address")
        full = self.pay([5])
        self.pay_tiny(full, 99)
        self.confirm()
        coins = self.coins_of(full)
        assert_equal(len(coins), 100)
        txid = wallet.sendtoaddress(self.dest, 1)
        assert_equal(self.spent_by(txid), set(coins))
        assert -wallet.gettransaction(txid)["fee"] < Decimal("0.01")
        self.confirm()
        assert_equal(self.coins_of(full), {})
        self.lock_all()

        over = self.pay([5])
        self.pay_tiny(over, 100)
        self.confirm()
        coins = self.coins_of(over)
        assert_equal(len(coins), 101)
        large = {p for p, amount in coins.items() if amount == 5}
        assert_equal(self.fund(1), large)
        assert_equal(self.spent_by(self.shield(1)), large)
        self.confirm()
        self.lock_all()

        self.log.info("A payment to a private address leaves no change that is too small")
        close = self.pay([3, Decimal("2.10001")])
        self.confirm()
        pool = wallet.getrawmempool()
        before = self.coins_of(close)
        assert_raises_rpc_error(-4, "to avoid creating invalid change output", self.shield, 5)
        assert_equal(wallet.getrawmempool(), pool)
        assert_equal(self.coins_of(close), before)
        wide = self.pay([4, 3])
        self.confirm()
        coins = set(self.coins_of(wide))
        assert_equal(self.spent_by(self.shield(5)), coins)
        self.confirm()
        self.lock_all()
        exact = self.pay([3, Decimal("2.1")])
        self.pay([4, 3])
        self.confirm()
        coins = set(self.coins_of(exact))
        txid = self.shield(5)
        assert_equal(self.spent_by(txid), coins)
        assert_equal(wallet.getrawtransaction(txid, True)["vout"], [])
        self.confirm()
        self.lock_all()

        self.log.info("A block with one coin of the address is taken away and comes back")
        address = self.pay([3])
        self.confirm()
        old = set(self.coins_of(address))
        self.pay([2], address)
        self.confirm(1)
        both = set(self.coins_of(address))
        assert_equal(len(both), 2)
        assert_equal(self.fund(Decimal("2.5")), both)
        tip = miner.getbestblockhash()
        for node in self.nodes:
            node.invalidateblock(tip)
        assert_equal(len(wallet.getrawmempool()), 1)
        assert_equal(self.fund(Decimal("2.5")), old)
        assert_raises_rpc_error(-32603, "Insufficient funds", self.fund, 4)
        for node in self.nodes:
            node.reconsiderblock(tip)
        assert_equal(wallet.getbestblockhash(), tip)
        assert_equal(self.fund(Decimal("2.5")), both)

        self.log.info("A restart with a payment that still waits")
        self.confirm()
        txid = wallet.sendtoaddress(self.dest, 4)
        assert_equal(self.spent_by(txid), both)
        self.sync_mempools()
        self.restart_node(1, self.extra_args[1])
        self.connect_nodes(1, 0)
        assert txid in wallet.getrawmempool()
        assert_equal(wallet.listlockunspent()["transparent"], [])
        assert not both & self.fund(Decimal("0.5"))
        self.confirm()

        self.log.info("Many amounts: of every address all coins or none")
        for amounts in ([1, 2, 3], [7, DEPOSIT], [Decimal("0.3")] * 5, [11], [6, 6]):
            self.pay(amounts)
        self.confirm()
        by_address = defaultdict(set)
        total = 0
        for coin in wallet.listunspent():
            total += coin["amount"]
            if coin["amount"] != DEPOSIT:
                by_address[coin["address"]].add(point(coin))
        # One of the 101 coins is spent, so this address is a whole group now.
        assert_equal(len(by_address[over]), 100)
        for step in range(1, 40):
            spent = self.fund((total * step / 40).quantize(TINY))
            for coins in by_address.values():
                assert coins <= spent or not coins & spent

        self.log.info("Everything can be sent at once")
        txid = wallet.sendtoaddress(self.dest, total, "", "", True)
        assert_equal(len(wallet.getrawtransaction(txid, True)["vout"]), 1)
        self.confirm()
        assert_equal(wallet.listunspent(0), [])


if __name__ == "__main__":
    WalletGroupsReview().main()
