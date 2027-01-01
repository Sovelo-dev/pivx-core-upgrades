#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.

from decimal import Decimal

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal, assert_raises_rpc_error, set_node_times


class SupplyChangeTest(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 2
        self.extra_args = [['-nuparams=v5_shield:1', '-nuparams=PIVX_v5.5:250']
                           for _ in range(self.num_nodes)]
        self.extra_args[1].extend(['-disablewallet', '-txindex=0'])

    def run_test(self):
        node = self.nodes[0]
        node.generate(248)
        self.sync_blocks()
        before = [n.getsupplyinfo(True) for n in self.nodes]

        # A miner collects this fee. It must not count as a burn.
        node.sendtoaddress(node.getnewaddress(), 2)
        node.generate(2)
        assert_equal(node.getsupplychange(2)['fees'], 0)
        clock = node.getblock(node.getbestblockhash())['time'] + 60
        set_node_times(self.nodes, clock)
        target = node.getnewshieldaddress()
        fees = Decimal(0)
        for src, dest, amount, fee in [
                ('from_transparent', target, 30, '0.05'),
                (target, node.getnewshieldaddress(), 5, '0.06'),
                (target, node.getnewaddress(), 2, '0.07')]:
            txid = node.shieldsendmany(src, [{'address': dest, 'amount': amount}], 1, Decimal(fee))
            fees += Decimal(fee)
            clock = self.generate_pos(0, clock)
            assert txid in node.getblock(node.getbestblockhash())['tx']

        proposal = node.preparebudget('supply', 'https://example.org', 1,
                                      node.getnextsuperblock(), node.getnewaddress(), 100)
        fees -= node.gettransaction(proposal)['fee']
        clock = self.generate_pos(0, clock)
        self.sync_blocks()
        tip = node.getbestblockhash()
        assert proposal in node.getblock(tip)['tx']
        whole = node.getsupplychange(6)
        assert_equal(whole['blocks'], 6)
        assert_equal(whole['start_height'], 249)
        assert_equal(whole['end_height'], 254)
        assert_equal(whole['end_hash'], tip)
        assert_equal(whole['start_time'], node.getblock(node.getblockhash(249))['time'])
        assert_equal(whole['end_time'], node.getblock(tip)['time'])
        assert_equal(whole['created'], 540)
        assert_equal(whole['fees'], fees)
        assert_equal(whole['dataoutputs'], 50)
        assert_equal(whole['burned'], 50 + fees)
        assert_equal(whole['pool_in'], 30)
        assert_equal(whole['pool_out'], Decimal('2.13'))

        for n, initial in zip(self.nodes, before):
            final = n.getsupplyinfo(True)
            assert_equal(n.getsupplychange(6), whole)
            for name in ('total', 'shield', 'transparent'):
                field = name + 'supply'
                assert_equal(whole[name + 'change'], final[field] - initial[field])
            left = n.getsupplychange(3, 251)
            right = n.getsupplychange(3)
            for field in ('blocks', 'created', 'stakers', 'masternodes', 'treasury', 'burned',
                          'fees', 'dataoutputs', 'pool_in', 'pool_out', 'totalchange',
                          'shieldchange', 'transparentchange'):
                assert_equal(left[field] + right[field], whole[field])

        assert_equal(node.getsupplychange(), node.getsupplychange(None), node.getsupplychange(254))
        assert_equal(node.getsupplychange(None, 2), node.getsupplychange(2, 2))
        for count in (0, -1, 43201, 1.5, '2', True, []):
            assert_raises_rpc_error(-8, 'blocks', node.getsupplychange, count)
        for end in (255, -1, '2', 1.5, True, []):
            assert_raises_rpc_error(-8, 'end_height', node.getsupplychange, 1, end)
        assert_raises_rpc_error(-8, 'height is 1', node.getsupplychange, 255)
        assert_raises_rpc_error(-1, 'getsupplychange', node.getsupplychange, 1, 2, 3)

        previous = node.getsupplychange(5, 253)
        node.invalidateblock(tip)
        assert_equal(node.getsupplychange(5), previous)
        node.reconsiderblock(tip)
        assert_equal(node.getsupplychange(6), whole)
        self.restart_node(0, self.extra_args[0] + ['-mocktime=%d' % clock])
        assert_equal(node.getsupplychange(6), whole)


if __name__ == '__main__':
    SupplyChangeTest().main()
