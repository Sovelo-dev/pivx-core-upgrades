#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Try odd texts, shared fees, a private source, a chain change and other wallets with joined addresses."""

from sapling_wallet import WalletSaplingTest
from test_framework.util import assert_equal, assert_raises_rpc_error

SOURCE = "from_transparent"
SPORK = "SPORK_20_SAPLING_MAINTENANCE"


def recipient(address, amount=1):
    return {"address": address, "amount": amount}


class UnifiedAddressReviewTest(WalletSaplingTest):
    def set_test_params(self):
        super().set_test_params()
        self.setup_clean_chain = True
        self.num_nodes = 3
        self.extra_args = [self.extra_args[0]] + [["-nuparams=v5_shield:201"]] * 2

    def mine(self, blocks=1):
        self.sync_mempools()
        self.nodes[0].generate(blocks)
        self.sync_all()

    def run_test(self):
        payer, owner, _ = self.nodes
        payer.generate(202)
        self.sync_all()
        self.public = owner.getnewaddress()
        self.private = owner.getnewshieldaddress()
        self.extra = owner.getnewaddress()
        self.ua = owner.createunifiedaddress(self.public, self.private)

        self.odd_texts()
        self.shared_fee()
        self.private_source()
        self.other_commands()
        self.maintenance()
        self.chain_change()
        self.other_wallets()
        assert_equal(self.nodes[1].getreceivedbyaddress(self.public), 0)

    def odd_texts(self):
        self.log.info("Capital letters are the same address, broken texts are refused")
        payer, owner, _ = self.nodes
        ua, loud = self.ua, self.ua.upper()
        info = owner.validateaddress(loud)
        assert_equal([info["isvalid"], info["ismine"], info["transparentaddress"], info["shieldaddress"]],
                     [True, True, self.public, self.private])
        assert_raises_rpc_error(-8, "duplicated address", payer.sendmany, "", {ua: 1, loud: 2})
        assert_raises_rpc_error(-8, "duplicated address", payer.shieldsendmany, SOURCE,
                                [recipient(ua), recipient(loud)])

        unified = [ua[:-1], ua + "q", ua + " ", ua + "\0", ua[:-1] + ua[-1].upper() + "Q", "pturegtest1",
                   "psuregtest1", "psuregtest" + ua[len("pturegtest"):], "pturegtest1" + "q" * 5000]
        plain = [" " + ua, "\0" + ua, ua + "1", ua + ua, ua.replace("pturegtest", "ptutest", 1), "1" + ua, "1", ""]
        for bad in unified + plain:
            info = payer.validateaddress(bad)
            assert_equal(info["isvalid"], False)
            assert_equal("isunified" in info, bad in unified)
            assert_equal("error" in info, bad in unified)
            assert_raises_rpc_error(-5, None, payer.sendtoaddress, bad, 1)
            assert_raises_rpc_error(-5, None, payer.sendmany, "", {bad: 1})
            # One bad receiver stops the whole payment.
            assert_raises_rpc_error(-5, None, payer.sendmany, "", {self.extra: 1, bad: 1})
            code = -5 if bad in unified else -8
            for send in [payer.shieldsendmany, payer.rawshieldsendmany]:
                assert_raises_rpc_error(code, None, send, SOURCE, [recipient(self.extra), recipient(bad)])
            if bad in unified:
                assert_raises_rpc_error(-5, None, payer.sendmany, "", {ua: 1}, 1, "", False, [bad])
                assert_raises_rpc_error(-5, None, payer.shieldsendmany, SOURCE, [recipient(ua)], 1, 0, [bad])
        for bad in [None, 1, True, [], {}]:
            assert_raises_rpc_error(-5, None, payer.createunifiedaddress, self.private, bad)
        assert_equal(payer.getrawmempool(), [])

        payer.sendtoaddress(loud, 1)
        self.mine()
        assert_equal(owner.getshieldbalance(self.private), 1)

    def shared_fee(self):
        self.log.info("Only the chosen receivers share the fee, each of them once")
        payer, owner, _ = self.nodes
        ua, loud = self.ua, self.ua.upper()
        for chosen, both in [([loud], False), ([ua, self.private, loud, self.extra], True)]:
            for send in [lambda: payer.sendmany("", {ua: 2, self.extra: 3}, 1, "", False, chosen),
                         lambda: payer.shieldsendmany(SOURCE, [recipient(ua, 2), recipient(self.extra, 3)], 1, 0, chosen)]:
                shield, public = owner.getshieldbalance(self.private), owner.getreceivedbyaddress(self.extra)
                fee = payer.gettransaction(send())["fee"]
                self.mine()
                shield = owner.getshieldbalance(self.private) - shield
                public = owner.getreceivedbyaddress(self.extra) - public
                assert fee < 0
                assert_equal(shield + public, 5 + fee)
                assert shield < 2
                assert_equal(public < 3, both)

    def private_source(self):
        self.log.info("With a private source the payment has no public input and no public output")
        payer, owner, _ = self.nodes
        target = payer.getnewshieldaddress()
        joined = payer.createunifiedaddress(payer.getnewaddress(), target)
        for i, source in enumerate([self.private, "from_shield"]):
            tx = owner.getrawtransaction(owner.shieldsendmany(source, [recipient(joined)]), True)
            assert_equal([tx["vin"], tx["vout"]], [[], []])
            self.mine()
            assert_equal(payer.getshieldbalance(target), i + 1)

    def other_commands(self):
        self.log.info("Commands outside the four payments refuse the text")
        payer, owner, _ = self.nodes
        ua = self.ua
        raw = payer.createrawtransaction([], {self.extra: 1})
        for command, *args in [(payer.createrawtransaction, [], {ua: 1}),
                               (payer.fundrawtransaction, raw, {"changeAddress": ua}),
                               (payer.delegatestake, ua, 10),
                               (payer.delegatestake, owner.getnewstakingaddress(), 10, ua),
                               (owner.importaddress, ua),
                               (owner.signmessage, ua, "text"),
                               (owner.exportsaplingviewingkey, ua),
                               (owner.dumpprivkey, ua)]:
            assert_raises_rpc_error(None, "valid", command, *args)
        assert_equal(payer.getrawmempool(), [])

    def maintenance(self):
        self.log.info("In maintenance a mixed payment stops as a whole, a public one goes on")
        payer, owner, _ = self.nodes
        self.activate_spork(0, SPORK)
        self.wait_for_spork(True, SPORK)
        assert_raises_rpc_error(-8, "SPORK 20", payer.sendmany, "", {self.extra: 1, self.ua: 1})
        assert_equal(payer.getrawmempool(), [])
        before = owner.getreceivedbyaddress(self.extra)
        txid = payer.sendmany("", {self.extra: 1})
        assert_equal(payer.getrawmempool(), [txid])
        self.deactivate_spork(0, SPORK)
        self.wait_for_spork(False, SPORK)
        self.mine()
        assert_equal(owner.getreceivedbyaddress(self.extra), before + 1)

    def chain_change(self):
        self.log.info("A payment survives a change of the chain and a restart, and counts once")
        payer, owner, _ = self.nodes
        before = owner.getshieldbalance(self.private)
        txid = payer.sendtoaddress(self.ua, 3)
        self.mine()
        assert_equal(owner.getshieldbalance(self.private), before + 3)
        old = payer.getbestblockhash()
        for node in self.nodes:
            node.invalidateblock(old)
        assert txid in payer.getrawmempool()
        assert_equal(owner.getshieldbalance(self.private), before)
        self.restart_node(1, self.extra_args[1])
        self.connect_nodes(0, 1)
        self.connect_nodes(1, 2)
        payer.generate(2)
        self.sync_blocks()
        assert payer.getblockhash(payer.getblockcount() - 1) != old
        assert_equal(owner.getshieldbalance(self.private), before + 3)
        assert_equal(owner.viewshieldtransaction(txid)["outputs"][0]["address"], self.private)

    def other_wallets(self):
        self.log.info("Watching is not owning, a locked wallet still owns")
        _, owner, watcher = self.nodes
        watcher.importaddress(self.public)
        watcher.importsaplingviewingkey(owner.exportsaplingviewingkey(self.private), "no")
        assert_equal(watcher.validateaddress(self.ua)["ismine"], False)
        owner.encryptwallet("secret")
        for restart in [False, True]:
            if restart:
                self.restart_node(1, self.extra_args[1])
            info = owner.validateaddress(self.ua)
            assert_equal([info["isvalid"], info["ismine"]], [True, True])
            assert_equal(owner.createunifiedaddress(self.private, self.public), self.ua)
            assert_raises_rpc_error(-13, "walletpassphrase", owner.sendtoaddress, self.ua, 1)


if __name__ == "__main__":
    UnifiedAddressReviewTest().main()
