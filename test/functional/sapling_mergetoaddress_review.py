#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php.
"""Try mergetoshieldaddress with unusual coins, the largest payment, a change of the chain and a restart."""

from decimal import Decimal

from test_framework.address import byte_to_base58
from test_framework.messages import CTransaction, FromHex
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, wait_until

PUBLIC = "from_transparent"
PRIVATE = "from_shield"


class MergeToShieldReview(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:1", "-nuparams=PIVX_v5.6:1"] for _ in range(2)]

    def mine(self, blocks=1):
        self.sync_mempools()
        hashes = self.nodes[1].generate(blocks)
        self.sync_all()
        return hashes

    def refuse(self, code, message, *args):
        wallet = self.nodes[0]
        before = wallet.getrawmempool()
        assert_raises_rpc_error(code, message, wallet.mergetoshieldaddress, *args)
        assert_equal(wallet.getrawmempool(), before)

    def test_foreign_kinds(self, target):
        self.log.info("Delegated and watched coins stay, coins of an exchange address can go in")
        wallet, miner = self.nodes
        miner.sendtoaddress(wallet.getnewaddress(), 30)
        self.mine()
        # This wallet holds the key of the owner and the key of the staker.
        owner = wallet.getnewaddress()
        cold = wallet.delegatestake(wallet.getnewstakingaddress(), 10, owner)["txid"]
        watched = miner.getnewaddress()
        wallet.importaddress(watched, "", False)
        for value in (5, 6, 7):
            miner.sendtoaddress(watched, value)
        self.mine()
        assert_equal(len([c for c in wallet.listunspent() if c["address"] == watched]), 3)
        self.refuse(-6, "No eligible public coins", owner, target)
        self.refuse(-5, "spendable", watched, target)
        trial = wallet.mergetoshieldaddress(PUBLIC, target, None, None, True)
        assert_equal((trial["coins"], trial["remaining_coins"]), (1, 0))
        assert 19 < trial["amount"] < 20  # only the change of the delegation

        exchange = wallet.getnewexchangeaddress()
        for value in (3, 4):
            miner.sendtoaddress(exchange, value)
        self.mine()
        paid = wallet.mergetoshieldaddress(exchange, target)
        assert_equal((paid["from"], paid["coins"], paid["amount"]), (exchange, 2, 7))
        self.mine()
        assert_equal(wallet.gettransaction(paid["txid"])["confirmations"], 1)
        assert_equal(wallet.getshieldbalance(), paid["received"])
        assert wallet.gettxout(cold, 0) is not None and wallet.gettxout(cold, 1) is not None
        return paid["received"]

    def test_largest(self, target):
        self.log.info("500 coins of an uncompressed key make the largest public payment")
        wallet, miner = self.nodes
        wallet.importprivkey(byte_to_base58(bytes([7] * 32), 239), "large", False)
        [large] = wallet.getaddressesbylabel("large")
        tx = FromHex(CTransaction(), miner.createrawtransaction([], {large: Decimal("0.05")}))
        tx.vout = tx.vout * 501
        raw = miner.fundrawtransaction(tx.serialize().hex())["hex"]
        miner.sendrawtransaction(miner.signrawtransaction(raw)["hex"])
        self.mine()
        trial = wallet.mergetoshieldaddress(PUBLIC, target, 500, None, True)
        assert_equal((trial["from"], trial["coins"], trial["amount"]), (large, 500, 25))
        assert_equal(trial["remaining_coins"], 2)
        paid = wallet.mergetoshieldaddress(large, target, 500)
        txid = paid.pop("txid")
        assert_equal(paid["fee"], trial["fee"])
        assert_equal((paid["remaining_coins"], paid["remaining_amount"]), (1, Decimal("0.05")))
        size = len(wallet.getrawtransaction(txid)) // 2
        self.log.info("size %d, fee %s", size, paid["fee"])
        assert size > 85000
        assert Decimal("0.00001") * size <= paid["fee"] < 1
        return large, txid, paid["received"]

    def test_chain(self, target, large, txid, received, first):
        self.log.info("A block goes away and the wallet starts again: no coin is used twice")
        wallet, miner = self.nodes
        [block] = self.mine()
        assert_equal(wallet.getshieldbalance(), first + received)
        wallet.invalidateblock(block)
        assert_equal(wallet.getrawmempool(), [txid])

        def one_left():
            left = wallet.mergetoshieldaddress(large, target, 500, None, True)
            assert_equal((left["coins"], left["amount"], left["remaining_coins"]), (1, Decimal("0.05"), 0))
            self.refuse(-6, "5 confirmations", PRIVATE, target)

        one_left()
        self.restart_node(0, self.extra_args[0])
        wait_until(lambda: wallet.getrawmempool() == [txid])
        one_left()
        wallet.reconsiderblock(block)
        self.connect_nodes(0, 1)
        self.sync_blocks()
        assert_equal(wallet.getshieldbalance(), first + received)
        one = wallet.mergetoshieldaddress(large, target)
        self.mine(5)
        # All three private coins go into one payment, and the other node takes it.
        merged = wallet.mergetoshieldaddress(PRIVATE, target)
        assert_equal((merged["coins"], merged["amount"]), (3, first + received + one["received"]))
        self.refuse(-6, "One alone", PRIVATE, target)
        self.mine()
        assert_equal(miner.getrawtransaction(merged["txid"], True)["confirmations"], 1)
        assert_equal([c["amount"] for c in wallet.listshieldunspent()], [merged["received"]])

    def test_high_fee(self, target):
        self.log.info("With a high relay fee the command names the sum and the fee, and sends nothing")
        wallet, miner = self.nodes
        address = wallet.getnewaddress()
        miner.sendtoaddress(address, Decimal("0.5"))
        self.mine()
        balances = wallet.getbalance(), wallet.getshieldbalance()
        self.restart_node(0, self.extra_args[0] + ["-minrelaytxfee=0.01"])
        for trial in (True, False):
            self.refuse(-4, "Sum 0.50 minus fee 1.181", address, target, None, None, trial)
        assert_equal((wallet.getbalance(), wallet.getshieldbalance()), balances)

    def run_test(self):
        self.nodes[1].generate(160)
        self.sync_all()
        target = self.nodes[0].getnewshieldaddress()
        first = self.test_foreign_kinds(target)
        large, txid, received = self.test_largest(target)
        self.test_chain(target, large, txid, received, first)
        self.test_high_fee(target)


if __name__ == "__main__":
    MergeToShieldReview().main()
