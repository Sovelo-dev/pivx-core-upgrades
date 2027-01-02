#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Compare testmempoolaccept with what sendrawtransaction does afterwards.

The two nodes stay connected. Both commands must refuse damaged and odd
transactions with the same words. After an undone block and after a restart the
answers follow the chain and the mempool. A question reaches no peer.
"""

from decimal import Decimal

from test_framework.authproxy import JSONRPCException
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, wait_until

FEE = Decimal("0.001")
SHIELD_FEE = Decimal("0.05")


class MempoolAcceptReviewTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:1", "-limitancestorcount=3"]] * 2

    def ask(self, raw, *options):
        before = self.asked.getrawmempool(), self.asked.getmempoolinfo(), self.asked.getbestblockhash()
        result = self.asked.testmempoolaccept([raw], *options)
        assert_equal((self.asked.getrawmempool(), self.asked.getmempoolinfo(), self.asked.getbestblockhash()), before)
        assert_equal(len(result), 1)
        return result[0]

    def same_refusal(self, raw):
        """Both commands must refuse with the same words. Returns the reason, or None if it is no transaction."""
        try:
            answer = self.ask(raw)
        except JSONRPCException as e:
            assert_equal((e.error["code"], e.error["message"]), (-22, "TX decode failed"))
            answer = None
        try:
            self.asked.sendrawtransaction(raw)
        except JSONRPCException as e:
            code, message = e.error["code"], e.error["message"]
        else:
            raise AssertionError("sent, but the question said %s: %s" % (answer, raw))
        if answer is None:
            assert_equal((code, message), (-22, "TX decode failed"))
            return None
        assert_equal(answer["allowed"], False)
        assert "fee" not in answer and "size" not in answer
        reason = answer["reject-reason"]
        assert reason
        if reason == "missing-inputs":
            assert_equal((code, message), (-25, "Missing inputs"))
        else:
            assert_equal((code, message), (-26, "%s: %s" % (reason, answer.get("reject-details", ""))))
        return reason

    def payment(self, inputs, outputs):
        raw = self.miner.createrawtransaction([{"txid": c["txid"], "vout": c["vout"]} for c in inputs], outputs)
        signed = self.miner.signrawtransaction(raw)
        return signed["hex"]

    def simple(self, coin, fee=FEE):
        return self.payment([coin], {self.miner.getnewaddress(): coin["amount"] - fee})

    def damaged(self, raw, step):
        """Flip one bit in many places. Nothing of this may pass or stop the node."""
        reasons = set()
        for index in range(0, len(raw) // 2, step):
            data = bytearray.fromhex(raw)
            data[index] ^= 1 << (index % 8)
            reasons.add(self.same_refusal(data.hex()))
        self.log.info("Reasons: %s", sorted(str(r) for r in reasons))
        assert len(reasons) >= 3, reasons

    def odd(self, coins):
        address = self.miner.getnewaddress()
        coin = coins[0]
        amount = coin["amount"]
        unsigned = self.miner.createrawtransaction([{"txid": coin["txid"], "vout": coin["vout"]}],
                                                   {address: amount - FEE})
        for raw in (unsigned,
                    self.payment([coin, coin], {address: 2 * amount - FEE}),
                    self.payment([coin], {address: amount + 1}),
                    self.payment([coin], {}),
                    self.payment([coin], {address: Decimal("0.00000001"),
                                          self.miner.getnewaddress(): amount - FEE})):
            assert self.same_refusal(raw) is not None
        # Nothing at all goes in. This may be unreadable or refused, but never allowed.
        self.same_refusal(self.miner.createrawtransaction([], {address: 1}))

    def silent(self, coins):
        """Ask for a good payment, then send another one. The peer hears only of the second."""
        quiet, loud = self.simple(coins[0]), self.simple(coins[1])
        named = self.asked.testmempoolaccept(rawtxs=[quiet], allowhighfees=False)
        assert_equal(named, [self.ask(quiet)])
        assert_equal(named[0]["allowed"], True)
        txid = self.asked.sendrawtransaction(loud)
        wait_until(lambda: txid in self.miner.getrawmempool(), timeout=90)
        for node in self.nodes:
            assert_equal(node.getrawmempool(), [txid])
        return quiet, loud

    def chain_of_payments(self, coin):
        """Payments that wait on each other, up to the limit of three."""
        for waiting in range(4):
            raw = self.simple(coin)
            answer = self.ask(raw)
            if waiting == 3:
                assert_equal(self.same_refusal(raw), "too-long-mempool-chain")
                break
            assert_equal(answer["fee"], FEE)
            assert_equal(self.asked.sendrawtransaction(raw), answer["txid"])
            entry = self.asked.getrawmempool(True)[answer["txid"]]
            assert_equal((entry["fee"], entry["size"]), (answer["fee"], answer["size"]))
            self.sync_mempools()
            coin = {"txid": answer["txid"], "vout": 0, "amount": coin["amount"] - FEE}

    def undone_block(self, quiet, loud):
        """The answer follows the chain when a block is undone and comes back."""
        tip = self.miner.generate(1)[0]
        self.sync_blocks()
        height = self.asked.getblockcount()
        assert_equal(self.asked.getrawmempool(), [])
        assert_equal(self.ask(loud)["reject-reason"], "txn-already-known")

        # The youngest coinbase that may be spent now is too young one block earlier.
        youngest = None
        for depth in range(95, 106):
            txid = self.miner.getblock(self.miner.getblockhash(height - depth))["tx"][0]
            out = self.miner.gettxout(txid, 0)
            if out is None:
                continue
            raw = self.simple({"txid": txid, "vout": 0, "amount": out["value"]})
            if self.ask(raw)["allowed"]:
                youngest = raw
                break
            assert_equal(self.ask(raw)["reject-reason"], "bad-txns-premature-spend-of-coinbase-coinstake")
        assert youngest is not None

        self.asked.invalidateblock(tip)
        assert_equal(self.asked.getblockcount(), height - 1)
        assert_equal(self.ask(youngest)["reject-reason"], "bad-txns-premature-spend-of-coinbase-coinstake")
        assert_equal(self.ask(loud)["reject-reason"], "txn-already-in-mempool")
        assert_equal(self.ask(quiet)["allowed"], True)
        self.asked.reconsiderblock(tip)
        assert_equal(self.asked.getbestblockhash(), tip)
        assert_equal(self.ask(youngest)["allowed"], True)
        assert_equal(self.ask(loud)["reject-reason"], "txn-already-known")

    def restart(self, quiet, coin):
        """A restart keeps what waits and knows nothing of what was only asked."""
        answer = self.ask(quiet)
        coins = self.asked.gettxoutsetinfo()
        sent = self.simple(coin)
        txid = self.asked.sendrawtransaction(sent)
        self.sync_mempools()
        self.restart_node(1)
        self.asked = self.nodes[1]
        wait_until(lambda: self.asked.getrawmempool() == [txid], timeout=60)
        assert_equal(self.ask(sent)["reject-reason"], "txn-already-in-mempool")
        assert_equal(self.ask(quiet), answer)
        after = self.asked.gettxoutsetinfo()
        for key in ("height", "bestblock", "txouts", "total_amount"):
            assert_equal(after[key], coins[key])
        self.connect_nodes(0, 1)

    def run_test(self):
        self.miner, self.asked = self.nodes
        self.miner.generate(125)
        self.sync_blocks()
        coins = self.miner.listunspent()
        assert len(coins) >= 8, len(coins)

        self.log.info("Damaged and odd public payments")
        self.damaged(self.simple(coins[0]), 1)
        self.odd(coins)

        self.log.info("Two inputs, and a peer that hears nothing")
        both = self.payment(coins[:2], {self.miner.getnewaddress(): coins[0]["amount"] + coins[1]["amount"] - FEE})
        assert_equal(self.ask(both)["fee"], FEE)
        quiet, loud = self.silent(coins[2:4])

        self.log.info("Waiting payments that build on each other")
        self.chain_of_payments(coins[4])

        self.log.info("An undone block")
        self.undone_block(quiet, loud)

        self.log.info("A restart")
        self.restart(quiet, coins[5])
        self.miner.generate(1)
        self.sync_blocks()

        self.log.info("Damaged private payments")
        source = self.miner.getnewshieldaddress()
        shield = self.miner.rawshieldsendmany("from_transparent", [{"address": source, "amount": 10}], 1, SHIELD_FEE)
        self.damaged(shield, 9)
        assert_equal(self.ask(shield)["fee"], SHIELD_FEE)
        self.asked.sendrawtransaction(shield)
        self.sync_mempools()
        self.miner.generate(1)
        self.sync_blocks()
        back = self.miner.rawshieldsendmany(source, [{"address": self.miner.getnewaddress(), "amount": 4}], 1, SHIELD_FEE)
        self.damaged(back, 9)
        answer = self.ask(back)
        assert_equal((answer["allowed"], answer["fee"], answer["size"]), (True, SHIELD_FEE, len(back) // 2))
        # The anchor of the private coin goes away with its block.
        tip = self.asked.getbestblockhash()
        self.asked.invalidateblock(tip)
        assert_equal(self.ask(back)["reject-reason"], "bad-txns-shielded-requirements-not-met")
        self.asked.reconsiderblock(tip)
        assert_equal(self.ask(back), answer)
        assert_equal(self.asked.sendrawtransaction(back), answer["txid"])


if __name__ == "__main__":
    MempoolAcceptReviewTest().main()
