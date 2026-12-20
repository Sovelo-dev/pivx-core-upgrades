#!/usr/bin/env python3
# Copyright (c) 2020-2021 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .

from decimal import Decimal

from test_framework.test_framework import PivxTestFramework
from test_framework.util import (
    assert_equal,
    assert_raises,
    assert_true,
)

class SaplingSupplyTest(PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.extra_args = [['-nuparams=v5_shield:1', '-nuparams=PIVX_v5.5:250']]

    def generate_and_sync(self, count):
        assert count > 0
        height = self.nodes[0].getblockcount()
        node = self.nodes[0]
        before = self.balances()
        for block in node.generate(count):
            before = self.account(node.getblock(block, 2), before, False)
        assert_equal(self.balances(), before)
        assert_equal(height + count, self.nodes[0].getblockcount())

    def check_shield_supply(self, z_supply):
        self.log.info("Checking supply...")
        assert_equal(self.nodes[0].getsupplyinfo()['shieldsupply'], Decimal("%.8f" % z_supply))
        self.log.info("OK. Shield supply is %.8f" % z_supply)

    def balances(self, fresh=True):
        node = self.nodes[0]
        tip = node.getbestblockhash()
        info = node.getsupplyinfo(fresh)
        assert_equal(info["updateheight"], node.getblockcount())
        assert_equal(node.getbestblockhash(), tip)
        pools = (info["transparentsupply"], info["shieldsupply"], info["totalsupply"])
        assert_equal(pools[0] + pools[1], pools[2])
        return pools

    def account(self, block, before, staked):
        # Derive fees from actual prevouts. The signed shielded balance is
        # positive when funds leave that pool, including a shielded fee.
        def delta(tx):
            outputs = sum(out["value"] for out in tx["vout"])
            inputs = sum(self.nodes[0].getrawtransaction(v["txid"], True)["vout"][v["vout"]]["value"]
                         for v in tx["vin"] if "txid" in v)
            return outputs - inputs

        txs = block["tx"]
        issuance = sum(delta(tx) for tx in txs[:2 if staked else 1])
        payments = txs[2 if staked else 1:]
        transfers = [Decimal(tx.get("valueBalanceSat", 0)) / 100000000 for tx in payments]
        fees = [outflow - delta(tx) for tx, outflow in zip(payments, transfers)]
        assert_true(all(f > 0 for f in fees))
        if len(fees) == 2:
            assert_true(fees[0] != fees[1])
        limit = Decimal(250 if block["height"] <= 250 else 10)
        # PoW pays the fees to the miner. PoS destroys them.
        subsidy = issuance if staked else issuance - sum(fees)
        assert_equal(subsidy, limit)
        assert_raises(AssertionError, assert_equal, subsidy, limit - Decimal("0.00000001"))
        created = issuance - sum(fees)
        if staked and fees:
            for omitted in fees:
                assert_raises(AssertionError, assert_equal, created, limit - sum(fees) + omitted)
        public = before[0] + created + sum(transfers)
        shield = before[1] - sum(transfers)
        return public, shield, before[2] + created

    def staked_payments(self):
        node = self.nodes[0]
        self.generate_and_sync(250 - node.getblockcount())
        clock = node.getblock(node.getbestblockhash())["time"] + 60
        node.setmocktime(clock)
        target = node.getnewshieldaddress()
        unit = Decimal("0.00000001")
        for case in ("empty", "transparent", "two", "shield", "private"):
            base = node.getbestblockhash()
            before = self.balances()
            ids = []
            if case in ("transparent", "two"):
                for rate in ([0.001, 0.004] if case == "two" else [0.001]):
                    assert_equal(node.settxfee(rate), True)
                    ids.append(node.sendtoaddress(node.getnewaddress(), 3))
            if case in ("shield", "private"):
                src = "from_transparent" if case == "shield" else target
                dest = target if case == "shield" else node.getnewshieldaddress()
                value = 30 if case == "shield" else 5
                ids.append(node.shieldsendmany(src, [{"address": dest, "amount": value}], 1, Decimal("0.05")))
            assert_equal(sorted(node.getrawmempool()), sorted(ids))
            assert_equal(node.getbestblockhash(), base)
            assert_equal(self.balances(), before)
            assert_equal(node.getbestblockhash(), base)
            assert_equal(sorted(node.getrawmempool()), sorted(ids))
            clock = self.generate_pos(0, clock)
            tip = node.getbestblockhash()
            block = node.getblock(tip, 2)
            assert_equal(block["previousblockhash"], base)
            assert_equal(sorted(t["txid"] for t in block["tx"][2:]), sorted(ids))
            expected = self.account(block, before, True)
            actual = self.balances()
            assert_equal(actual, expected)
            if case in ("transparent", "two"):
                assert_equal(actual[1], before[1])
                assert_true(actual[2] < before[2] + 10)
            if case == "shield":
                assert_equal(actual[1] - before[1], 30)
                assert_equal(actual[2] - before[2], Decimal("9.95"))
            if case == "private":
                assert_equal(actual[0] - before[0], 10)
                assert_equal(before[1] - actual[1], Decimal("0.05"))
                shifted = (actual[0] - unit, actual[1] + unit, actual[2])
                assert_raises(AssertionError, assert_equal, expected, shifted)
                assert_raises(AssertionError, assert_equal, actual[2], before[2] + 10)
                node.invalidateblock(tip)
                assert_equal(node.getbestblockhash(), base)
                assert_equal(self.balances(), before)
                node.reconsiderblock(tip)
                assert_equal(node.getbestblockhash(), tip)
                assert_equal(self.balances(), expected)
                self.restart_node(0, self.extra_args[0] + ["-mocktime=%d" % clock])
                assert_equal(node.getbestblockhash(), tip)
                assert_equal(self.balances(False), expected)
                assert_equal(self.balances(), expected)
                assert_equal(node.getbestblockhash(), tip)
            self.log.info("Checked full supply for %s stake", case)

    def run_test(self):
        fee = 0.05
        # First mine 101 blocks to mature one utxo
        self.log.info("Generating 101 blocks...")
        self.generate_and_sync(101)

        # Check the shield supply 0
        z_supply = 0
        self.check_shield_supply(z_supply)

        # Send 200 PIV to shield addr1
        self.log.info("Shielding 200 PIV...")
        z_addr1 = self.nodes[0].getnewshieldaddress()
        txid = self.nodes[0].shieldsendmany(
            "from_transparent", [{'address': z_addr1, 'amount': 200,
                                  'memo': "first shield coin!"}], 1, fee)
        self.sync_all()

        # Decrypted transaction details should be correct
        pt = self.nodes[0].viewshieldtransaction(txid)
        assert_equal(pt['txid'], txid)
        assert_equal(len(pt['spends']), 0)
        assert_equal(len(pt['outputs']), 1)
        out = pt['outputs'][0]
        assert_equal(out['output'], 0)
        assert_equal(out['address'], z_addr1)
        assert_equal(out['outgoing'], False)
        assert_equal(out['memoStr'], "first shield coin!")
        assert_equal(out['value'], Decimal('200'))
        assert_equal(out['valueSat'], 20000000000)

        # Check the shield supply
        self.generate_and_sync(5)
        z_supply += 200
        self.check_shield_supply(z_supply)

        # Deshield 100 coins
        self.log.info("Deshielding 100 PIV...")
        t_addr1 = self.nodes[0].getnewaddress()
        txid = self.nodes[0].shieldsendmany(
            "from_shield", [{'address': t_addr1, 'amount': 100}], 1, fee)
        self.sync_all()

        # Decrypted transaction details should be correct
        pt = self.nodes[0].viewshieldtransaction(txid)
        assert_equal(pt['txid'], txid)
        assert_equal(len(pt['spends']), 1)
        assert_equal(len(pt['outputs']), 1)

        # Check the shield supply
        self.generate_and_sync(1)
        z_supply -= (100 + fee)
        self.check_shield_supply(z_supply)

        after = self.balances()
        # Disconnect the block and check supply
        self.log.info("Disconnecting last block...")
        best_block = self.nodes[0].getbestblockhash()
        parent = self.nodes[0].getblock(best_block)["previousblockhash"]
        self.nodes[0].invalidateblock(best_block)
        assert_equal(self.nodes[0].getbestblockhash(), parent)
        assert_equal(self.balances()[2], after[2] - 250)
        z_supply += (100 + fee)
        self.check_shield_supply(z_supply)

        # Reconnect the block and check supply again
        self.log.info("Reconnecting last block...")
        self.nodes[0].reconsiderblock(best_block)
        z_supply -= (100 + fee)
        self.check_shield_supply(z_supply)
        assert_equal(self.balances(), after)
        self.staked_payments()


if __name__ == '__main__':
    SaplingSupplyTest().main()
