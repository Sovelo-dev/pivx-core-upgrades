#!/usr/bin/env python3
# Copyright (c) 2027 The PIVX Core developers
# Distributed under the MIT software license, see the accompanying file COPYING.
"""Check the SHA-256 implementation reported at startup."""

import configparser
from pathlib import Path
import platform
import subprocess

from test_framework.test_framework import PivxTestFramework
from test_framework.util import assert_equal


def has_arm_sha256():
    if platform.system() == "Darwin":
        result = subprocess.run(["sysctl", "-n", "hw.optional.arm.FEAT_SHA256"],
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        return result.returncode == 0 and result.stdout.strip() == b"1"
    if platform.system() == "Linux" and platform.machine() == "aarch64":
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            key, _, values = line.partition(":")
            if key.strip() == "Features" and "sha2" in values.split():
                return True
    return False


class SHA256Test(PivxTestFramework):
    def set_test_params(self):
        self.setup_clean_chain = True
        self.num_nodes = 1

    def run_test(self):
        config = configparser.ConfigParser()
        config.read(self.options.configfile or Path(__file__).resolve().parents[1] / "config.ini")
        env = config["environment"]
        header = Path(env["BUILDDIR"]) / "src/config/pivx-config.h"
        expected = "standard"
        if not env["EXEEXT"] and "#define USE_ASM 1" in header.read_text().splitlines() and has_arm_sha256():
            expected = "arm_shani(1way)"

        log = Path(self.nodes[0].datadir) / "regtest/debug.log"
        lines = [line for line in log.read_text(encoding="utf-8").splitlines() if "SHA256 implementation" in line]
        assert_equal(len(lines), 1)
        assert_equal(lines[0].endswith("Using the '%s' SHA256 implementation" % expected), True)
        self.log.info("SHA256 implementation %s", expected)


if __name__ == "__main__":
    SHA256Test().main()
