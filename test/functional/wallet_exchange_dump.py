#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Recover ordinary and exchange address book entries from a funded wallet dump."""

from pathlib import Path

from test_framework.address import b58decode, keyhash_to_p2pkh
from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal


def ordinary_address(exchange):
    # Regtest exchange addresses have a three-byte prefix and four checksum bytes.
    return keyhash_to_p2pkh(b58decode(exchange, 27)[3:-4])


class ExchangeDumpTest(PivxTestFramework):
    def set_test_params(self):
        self.num_nodes = 1
        self.setup_clean_chain = True
        self.extra_args = [["-wallet=source", "-wallet=restored", "-keypool=4", "-staking=0"]]

    def run_test(self):
        node = self.nodes[0]
        source = node.get_wallet_rpc("source")
        restored = node.get_wallet_rpc("restored")
        for wallet in (source, restored):
            assert_equal("hdseedid" in wallet.getwalletinfo(), not self.options.legacywallet)

        # This dump has only the original key markers.
        plain_only = source.getnewaddress("ordinary only")
        old_format = Path(self.options.tmpdir) / "ordinary.dump"
        source.dumpwallet(str(old_format))
        restored.importwallet(str(old_format))
        old_format.unlink()
        assert_equal(restored.getaddressesbylabel("ordinary only"), {plain_only: {"purpose": "receive"}})

        label = "desk #1: 50% \u20ac"
        exchange = source.getnewexchangeaddress(label)
        plain = ordinary_address(exchange)
        source.importprivkey(source.dumpprivkey(plain), "ordinary alias", False)
        empty = source.getnewexchangeaddress("")
        known = source.getnewexchangeaddress("new exchange entry")
        known_plain = ordinary_address(known)
        source.importprivkey(source.dumpprivkey(known_plain), "source ordinary label", False)
        restored.importprivkey(source.dumpprivkey(known_plain), "local ordinary label", False)

        source.generate(110)
        source.sendmany("", {plain: 2, exchange: 1})
        source.generate(1)
        dump = Path(self.options.tmpdir) / "exchange.dump"
        source.dumpwallet(str(dump))
        restored.importwallet(str(dump))

        def check_receipts(wallet):
            for address, amount in ((plain, 2), (exchange, 1)):
                assert_equal(wallet.getaddressinfo(address)["ismine"], True)
                assert_equal(wallet.getreceivedbyaddress(address), amount)
            assert_equal(wallet.getaddressesbylabel("ordinary alias"), {plain: {"purpose": "receive"}})

        check_receipts(restored)
        assert_equal(restored.getaddressesbylabel(label), {exchange: {"purpose": "exchange_address"}})
        assert_equal(restored.getaddressesbylabel("new exchange entry"), {known: {"purpose": "exchange_address"}})
        assert_equal(restored.getaddressesbylabel("local ordinary label"), {known_plain: {"purpose": "receive"}})
        assert_equal(restored.getaddressesbylabel("")[empty], {"purpose": "exchange_address"})
        assert_equal(restored.getaddressinfo(ordinary_address(empty))["labels"], [])

        restored.setlabel(exchange, "local exchange label")
        restored.importwallet(str(dump))
        dump.unlink()
        self.restart_node(0)
        restored = node.get_wallet_rpc("restored")
        check_receipts(restored)
        assert_equal(restored.getaddressesbylabel("local exchange label"), {exchange: {"purpose": "exchange_address"}})
        assert_equal(restored.getaddressesbylabel("")[empty], {"purpose": "exchange_address"})


if __name__ == "__main__":
    ExchangeDumpTest().main()
