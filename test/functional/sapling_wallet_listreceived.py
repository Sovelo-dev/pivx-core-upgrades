#!/usr/bin/env python3
# Copyright (c) 2018 The Zcash developers
# Copyright (c) 2020-2021 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or https://www.opensource.org/licenses/mit-license.php .

from decimal import Decimal
from pathlib import Path

from test_framework.test_framework import PivxTestFramework
from test_framework.util import (
    assert_equal,
    assert_false,
    assert_raises,
    assert_raises_rpc_error,
    assert_true,
)

my_memo_str = "What, so everyone’s supposed to sleep every single night now?\n"\
              "You realize that nighttime makes up half of all time?"
my_memo_hex = my_memo_str.encode('utf-8').hex()

non_ascii_memo_str = "零知识证明"
non_ascii_memo_hex = non_ascii_memo_str.encode('utf-8').hex()

too_big_memo_str = "This is not an email......." * 19
no_memo = "f6"


class ListReceivedTest (PivxTestFramework):

    def set_test_params(self):
        self.num_nodes = 4
        saplingUpgrade = ['-nuparams=v5_shield:201']
        self.extra_args = [saplingUpgrade, saplingUpgrade, saplingUpgrade, saplingUpgrade]

    def generate_and_sync(self, new_height):
        current_height = self.nodes[0].getblockcount()
        assert new_height > current_height
        self.nodes[0].generate(new_height - current_height)
        self.sync_all()
        assert_equal(new_height, self.nodes[0].getblockcount())

    def run_test(self):
        height = 214
        self.generate_and_sync(height+1)
        taddr = self.nodes[1].getnewaddress()
        shield_addr1 = self.nodes[1].getnewshieldaddress()
        shield_addrExt = self.nodes[3].getnewshieldaddress()

        self.nodes[0].sendtoaddress(taddr, 6.0) # node_1 in taddr with 6 PIV.
        self.generate_and_sync(height+2)

        # Try to send with an oversized memo
        assert_raises_rpc_error(-4, "Memo size of 513 is too big, maximum allowed is 512",
                                self.nodes[1].shieldsendmany, taddr,
                                [{'address': shield_addr1, 'amount': 2, 'memo': too_big_memo_str}])
        # Fixed fee
        fee = 0.05

        # Send 1 PIV to shield addr1
        txid = self.nodes[1].shieldsendmany(taddr, [ # node_1 with 6 PIV sending them all (fee is 0.1 PIV)
            {'address': shield_addr1, 'amount': 2, 'memo': my_memo_str},
            {'address': shield_addrExt, 'amount': 3},
        ], 1, fee)
        self.sync_all()

        # Decrypted transaction details should be correct
        pt = self.nodes[1].viewshieldtransaction(txid)
        assert_equal(pt['txid'], txid)
        assert_equal(len(pt['spends']), 0)
        assert_equal(len(pt['outputs']), 2)

        found = [False, False]
        for out in pt['outputs']:
            assert_equal(pt['outputs'].index(out), out['output'])
            if out['address'] == shield_addr1:
                assert_equal(out['outgoing'], False)
                assert_equal(out['memo'], my_memo_hex)
                assert_equal(out['memoStr'], my_memo_str)
                assert_equal(out['value'], Decimal('2'))
                assert_equal(out['valueSat'], 200000000)
                found[0] = True
            else:
                assert_equal(out['address'], shield_addrExt)
                assert_equal(out['outgoing'], True)
                assert_equal(out['memo'], no_memo)
                assert_equal(out['value'], Decimal('3'))
                assert_equal(out['valueSat'], 300000000)
                found[1] = True
        assert_equal(found, [True] * 2)

        r = self.nodes[1].listreceivedbyshieldaddress(shield_addr1)
        assert_true(0 == len(r), "Should have received no confirmed note")
        c = self.nodes[1].getsaplingnotescount()
        assert_true(0 == c, "Count of confirmed notes should be 0")

        # No confirmation required, one note should be present
        r = self.nodes[1].listreceivedbyshieldaddress(shield_addr1, 0)
        assert_true(1 == len(r), "Should have received one (unconfirmed) note")
        assert_equal(txid, r[0]['txid'])
        assert_equal(2, r[0]['amount'])
        assert_false(r[0]['change'], "Note should not be change")
        assert_equal(my_memo_hex, r[0]['memo'])
        assert_equal(0, r[0]['confirmations'])
        assert_equal(0, r[0]['blockindex'])
        assert_equal(0, r[0]['blockheight'])

        c = self.nodes[1].getsaplingnotescount(0)
        assert_true(1 == c, "Count of unconfirmed notes should be 1")

        # Confirm transaction (2 PIV from taddr to shield_addr1)
        self.generate_and_sync(height+3)

        # adjust confirmations
        r[0]['confirmations'] = 1
        # adjust blockindex
        r[0]['blockindex'] = 1
        # adjust height
        r[0]['blockheight'] = height + 3

        # Require one confirmation, note should be present
        r2 = self.nodes[1].listreceivedbyshieldaddress(shield_addr1)
        # As time will be different (tx was included in a block), need to remove it from the dict
        assert_true(r[0]['blocktime'] != r2[0]['blocktime'])
        del r[0]['blocktime']
        del r2[0]['blocktime']
        # Now can check that the information is the same
        assert_equal(r, r2)

        # Get the note nullifier
        lsu = self.nodes[1].listshieldunspent()
        assert_equal(len(lsu), 1)
        nullifier = lsu[0]["nullifier"]

        # Generate some change by sending part of shield_addr1 to shield_addr2
        txidPrev = txid
        shield_addr2 = self.nodes[1].getnewshieldaddress()
        txid = self.nodes[1].shieldsendmany(shield_addr1, # shield_addr1 has 2 PIV, send 0.6 PIV + 0.05 PIV fee
                                               [{'address': shield_addr2, 'amount': 0.6, "memo": non_ascii_memo_str}],
                                               1, fee) # change 1.35
        self.sync_all()
        self.generate_and_sync(height+4)

        # Verify the spent nullifier
        tx_json = self.nodes[1].getrawtransaction(txid, True)
        assert_equal(nullifier, tx_json["vShieldSpend"][0]["nullifier"])

        # Decrypted transaction details should be correct
        pt = self.nodes[1].viewshieldtransaction(txid)
        assert_equal(pt['txid'], txid)
        assert_equal(len(pt['spends']), 1)
        assert_equal(len(pt['outputs']), 2)

        assert_equal(pt['spends'][0]['txidPrev'], txidPrev)
        assert_equal(pt['spends'][0]['spend'], 0)
        assert_equal(pt['spends'][0]['outputPrev'], 0)
        assert_equal(pt['spends'][0]['address'], shield_addr1)
        assert_equal(pt['spends'][0]['value'], Decimal('2.0'))
        assert_equal(pt['spends'][0]['valueSat'], 200000000)

        found = [False, False]
        for out in pt['outputs']:
            assert_equal(pt['outputs'].index(out), out['output'])
            if out['address'] == shield_addr2:
                assert_equal(out['outgoing'], False)
                assert_equal(out['memo'], non_ascii_memo_hex)
                assert_equal(out['memoStr'], non_ascii_memo_str)
                assert_equal(out['value'], Decimal('0.6'))
                assert_equal(out['valueSat'], 60000000)
                found[0] = True
            else:
                assert_equal(out['address'], shield_addr1)
                assert_equal(out['outgoing'], False)
                assert_equal(out['memo'], no_memo)
                assert_equal(out['value'], Decimal('1.35'))
                assert_equal(out['valueSat'], 135000000)
                found[1] = True
        assert_equal(found, [True] * 2)

        # shield_addr1 should have a note with change
        r = self.nodes[1].listreceivedbyshieldaddress(shield_addr1, 0)
        r = sorted(r, key = lambda received: received['amount'])
        assert_true(2 == len(r), "shield_addr1 Should have received 2 notes")

        assert_equal(txid, r[0]['txid'])
        assert_equal(Decimal('1.35'), r[0]['amount'])
        assert_true(r[0]['change'], "Note valued at (1.4-fee) should be change")
        assert_equal(no_memo, r[0]['memo'])

        # The old note still exists (it's immutable), even though it is spent
        assert_equal(Decimal('2.0'), r[1]['amount'])
        assert_false(r[1]['change'], "Note valued at 2.0 should not be change")
        assert_equal(my_memo_hex, r[1]['memo'])

        # shield_addr2 should not have change
        r = self.nodes[1].listreceivedbyshieldaddress(shield_addr2, 0)
        r = sorted(r, key = lambda received: received['amount'])
        assert_true(1 == len(r), "shield_addr2 Should have received 1 notes")
        assert_equal(txid, r[0]['txid'])
        assert_equal(Decimal('0.6'), r[0]['amount'])
        assert_false(r[0]['change'], "Note valued at 0.6 should not be change")
        assert_equal(non_ascii_memo_hex, r[0]['memo'])

        c = self.nodes[1].getsaplingnotescount(0)
        assert_true(3 == c, "Count of unconfirmed notes should be 3(2 in shield_addr1 + 1 in shield_addr2)")

        self.check_private_receipts()

    def check_private_receipts(self):
        sender, left, right, observer = self.nodes
        addresses = [left.getnewshieldaddress(), right.getnewshieldaddress()]
        sources = [sender.getnewshieldaddress() for _ in range(7)]
        sender.shieldsendmany("from_transparent", [{"address": a, "amount": 5} for a in sources])
        self.generate_and_sync(sender.getblockcount() + 1)

        # One independent note per transaction. Compare only deterministic public data.
        def shape(raw):
            tx = observer.decoderawtransaction(raw)
            assert_equal(tx["vin"], [])
            assert_equal(tx["vout"], [])
            assert_equal(len(tx["vShieldSpend"]), 1)
            assert_true(tx["valueBalanceSat"] > 0)
            return (tx["size"], tx["version"], tx["locktime"], tx["valueBalanceSat"],
                    len(tx["vShieldSpend"]), len(tx["vShieldOutput"]))

        parent = sender.getbestblockhash()
        public = []
        for source, size in zip(sources, (0, 1, 512)):
            dest = {"address": addresses[0], "amount": 2}
            if size:
                dest["memo"] = "x" * size
            raw = sender.rawshieldsendmany(source, [dest])
            public.append(shape(raw))
            ident = sender.sendrawtransaction(raw)
            self.sync_mempools()
            note = next(n for n in left.listreceivedbyshieldaddress(addresses[0], 0) if n["txid"] == ident)
            assert_equal(note["memo"], "78" * size if size else no_memo)
        assert_equal(public[0], public[1], public[2])
        assert_equal(public[0][-1], 2)
        # Spend all five coins, including the explicit fee. Only one output remains.
        smaller = shape(sender.rawshieldsendmany(sources[3], [{"address": addresses[0],
                                                               "amount": Decimal("4.95")}], 1, Decimal("0.05")))
        assert_equal(smaller[-1], 1)
        assert_equal(public[0][0] - smaller[0], 948)
        assert_raises(AssertionError, assert_equal, public[0], smaller)
        assert_equal(sender.getbestblockhash(), parent)

        labels = ["recipient one only", "recipient two only"]
        outputs = [{"address": addr, "amount": 1, "memo": text} for addr, text in zip(addresses, labels)]
        payment = sender.shieldsendmany(sources[4], outputs)
        self.generate_and_sync(sender.getblockcount() + 1)

        def isolated(receipts, index):
            mine, other = labels[index], labels[1 - index]
            text = [v.get("memoStr", "") for v in receipts]
            encoded = [v.get("memo", "").lower() for v in receipts]
            assert_equal(text.count(mine), 1)
            assert_equal(encoded.count(mine.encode().hex()), 1)
            assert_false(any(other in message for message in text))
            assert_false(any(other.encode().hex() in data for data in encoded))
            own = receipts[text.index(mine)]
            assert_equal(own["address"], addresses[index])
            assert_equal(own["memo"], mine.encode().hex())
            assert_equal(own["value"], 1)

        sent = sender.viewshieldtransaction(payment)["outputs"]
        for i, wallet in enumerate((left, right)):
            received = wallet.viewshieldtransaction(payment)["outputs"]
            isolated(received, i)
            other = labels[1 - i]
            assert_raises(AssertionError, isolated, received + [{"memoStr": other}], i)
            assert_raises(AssertionError, isolated, received + [{"memo": other.encode().hex()}], i)
            assert_equal([(v["memoStr"], v["memo"]) for v in sent if v["address"] == addresses[i]],
                         [(labels[i], labels[i].encode().hex())])
        self.log.info("Recipient separation and public memo shapes verified")

        # Read completed logs only, restricted to the interval for this payment.
        for debug in (True, False):
            if not debug:
                for i in (0, 1):
                    self.start_node(i, extra_args=self.extra_args[i] + ["-debug=0"])
                self.connect_nodes(0, 1)
                self.connect_nodes(1, 2)
                self.sync_blocks()
            paths = [Path(n.datadir) / "regtest" / "debug.log" for n in (sender, left)]
            offsets = [p.stat().st_size for p in paths]
            addr = left.getnewshieldaddress()
            memo = "log-probe-%d-f73e" % debug
            amount = "1.82467391"
            txid = sender.shieldsendmany(sources[5 if debug else 6],
                                         [{"address": addr, "memo": memo, "amount": Decimal(amount)}])
            self.generate_and_sync(sender.getblockcount() + 1)
            assert_equal(left.getshieldbalance(addr), Decimal(amount))
            self.stop_node(0)
            self.stop_node(1)
            forbidden = [memo, memo.encode().hex()]
            if not debug:
                forbidden += [addr, amount, amount.replace(".", "")]

            def check_log(text):
                assert_true(txid in text, "Missing transaction marker")
                assert_false(any(v.lower() in text.lower() for v in forbidden), "Payment detail in log")

            for path, start in zip(paths, offsets):
                with path.open("rb") as log:
                    log.seek(start)
                    body = log.read().decode(errors="replace")
                check_log(body)
                for value in forbidden:
                    assert_raises(AssertionError, check_log, body + value)
            self.log.info("Two completed wallet logs checked with debug=%s", debug)


if __name__ == '__main__':
    ListReceivedTest().main()
