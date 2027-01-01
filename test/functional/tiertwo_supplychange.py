#!/usr/bin/env python3
# Copyright (c) 2026 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.

from tiertwo_governance_reorg import GovernanceReorgTest
from test_framework.util import assert_equal, assert_raises_rpc_error


class GovernanceSupplyChangeTest(GovernanceReorgTest):
    def set_test_params(self):
        super().set_test_params()
        for args in self.extra_args:
            args.append('-nuparams=v5_shield:251')

    def create_and_check_superblock(self, node, next_superblock, payee):
        assert_equal(next_superblock, 288)
        assert_equal(node.getsupplychange(1, 251)['start_height'], 251)
        assert_equal(node.getsupplychange()['start_height'], 251)
        for count, end in ((2, 251), (1, 250)):
            assert_raises_rpc_error(-8, 'height is 251', node.getsupplychange, count, end)

        regular = node.getsupplychange(1, 287)
        assert_equal(regular['masternodes'], 3)
        assert_equal(regular['stakers'], 247)
        assert_equal(regular['treasury'], 0)
        before = node.getsupplyinfo(True)
        super().create_and_check_superblock(node, next_superblock, payee)
        after = node.getsupplyinfo(True)
        reward = node.getsupplychange(1, 288)
        assert_equal(reward['treasury'], 300)
        assert_equal(reward['stakers'], 250)
        assert_equal(reward['masternodes'], 0)
        assert_equal(reward['totalchange'], after['totalsupply'] - before['totalsupply'], 550)


if __name__ == '__main__':
    GovernanceSupplyChangeTest().main()
