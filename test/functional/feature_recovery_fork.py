#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Check that rebuilding a forked chain preserves the winning state and wallet receipts."""

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_greater_than


class RecoveryForkTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 2
        self.extra_args = [["-staking=0", "-whitelist=127.0.0.1"]] * self.num_nodes

    def run_test(self):
        miner, receiver = self.nodes
        miner.generate(110)
        self.sync_blocks()
        normal = receiver.getnewaddress("ordinary")
        exchange = receiver.getnewexchangeaddress("exchange")
        self.disconnect_nodes(1, 0)
        losing = receiver.generate(1)[0]
        losing_coinbase = receiver.getblock(losing)["tx"][0]
        reward = receiver.gettxout(losing_coinbase, 0)
        assert_equal(reward["coinbase"], True)
        assert_greater_than(reward["value"], 0)
        assert_equal(receiver.getwalletinfo()["immature_balance"], reward["value"])
        txid = miner.sendmany("", {normal: 7, exchange: 11})
        winning = miner.generate(2)
        assert losing != winning[0]
        self.connect_nodes(1, 0)
        self.sync_blocks()
        reference = miner.gettxoutsetinfo()
        assert_equal(reference["bestblock"], winning[-1])

        def check_recovery():
            assert_equal(receiver.getblockhash(111), winning[0])
            assert_equal(receiver.getbestblockhash(), winning[-1])
            assert_equal(receiver.gettxoutsetinfo()["hash_serialized_2"], reference["hash_serialized_2"])
            assert_equal(receiver.gettransaction(txid)["confirmations"], 2)
            assert_equal(receiver.getreceivedbyaddress(normal), 7)
            assert_equal(receiver.getreceivedbyaddress(exchange), 11)
            assert_equal(receiver.gettxout(losing_coinbase, 0), None)
            wallet = receiver.getwalletinfo()
            assert_equal(wallet["immature_balance"], 0)
            assert_equal(wallet["unconfirmed_balance"], 0)
            assert_equal(receiver.getbalance(), 18)
            unspent = receiver.listunspent(0)
            assert_equal(len(unspent), 2)
            assert_equal({out["address"]: out["amount"] for out in unspent}, {normal: 7, exchange: 11})
            for out in unspent:
                assert_equal(out["txid"], txid)
                assert_equal(out["confirmations"], 2)
                assert_equal(out["spendable"], True)
            assert_equal(receiver.getaddressesbylabel("ordinary"), {normal: {"purpose": "receive"}})
            assert_equal(receiver.getaddressesbylabel("exchange"), {exchange: {"purpose": "exchange_address"}})

        check_recovery()
        # Remain offline throughout, so a peer cannot hide missing local state.
        self.disconnect_nodes(1, 0)
        for flags in (["-reindex-chainstate"], ["-reindex"], []):
            self.log.info("Checking isolated recovery with flags %s", flags)
            self.restart_node(1, extra_args=["-staking=0", "-checkblockindex=1", "-connect=0"] + flags)
            assert_equal(receiver.getconnectioncount(), 0)
            check_recovery()


if __name__ == "__main__":
    RecoveryForkTest().main()
