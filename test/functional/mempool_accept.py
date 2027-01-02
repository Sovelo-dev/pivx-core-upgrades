#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check individual raw transactions without changing the mempool on RegTest."""

import json
from contextlib import contextmanager
from decimal import Decimal

from rpc_whitelist import auth, denied
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, create_new_dmn


FEE = Decimal("0.001")
SHIELD_FEE = Decimal("0.05")


def change_byte(raw, index):
    data = bytearray.fromhex(raw)
    data[index] ^= 1
    return data.hex()


class MempoolAcceptTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 2
        self.setup_clean_chain = True
        upgrades = ["-nuparams=v5_shield:1", "-nuparams=v6_evo:130"]
        self.extra_args = [upgrades, upgrades + [
            "-disablewallet", "-minrelaytxfee=0.00001", auth("app", "first"),
            "-rpcwhitelist=app:testmempoolaccept", "-rpcwhitelistdefault=0"]]

    @contextmanager
    def unchanged(self, node):
        def snapshot():
            wallet = self.miner.getwalletinfo()
            return (node.getrawmempool(), node.getmempoolinfo(), node.getbestblockhash(),
                    wallet["txcount"], wallet["balance"])

        before = snapshot()
        yield
        assert_equal(snapshot(), before)

    def ask(self, raw, *options, index=1):
        node = self.nodes[index]
        with self.unchanged(node):
            result = node.testmempoolaccept([raw], *options)
        assert_equal(len(result), 1)
        entry = result[0]
        assert_equal(entry["txid"], node.decoderawtransaction(raw)["txid"])
        assert isinstance(entry["allowed"], bool)
        return entry

    def accept(self, raw, fee, *options, index=1):
        entry = self.ask(raw, *options, index=index)
        assert_equal(entry, {"txid": entry["txid"], "allowed": True,
                             "size": len(raw) // 2, "fee": fee})
        return entry

    def reject(self, raw, reason, *options, index=1):
        entry = self.ask(raw, *options, index=index)
        assert_equal(entry["allowed"], False)
        assert set(entry) <= {"txid", "allowed", "reject-reason", "reject-details"}
        if "reject-details" in entry:
            assert entry["reject-details"]
        if reason == "mandatory-script-verify-flag-failed":
            assert entry["reject-reason"].startswith(reason), entry
        else:
            assert_equal(entry["reject-reason"], reason)
        return entry

    def send(self, raw):
        assert_equal(self.miner.sendrawtransaction(raw), self.checker.sendrawtransaction(raw))

    def confirm(self):
        block = self.miner.generate(1)[0]
        assert_equal(self.checker.submitblock(self.miner.getblock(block, False)), None)
        for node in self.nodes:
            assert_equal(node.getbestblockhash(), block)
            assert_equal(node.getrawmempool(), [])

    def payment(self, coin, fee=FEE, locktime=0, prevtxs=None):
        inputs = [{"txid": coin["txid"], "vout": coin["vout"]}]
        outputs = {self.miner.getnewaddress(): coin["amount"] - fee}
        raw = self.miner.createrawtransaction(inputs, outputs, locktime)
        signed = self.miner.signrawtransaction(raw, prevtxs)
        assert signed["complete"], signed
        return signed["hex"]

    def arguments(self, raw):
        node = self.checker

        def invalid(code, message, *args):
            with self.unchanged(node):
                assert_raises_rpc_error(code, message, node.testmempoolaccept, *args)

        invalid(-1, "testmempoolaccept")
        invalid(-1, "testmempoolaccept", [raw], False, False)
        for value in (raw, 1, {}):
            invalid(-3, "Expected type", value)
        for value in ("true", 1):
            invalid(-3, "Expected type", [raw], value)
        for value in (None, [], [raw, raw]):
            invalid(-8, "The list must hold exactly one raw payment", value)
        for value in (1, None, [raw]):
            invalid(-3, "Expected type", [value])
        for value in (raw[:-1], "zz", raw[:80]):
            invalid(-22, "TX decode failed", [value])

    def public(self):
        coin = self.miner.listunspent()[0]
        raw = self.payment(coin)
        self.arguments(raw)
        result = self.accept(raw, FEE)
        assert_equal(self.accept(raw, FEE, None), result)
        cli = self.checker.cli("-rpcuser=app", "-rpcpassword=first")
        with self.unchanged(self.checker):
            assert_equal(cli.testmempoolaccept(json.dumps([raw]), "false"), [result])
        with self.unchanged(self.checker):
            assert_raises_rpc_error(-38, denied("sendrawtransaction"), cli.sendrawtransaction, raw)

        decoded = self.miner.decoderawtransaction(raw)
        output = decoded["vout"][0]
        prev = {"txid": result["txid"], "vout": 0, "amount": output["value"],
                "scriptPubKey": output["scriptPubKey"]["hex"]}
        child = self.payment(prev, prevtxs=[prev])
        conflict = self.payment(coin)
        self.reject(child, "missing-inputs")
        self.send(raw)
        waiting = self.checker.getrawmempool(True)[result["txid"]]
        for field in ("size", "fee"):
            assert_equal(waiting[field], result[field])
        self.reject(raw, "txn-already-in-mempool")
        self.reject(conflict, "txn-mempool-conflict")
        self.accept(child, FEE)
        self.confirm()
        self.reject(raw, "txn-already-known")
        self.send(child)
        self.confirm()
        self.reject(raw, "missing-inputs")

    def policy(self):
        coin = self.miner.listunspent()[0]
        low = self.reject(self.payment(coin, 0), "insufficient fee")
        assert low["reject-details"].startswith("0 < "), low
        high = self.payment(coin, 1)
        self.reject(high, "absurdly-high-fee")
        self.reject(high, "absurdly-high-fee", None)
        self.accept(high, 1, True)
        signed = self.payment(coin)
        script = self.miner.decoderawtransaction(signed)["vin"][0]["scriptSig"]["hex"]
        offset = bytes.fromhex(signed).index(bytes.fromhex(script))
        self.reject(change_byte(signed, offset + 20), "mandatory-script-verify-flag-failed")
        self.reject(self.payment(coin, locktime=100000), "non-final")
        tip = self.miner.getbestblockhash()
        txid = self.miner.getblock(tip)["tx"][0]
        reward = self.miner.getrawtransaction(txid, True, tip)
        self.reject(reward["hex"], "coinbase")
        immature = {"txid": txid, "vout": 0, "amount": reward["vout"][0]["value"]}
        self.reject(self.payment(immature), "bad-txns-premature-spend-of-coinbase-coinstake")

    def private(self):
        source = self.miner.getnewshieldaddress()
        outputs = [{"address": source, "amount": 10}]
        raw = self.miner.rawshieldsendmany("from_transparent", outputs, 1, SHIELD_FEE)
        self.accept(raw, SHIELD_FEE)
        self.reject(change_byte(raw, -1), "bad-txns-sapling-binding-signature-invalid")
        fee = Decimal("0.5")
        high = self.miner.rawshieldsendmany("from_transparent", outputs, 1, fee)
        self.accept(high, fee, index=0)
        self.reject(high, "absurdly-high-fee")
        self.accept(high, fee, True)
        self.send(raw)
        self.confirm()

        destination = self.miner.getnewshieldaddress()
        spends = [self.miner.rawshieldsendmany(source, [{"address": destination, "amount": amount}],
                                               1, SHIELD_FEE) for amount in (8, 9)]
        for spend in spends:
            self.accept(spend, SHIELD_FEE)
        self.send(spends[0])
        self.reject(spends[1], "bad-txns-nullifier-double-spent")
        self.confirm()
        assert_equal(self.ask(spends[0])["allowed"], False)
        self.reject(spends[1], "bad-txns-shielded-requirements-not-met")

    def registration(self):
        collateral = self.miner.getnewaddress()
        dmn = create_new_dmn(2, self.miner, self.miner.getnewaddress(), None)
        self.protx_register_fund(self.miner, self.miner, dmn, collateral)
        # The helper mines the funding transaction before submitting the registration.
        block = self.miner.getbestblockhash()
        assert_equal(self.checker.submitblock(self.miner.getblock(block, False)), None)
        raw = self.miner.getrawtransaction(dmn.proTx)
        self.accept(raw, self.miner.getrawmempool(True)[dmn.proTx]["fee"])
        self.reject(raw, "txn-already-in-mempool", index=0)
        self.reject(change_byte(raw, -2), "bad-protx-inputs-hash")
        self.checker.sendrawtransaction(raw)
        self.confirm()

    def run_test(self):
        self.miner, self.checker = self.nodes
        self.miner.generate(131)
        self.sync_blocks()
        self.disconnect_nodes(0, 1)
        self.public()
        self.policy()
        self.private()
        self.registration()
        assert self.miner.getblockcount() < 250


if __name__ == "__main__":
    MempoolAcceptTest().main()
