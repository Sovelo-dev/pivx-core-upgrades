#!/usr/bin/env python3
# Distributed under the MIT software license, see the accompanying file COPYING.
"""A masternode that moves from IPv4 to IPv6 must not change whom others judge.

The first quorum has two IPv4 members and one IPv6 member that nobody can call.
Then one of the IPv4 members moves to an IPv6 address. The member that stays on
IPv4 reached it only at its old address. It never reached any IPv6 address, so
it still must not judge the IPv6 members.
"""

from test_framework.test_framework import ExpectedDKGMessages
from test_framework.util import assert_equal, p2p_port
from tiertwo_dkg_mixed import MixedDkgTest


class MixedDkgMoveTest(MixedDkgTest):
    def set_test_params(self):
        super().set_test_params()
        # The second masternode really listens on both loopback addresses.
        self.extra_args[3] = self.extra_args[3] + ["-bind=[::1]"]

    def check_mixed_quorums(self, third, service):
        miner = self.nodes[self.minerPos]
        stays, moves, _ = self.mns

        def change_service(mn, address):
            miner.protx_update_service(mn.proTx, address, "", mn.operator_sk)
            miner.generate(1)
            self.sync_blocks()
            self.nodes[mn.idx].syncwithvalidationinterfacequeue()

        def penalties():
            return [miner.listmasternodes(m.proTx)[0]["dmnstate"]["PoSePenalty"] for m in self.mns]

        change_service(third, service)
        for mn in self.mns:
            self.nodes[mn.idx].initmasternode(mn.operator_sk)
            assert_equal(self.nodes[mn.idx].getmasternodestatus()["status"], "Ready")

        qfc, _ = self.mine_quorum()
        self.check_final_commitment(qfc, valid=[1, 1, 1], signers=[1, 1, 1])
        assert_equal(penalties(), [0, 0, 0])

        new_service = "[::1]:%d" % p2p_port(moves.idx)
        change_service(moves, new_service)
        status = self.nodes[moves.idx].getmasternodestatus()
        assert_equal(status["status"], "Ready")
        assert_equal(status["netaddr"], new_service)

        # Go to the first block of the next quorum to know the order of its members.
        miner.generate(20 - miner.getblockcount() % 20)
        self.sync_blocks()
        members = self.get_quorum_members(miner.getbestblockhash())
        # The moved member cannot call the third one. The other two keep their
        # own judgement, and the group forms.
        messages = [ExpectedDKGMessages(s_complaint=m == moves, r_complaint=1) for m in members]
        skipped = [third.proTx + " skipping connection checks for unreachable kind IPv6"]
        with self.nodes[stays.idx].assert_debug_log(skipped):
            qfc, _ = self.mine_quorum(expected_messages=messages)
        self.check_final_commitment(qfc, valid=[1, 1, 1], signers=[int(m != moves) for m in members])
        assert_equal(penalties(), [0, 0, 0])


if __name__ == '__main__':
    MixedDkgMoveTest().main()
