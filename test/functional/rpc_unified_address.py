#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Join public and private addresses and pay only the private receiver."""

from sapling_wallet import WalletSaplingTest
from test_framework.address import b58decode
from test_framework.bech32 import bech32_decode, convertbits
from test_framework.unified_address import check_vectors, decode, encode
from test_framework.util import assert_equal, assert_raises_rpc_error

MAIN = ("ptu1dt52lt7hquz73d5zvmsdsdaglyddx0mgusax72a3jcg0q0na5hv673apcgxfq5mz4fz4x89y"
        "kelmthhxt0tljj23klmmtzdgkun7f0myu89zmayjl6mf7qg3fc7w83vtet84u2pgq6v")
SOURCE = "from_transparent"
SPORK = "SPORK_20_SAPLING_MAINTENANCE"


def recipient(address, amount=1):
    return {"address": address, "amount": amount}


class UnifiedAddressTest(WalletSaplingTest):
    def set_test_params(self):
        super().set_test_params()
        self.setup_clean_chain = True
        self.num_nodes = 3
        upgrade = ["-nuparams=v5_shield:201"]
        self.extra_args = [self.extra_args[0], upgrade, upgrade + ["-disablewallet"]]

    def mine(self):
        self.sync_mempools()
        self.nodes[0].generate(1)
        self.sync_all()

    def run_test(self):
        check_vectors()
        payer, owner, utility = self.nodes
        payer.generate(202)
        self.sync_all()
        public = owner.getnewaddress()
        private = owner.getnewshieldaddress()
        script = owner.createmultisig(1, [public])["address"]
        shield = bytes(convertbits(bech32_decode(private)[1], 5, 8, False))
        for tag, addr in enumerate([public, script]):
            parts = {tag: b58decode(addr)[1:-4], 2: shield}
            expected = encode("pturegtest", parts)
            for node in self.nodes:
                joined = node.createunifiedaddress(addr, private)
                assert_equal(joined, expected)
                assert_equal(node.createunifiedaddress(private, addr), expected)
                assert_equal(decode(joined), ("pturegtest", parts))
                info = dict(isvalid=True, address=joined, isunified=True, transparentaddress=addr,
                            shieldaddress=private, unknownparts=0)
                if node is not utility:
                    info["ismine"] = node is owner and tag == 0
                assert_equal(node.validateaddress(joined), info)

        ua = utility.createunifiedaddress(address2=private, address1=public)
        other = payer.getnewshieldaddress()
        mixed = payer.createunifiedaddress(public, other)
        for node in [payer, owner]:
            assert_equal(node.validateaddress(mixed)["ismine"], False)
        assert MAIN in utility.help("createunifiedaddress")
        for command in ["createunifiedaddress", "validateaddress", "sendtoaddress", "sendmany",
                        "shieldsendmany", "rawshieldsendmany"]:
            assert "never the public part" in payer.help(command)

        for args in [(public, script), (private, other), (ua, private), ("", private),
                     ("DMJRSsuU9zfyrvxVaAEFQqK4MxZg6vgeS6", private),
                     (public, owner.exportsaplingviewingkey(private)), (public,), (public, private, script)]:
            assert_raises_rpc_error(-5, None, utility.createunifiedaddress, *args)
        for special in [owner.getnewstakingaddress(), owner.getnewexchangeaddress()]:
            assert_raises_rpc_error(-5, "Staking and exchange", utility.createunifiedaddress, private, special)

        labels = owner.listlabels()
        assert_raises_rpc_error(-5, "Invalid address", owner.setlabel, ua, "joined")
        assert_equal(owner.listlabels(), labels)
        assert_raises_rpc_error(-5, "Invalid address", owner.getaddressinfo, ua)
        assert_raises_rpc_error(-5, "Invalid PIVX address", owner.getreceivedbyaddress, ua)
        assert_raises_rpc_error(-8, "Invalid shield address", owner.getshieldbalance, ua)
        assert_raises_rpc_error(-5, "Invalid from address", owner.shieldsendmany, ua, [recipient(other)])

        self.log.info("Pay all four ways and check both transaction histories")
        extra = owner.getnewaddress()
        txids = [payer.sendtoaddress(ua, 1), payer.sendmany("", {ua: 2, extra: 5}),
                 payer.shieldsendmany(SOURCE, [dict(recipient(ua, 3), memo="invoice")])]
        raw = payer.rawshieldsendmany(SOURCE, [recipient(ua, 4)])
        txids.append(payer.sendrawtransaction(raw))
        self.mine()
        assert_equal(owner.getshieldbalance(private), 10)
        assert_equal(owner.getreceivedbyaddress(public), 0)
        assert_equal(owner.getreceivedbyaddress(extra), 5)
        for node in [payer, owner]:
            assert ua not in str(node.listtransactions("*", 100))
            for txid in txids:
                assert ua not in str(node.gettransaction(txid))
                view = node.viewshieldtransaction(txid)
                assert ua not in str(view)
                assert_equal(view["outputs"][0]["address"], private)
                if txid == txids[2]:
                    assert_equal(view["outputs"][0]["memoStr"], "invoice")

        self.log.info("Subtract the fee from the selected private receiver")
        for send in [lambda: payer.sendtoaddress(ua, 1, "", "", True),
                     lambda: payer.sendmany("", {ua: 1}, 1, "", False, [ua]),
                     lambda: payer.shieldsendmany(SOURCE, [recipient(ua)], 1, 0, [ua])]:
            before = owner.getshieldbalance(private)
            txid = send()
            self.mine()
            fee = payer.gettransaction(txid)["fee"]
            assert fee < 0
            assert_equal(owner.getshieldbalance(private), before + 1 + fee)

        before = payer.getbalance()
        assert_equal(payer.getrawmempool(), [])
        for alias in [private, payer.createunifiedaddress(extra, private)]:
            reason = "Invalid parameter, duplicated address"
            assert_raises_rpc_error(-8, reason, payer.sendmany, "", {ua: 1, alias: 2})
            assert_raises_rpc_error(-8, reason, payer.shieldsendmany, SOURCE, [recipient(ua), recipient(alias)])

        self.log.info("Reject malformed and unpayable addresses without sending")
        transparent = b58decode(public)[1:-4]
        unknown = bytes(43)
        no_shield = encode("pturegtest", {0: transparent, 3: unknown})
        reason = "No private part that this program can pay"
        assert_equal(owner.validateaddress(no_shield),
                     dict(isvalid=False, isunified=True, address=no_shield, transparentaddress=public,
                          unknownparts=1, ismine=False, error=reason))
        self.refuse(no_shield, -5, reason)
        for bad, error in [(ua[:-1] + ("q" if ua[-1] != "q" else "p"), "Wrong letter or checksum"),
                           (encode("psuregtest", {0: transparent, 2: shield}), "Wrong parts"),
                           (encode("psuregtest", {2: shield, 0xe0: b"x"}), "needs a newer version")]:
            info = utility.validateaddress(bad)
            assert_equal(info["isvalid"], False)
            assert info["isunified"] and error in info["error"]
            self.refuse(bad, -5, info["error"])
        assert_equal(payer.validateaddress(MAIN), {"isvalid": False})
        self.refuse(MAIN, -5, "Invalid PIVX address", foreign=True)
        assert_equal(payer.getbalance(), before)
        assert_equal(payer.getrawmempool(), [])

        self.activate_spork(0, SPORK)
        self.wait_for_spork(True, SPORK)
        self.refuse(ua, -8, "SHIELD in maintenance (SPORK 20)")
        assert_equal(payer.getbalance(), before)
        assert_equal(payer.getrawmempool(), [])
        self.deactivate_spork(0, SPORK)
        self.wait_for_spork(False, SPORK)
        before = owner.getshieldbalance(private)
        payer.sendtoaddress(ua, 1)
        self.mine()
        assert_equal(owner.getshieldbalance(private), before + 1)

        future = encode("psuregtest", {2: shield, 3: unknown})
        assert_equal(owner.validateaddress(future),
                     dict(isvalid=True, isunified=True, address=future, shieldaddress=private,
                          unknownparts=1, ismine=False))
        payer.sendtoaddress(future, 1)
        self.mine()
        assert_equal(owner.getshieldbalance(private), before + 2)
        assert_equal(owner.getreceivedbyaddress(public), 0)

    def refuse(self, address, code, reason, foreign=False):
        payer = self.nodes[0]
        assert_raises_rpc_error(code, reason, payer.sendtoaddress, address, 1)
        assert_raises_rpc_error(code, reason, payer.sendmany, "", {address: 1})
        if foreign:
            code, reason = -8, "unknown address format"
        for send in [payer.shieldsendmany, payer.rawshieldsendmany]:
            assert_raises_rpc_error(code, reason, send, SOURCE, [recipient(address)])


if __name__ == "__main__":
    UnifiedAddressTest().main()
