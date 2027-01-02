#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.

from decimal import Decimal
from time import monotonic

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error


PUBLIC = "from_transparent"
PRIVATE = "from_shield"


class MergeToShield(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        self.extra_args = [["-nuparams=v5_shield:1"] for _ in range(2)]

    def mine(self, blocks=1):
        self.sync_mempools()
        self.nodes[1].generate(blocks)
        self.sync_all()
        assert self.nodes[0].getblockcount() < 250

    def reject(self, *args, code=None, message=None):
        wallet = self.nodes[0]
        before = wallet.getrawmempool()
        assert_raises_rpc_error(code, message, wallet.mergetoshieldaddress, *args)
        assert_equal(wallet.getrawmempool(), before)

    def check_arguments(self, a, target):
        wallet, miner = self.nodes
        watch = miner.getnewshieldaddress()
        wallet.importsaplingviewingkey(miner.exportsaplingviewingkey(watch), "no")
        foreign = miner.getnewshieldaddress()
        script = wallet.addmultisigaddress(1, [a, wallet.getnewaddress()])
        for source in ("from_trans_cold", "?", miner.getnewaddress(), foreign, watch,
                       wallet.getnewstakingaddress(), script):
            self.reject(source, target, code=-5)
        for dest in (a, "?", foreign, watch):
            self.reject(PUBLIC, dest, code=-5)
        for count in (0, -1, 501, 1.5, "5", True):
            self.reject(PUBLIC, target, count)
        for count in (1, 51):
            self.reject(PRIVATE, target, count, code=-8)
        for amount in (0, -1, "bad"):
            self.reject(PUBLIC, target, None, amount)
        for trial in (0, 1, "false", [], {}):
            self.reject(PUBLIC, target, None, None, trial)
        self.reject(PUBLIC, target, None, None, False, 0)

    def payment(self, source, target, values, *options):
        wallet = self.nodes[0]
        merge = wallet.mergetoshieldaddress
        before = wallet.listunspent()
        preview = merge(source, target, *options, True)
        assert_equal(wallet.listunspent(), before)
        assert_equal(wallet.getrawmempool(), [])
        assert "txid" not in preview
        started = monotonic()
        paid = merge(source, target) if options == (None, None) else merge(source, target, *options)
        elapsed = monotonic() - started
        txid = paid.pop("txid")
        assert_equal(paid, preview)
        tx = wallet.getrawtransaction(txid, True)
        assert_equal(tx["vout"], [])
        assert_equal(len(tx["vShieldOutput"]), 1)
        n = len(values)
        assert_equal(paid["coins"], n)
        assert_equal(paid["amount"], sum(values))
        public = "from" in paid
        if public:
            inputs = {(c["txid"], c["vout"]): (c["address"], c["amount"]) for c in before}
            actual = [inputs[v["txid"], v["vout"]] for v in tx["vin"]]
            assert_equal(sorted(actual), [(paid["from"], value) for value in sorted(values)])
            assert_equal(tx["vShieldSpend"], [])
        else:
            assert_equal(tx["vin"], [])
            assert_equal(len(tx["vShieldSpend"]), n)
            if n == 20:
                self.log.info("Merge of 20 private coins took %.3f seconds", elapsed)
        size = 1033 + (148 if public else 384) * n
        assert len(tx["hex"]) // 2 <= size
        assert_equal(paid["fee"], Decimal("0.00001") * size)
        assert_equal(paid["received"], sum(values) - paid["fee"])
        self.mine()
        notes = [(c["address"], c["amount"]) for c in wallet.listshieldunspent() if c["txid"] == txid]
        assert_equal(notes, [(target, paid["received"])])
        return paid

    def run_test(self):
        wallet, miner = self.nodes
        merge = wallet.mergetoshieldaddress
        self.mine(160)
        a, b = wallet.getnewaddress(), wallet.getnewaddress()
        target = wallet.getnewshieldaddress()
        for value in [*range(1, 14), 100, Decimal("0.001")]:
            miner.sendtoaddress(a, value)
        for value in (20, 21, 22):
            miner.sendtoaddress(b, value)
        self.mine()
        locked = [{"txid": c["txid"], "vout": c["vout"]} for c in wallet.listunspent() if c["amount"] == 13]
        assert_equal(len(locked), 1)
        wallet.lockunspent(False, True, locked)
        self.check_arguments(a, target)

        trial = miner.mergetoshieldaddress(PUBLIC, miner.getnewshieldaddress(), 500, None, True)
        eligible = [c["amount"] for c in miner.listunspent() if c["address"] == trial["from"]
                    and c["amount"] != 100 and c["amount"] >= Decimal("0.01446")]
        assert_equal((trial["coins"], trial["amount"]), (len(eligible), sum(eligible)))

        first = self.payment(PUBLIC, target, range(1, 6), 5, None)
        assert_equal(first, {"from": a, "coins": 5, "amount": 15, "fee": Decimal("0.01773"),
                             "received": Decimal("14.98227"), "remaining_coins": 10, "remaining_amount": 126,
                             "skipped_deposits": 1, "skipped_small": 1})
        second = self.payment(PUBLIC, target, [6, 7], None, 7)
        assert_equal(second["remaining_coins"], 0)
        third = self.payment(PUBLIC, target, range(8, 13), None, None)
        fourth = self.payment(PUBLIC, target, [20, 21, 22], None, None)
        assert_equal([third["from"], fourth["from"]], [a, b])
        self.reject(PUBLIC, target, code=-6, message="1 possible deposits and 1 small")
        self.reject(a, target, code=-6, message="1 possible deposits and 1 small")
        assert_equal(wallet.listlockunspent()["transparent"], locked)
        assert_equal(sorted(c["amount"] for c in wallet.listunspent()), [Decimal("0.001"), 100])
        self.reject(PRIVATE, target, code=-6, message="5 confirmations")
        self.mine(4)
        amounts = [p["received"] for p in (first, second, third, fourth)]
        merged = self.payment(PRIVATE, target, amounts, None, None)
        assert_equal(merged["received"], Decimal("140.91079"))
        self.mine(4)
        self.reject(PRIVATE, target, code=-6, message="One alone")

        tiny = wallet.getnewaddress()
        miner.sendtoaddress(tiny, Decimal("0.02"))
        for value in (8, 9):
            miner.sendtoaddress(b, value)
        self.mine()
        self.reject(tiny, target, code=-4, message="0.02 minus fee 0.01181")
        self.reject(tiny, target, None, None, True, code=-4)
        # Equal counts favor the larger total, then the first key ID in byte order.
        other = wallet.getnewaddress()
        for value in (5, 14):
            miner.sendtoaddress(other, value)
        self.mine()
        assert_equal(merge(PUBLIC, target, None, None, True)["from"], other)
        miner.sendtoaddress(b, 7)
        miner.sendtoaddress(other, 5)
        self.mine()
        scripts = {c["address"]: c["scriptPubKey"] for c in wallet.listunspent()}
        preferred = min((b, other), key=scripts.get)
        assert_equal(merge(PUBLIC, target, None, None, True)["from"], preferred)
        private = wallet.getnewshieldaddress()
        self.payment(b, private, [7, 8], 2, None)
        miner.sendtoaddress(private, 2)
        self.mine(5)
        self.payment(private, target, [2, Decimal("14.98671")], None, None)

        # Fund separate addresses together, then exercise the default private limit.
        values = [Decimal(i) / 10 for i in range(1, 22)]
        recipients = [{"address": wallet.getnewshieldaddress(), "amount": i} for i in values]
        miner.shieldsendmany(PUBLIC, recipients)
        self.mine(5)
        note = next(c for c in wallet.listshieldunspent() if c["amount"] == values[0])
        lock = [{"txid": note["txid"], "vout": note["outindex"]}]
        wallet.lockunspent(False, False, lock)
        assert_equal(merge(PRIVATE, target, 2, values[2], True)["amount"], Decimal("0.5"))
        wallet.lockunspent(True, False, lock)
        assert_equal(merge(PRIVATE, target, 2, values[2], True)["amount"], Decimal("0.3"))

        password = "test only"
        wallet.encryptwallet(password)
        for staking in (False, True):
            if staking:
                wallet.walletpassphrase(password, 300, True)
            for trial in (True, False):
                self.reject(PRIVATE, target, None, None, trial, code=-13)
        wallet.walletlock()
        wallet.walletpassphrase(password, 300)
        batch = self.payment(PRIVATE, target, values[:20], None, None)
        assert_equal(batch["remaining_coins"], 3)
        balances = wallet.getbalance(), wallet.getshieldbalance("*")
        self.restart_node(0, self.extra_args[0])
        wallet.walletpassphrase(password, 300)
        assert_equal((wallet.getbalance(), wallet.getshieldbalance("*")), balances)

        # Private payments are switched off: the command refuses.
        wallet.setmocktime(4070908801)
        try:
            self.reject(PUBLIC, target, code=-8, message="maintenance")
        finally:
            wallet.setmocktime(0)


if __name__ == "__main__":
    MergeToShield().main()
