#!/usr/bin/env python3
# Copyright (c) 2018 The Zcash developers
# Copyright (c) 2020-2021 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .

from decimal import Decimal

from test_framework.test_framework import PivxTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises_rpc_error,
)


class SaplingWalletSend(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 3
        self.setup_clean_chain = True
        saplingUpgrade = ['-nuparams=v5_shield:201']
        self.extra_args = [saplingUpgrade, saplingUpgrade, saplingUpgrade]

    def run_test(self):
        self.log.info("Mining...")
        self.nodes[0].generate(2)
        self.sync_all()
        self.nodes[2].generate(200)
        self.sync_all()
        assert_equal(self.nodes[1].getblockcount(), 202)
        taddr1 = self.nodes[1].getnewaddress()
        saplingAddr1 = self.nodes[1].getnewshieldaddress()

        # Verify addresses
        assert saplingAddr1 in self.nodes[1].listshieldaddresses()
        assert_equal(self.nodes[1].getshieldbalance(saplingAddr1), Decimal('0'))
        assert_equal(self.nodes[1].getreceivedbyaddress(taddr1), Decimal('0'))

        # Test subtract fee from recipient
        self.log.info("Checking sendto[shield]address with subtract-fee-from-amt")
        node_0_bal = self.nodes[0].getbalance()
        node_1_bal = self.nodes[1].getbalance()
        txid = self.nodes[0].sendtoaddress(saplingAddr1, 10, "", "", True)
        node_0_bal -= Decimal('10')
        assert_equal(self.nodes[0].getbalance(), node_0_bal)
        self.sync_mempools()
        self.nodes[2].generate(1)
        self.sync_all()
        feeTx = self.nodes[0].gettransaction(txid)["fee"]     # fee < 0
        saplingAddr1_bal = (Decimal('10') + feeTx)
        node_1_bal += saplingAddr1_bal
        assert_equal(self.nodes[1].getbalance(), node_1_bal)

        self.log.info("Checking shieldsendmany with subtract-fee-from-amt")
        node_2_bal = self.nodes[2].getbalance()
        recipients1 = [{"address": saplingAddr1, "amount": Decimal('10')},
                       {"address": self.nodes[0].getnewshieldaddress(), "amount": Decimal('5')}]
        subtractfeefrom = [saplingAddr1]
        txid = self.nodes[2].shieldsendmany("from_transparent", recipients1, 1, 0, subtractfeefrom)
        node_2_bal -= Decimal('15')
        assert_equal(self.nodes[2].getbalance(), node_2_bal)
        self.nodes[2].generate(1)
        self.sync_all()
        feeTx = self.nodes[2].gettransaction(txid)["fee"]     # fee < 0
        node_1_bal += (Decimal('10') + feeTx)
        saplingAddr1_bal += (Decimal('10') + feeTx)
        assert_equal(self.nodes[1].getbalance(), node_1_bal)
        node_0_bal += Decimal('5')
        assert_equal(self.nodes[0].getbalance(), node_0_bal)

        self.log.info("Checking sendmany to shield with subtract-fee-from-amt")
        node_2_bal = self.nodes[2].getbalance()
        txid = self.nodes[2].sendmany('', {saplingAddr1: 10, taddr1: 10},
                                      1, "", False, [saplingAddr1, taddr1])
        node_2_bal -= Decimal('20')
        assert_equal(self.nodes[2].getbalance(), node_2_bal)
        self.nodes[2].generate(1)
        self.sync_all()
        feeTx = self.nodes[2].gettransaction(txid)["fee"]     # fee < 0
        node_1_bal += (Decimal('20') + feeTx)
        assert_equal(self.nodes[1].getbalance(), node_1_bal)
        taddr1_bal = Decimal('10') + feeTx/2
        saplingAddr1_bal += Decimal('10') + feeTx / 2
        assert_equal(self.nodes[1].getreceivedbyaddress(taddr1), taddr1_bal)
        assert_equal(self.nodes[1].getshieldbalance(saplingAddr1), saplingAddr1_bal)

        # Test Sapling Lock Notes, at this point node0 has only 1 sapling spendable note
        self.log.info("Checking lockunspent for sapling notes")

        assert_equal(len(self.nodes[1].listlockunspent()["transparent"]), 0)
        assert_equal(len(self.nodes[1].listlockunspent()["shielded"]), 0)

        assert_equal(len(self.nodes[0].listshieldunspent()), 1)
        unspent_1 = self.nodes[0].listshieldunspent()[0]
        assert unspent_1["spendable"]
        unspent_1 = {"txid": unspent_1["txid"], "vout": unspent_1["outindex"]}

        # Lock the note and verify that you cannot spend it
        self.nodes[0].lockunspent(False, False, [unspent_1])
        recipient2 = [{"address": self.nodes[2].getnewshieldaddress(), "amount": Decimal('1')}]
        assert_raises_rpc_error(-4, "Insufficient funds, no available notes to spend", self.nodes[0].shieldsendmany, "from_shield", recipient2)

        # Verify that the sapling note is locked
        output_unspent_1 = {"txid": unspent_1["txid"], "vShieldedOutput": unspent_1["vout"]}
        assert_equal(len(self.nodes[0].listlockunspent()["transparent"]), 0)
        assert_equal([output_unspent_1], self.nodes[0].listlockunspent()["shielded"])

        # Unlock the note and send the tx
        self.nodes[0].lockunspent(True, False, [unspent_1])
        assert_equal(len(self.nodes[0].listlockunspent()["transparent"]), 0)
        assert_equal(len(self.nodes[0].listlockunspent()["shielded"]), 0)
        self.nodes[0].shieldsendmany("from_shield", recipient2)

        self.sync_mempools()
        self.nodes[2].generate(1)
        self.sync_all()
        self.check_fragmentation()
        self.check_batching()
        self.check_withdrawal_change()

    def check_withdrawal_change(self):
        recipient, sender, miner = self.nodes
        source = sender.getnewshieldaddress()
        address = recipient.getnewaddress()
        deposit = Decimal("17")
        payment = Decimal("6")
        fee = Decimal("0.05")
        change = deposit - payment - fee

        funding = miner.shieldsendmany("from_transparent", [{"address": source, "amount": deposit}])
        miner.generate(1)
        self.sync_all()
        notes = sender.listshieldunspent(1, 9999999, False, [source])
        assert_equal([(n["txid"], n["amount"], n["spendable"]) for n in notes],
                     [(funding, deposit, True)])
        txid = sender.shieldsendmany(source, [{"address": address, "amount": payment}], 1, fee)
        self.sync_mempools()
        block = miner.generate(1)[0]
        self.sync_all()
        tx = recipient.getrawtransaction(txid, True)
        assert_equal(tx["blockhash"], block)
        assert_equal(tx["vin"], [])
        assert_equal([s["nullifier"] for s in tx["vShieldSpend"]], [notes[0]["nullifier"]])
        assert_equal(len(tx["vShieldOutput"]), 1)
        assert_equal(tx["valueBalanceSat"], int((payment + fee) * 100000000))
        assert_equal([(v["scriptPubKey"]["addresses"], v["value"]) for v in tx["vout"]],
                     [([address], payment)])
        assert_equal(recipient.getreceivedbyaddress(address, 1), payment)

        # Other notes in any of the wallets must not satisfy the change check.
        for wallet in self.nodes:
            outputs = [n for n in wallet.listshieldunspent(1, 9999999, True)
                       if n["txid"] == txid]
            actual = [(n["address"], n["amount"], n["spendable"]) for n in outputs]
            assert_equal(actual, [(source, change, True)] if wallet is sender else [])
        self.log.info("Confirmed withdrawal %s and sender-only change %s", payment, change)

    def check_fragmentation(self):
        recipient, payer, miner = self.nodes
        counts = (1, 2, 4)
        sources = {n: payer.getnewshieldaddress() for n in counts}
        target = recipient.getnewshieldaddress()
        total = Decimal("12")
        payment = Decimal("10")
        fee = Decimal("0.05")

        # Each source has the same balance. No proper subset of its notes
        # can cover the payment, so coin selection cannot mask fragmentation.
        for i in range(max(counts)):
            outputs = [{"address": sources[n], "amount": total / n} for n in counts if i < n]
            miner.shieldsendmany("from_transparent", outputs)
            miner.generate(1)
            self.sync_all()

        sizes = {}
        for n in counts:
            notes = payer.listshieldunspent(1, 9999999, False, [sources[n]])
            assert_equal(sorted(note["amount"] for note in notes), [total / n] * n)
            assert all(note["spendable"] for note in notes)
            raw = payer.rawshieldsendmany(sources[n], [{"address": target, "amount": payment}], 1, fee)
            tx = payer.decoderawtransaction(raw)
            assert_equal(tx["vin"], [])
            assert_equal(tx["vout"], [])
            assert_equal(len(tx["vShieldSpend"]), n)
            assert_equal(sorted(x["nullifier"] for x in tx["vShieldSpend"]),
                         sorted(note["nullifier"] for note in notes))
            assert_equal(len(tx["vShieldOutput"]), 2)
            assert_equal(tx["valueBalanceSat"], int(fee * 100000000))
            sizes[n] = len(bytes.fromhex(raw))
            assert_equal(tx["size"], sizes[n])
            assert_equal(payer.sendrawtransaction(raw), tx["txid"])
            self.sync_mempools()
            mined = miner.generate(1)[0]
            self.sync_all()
            assert tx["txid"] in recipient.getblock(mined)["tx"]
            assert_equal(recipient.getshieldbalance(target), payment * len(sizes))
            assert_equal(payer.getshieldbalance(sources[n]), total - payment - fee)

        self.log.info("Shielded payment bytes by spend count %s", sizes)
        assert_equal(sizes[1], 2365)
        assert_equal(sizes[2] - sizes[1], 384)
        assert_equal(sizes[4] - sizes[2], 2 * 384)

    def check_batching(self):
        recipient, payer, miner = self.nodes
        targets = [recipient.getnewshieldaddress() for _ in range(2)]
        payments = [{"address": address, "amount": Decimal(value)}
                    for address, value in zip(targets, ("4", "5"))]
        # Each alternative starts with 12 in total, with change well above dust.
        sources = [payer.getnewshieldaddress() for _ in range(3)]
        amounts = [Decimal("6"), Decimal("6"), Decimal("12")]
        miner.shieldsendmany("from_transparent", [
            {"address": source, "amount": amount} for source, amount in zip(sources, amounts)
        ])
        miner.generate(1)
        self.sync_all()

        def spend(source, balance, outputs):
            notes = payer.listshieldunspent(1, 9999999, False, [source])
            assert_equal(len(notes), 1)
            assert_equal(notes[0]["amount"], balance)
            assert_equal(notes[0]["spendable"], True)
            before = [recipient.getshieldbalance(address) for address in targets]
            # Omit the fee for both alternatives so we measure the wallet's choice.
            raw = payer.rawshieldsendmany(source, outputs)
            tx = payer.decoderawtransaction(raw)
            assert_equal(tx["vin"], [])
            assert_equal(tx["vout"], [])
            assert_equal([s["nullifier"] for s in tx["vShieldSpend"]], [notes[0]["nullifier"]])
            assert_equal(len(tx["vShieldOutput"]), len(outputs) + 1)
            size = len(bytes.fromhex(raw))
            assert_equal(tx["size"], size)
            fee = tx["valueBalanceSat"]
            assert_equal(fee, size * 1000)
            assert_equal(payer.sendrawtransaction(raw), tx["txid"])
            self.sync_mempools()
            block = miner.generate(1)[0]
            self.sync_all()
            assert_equal(tx["txid"] in recipient.getblock(block)["tx"], True)
            sent = {out["address"]: out["amount"] for out in outputs}
            for address, previous in zip(targets, before):
                assert_equal(recipient.getshieldbalance(address), previous + sent.get(address, 0))
            change = balance - sum(sent.values()) - Decimal(fee) / 100000000
            assert_equal(payer.getshieldbalance(source), change)
            return size, fee

        first = spend(sources[0], amounts[0], payments[:1])
        second = spend(sources[1], amounts[1], payments[1:])
        batch = spend(sources[2], amounts[2], payments)
        separate = first[0] + second[0]
        saved_fee = first[1] + second[1] - batch[1]
        assert_equal((first[0], second[0], batch[0]), (2365, 2365, 3313))
        assert_equal(separate - batch[0], 1417)
        assert_equal(saved_fee, 1417000)
        self.log.info("Separate %d bytes, batched %d bytes, saved %d fee units",
                      separate, batch[0], saved_fee)


if __name__ == '__main__':
    SaplingWalletSend().main()
