# PIVX Core upgrades: daily test builds

**Test builds, not for real wallets.** This repository publishes one compiled set of PIVX Core
upgrades a day. It is not an official PIVX release, and the builds are not code-signed. Use them on
testnet or regtest only.

## What is here

- **`main`**: the PIVX Core source with the upgrades applied. It starts from one import commit of the
  upstream source, without the upstream history. Each later commit is one upgrade or one fix.
- **Releases**: one pre-release a day. Each has:
  - its release notes;
  - the test results;
  - builds for Linux (aarch64), Windows (x86_64) and, when available, macOS (arm64).

  Each archive holds `pivxd`, `pivx-cli` and `pivx-tx`, with SHA-256 sums.

## How each day's build is made

1. Upgrades are developed and reviewed on a private development server.
2. Changes that are not ready to publish are left out, and the rest are compiled into one line.
3. That line is built and tested before it is posted:
   - unit and functional tests on Linux, with and without the legacy wallet;
   - a build with the wallet disabled;
   - the unit tests on Windows under Wine;
   - release and lock-order builds on macOS, with the unit, GUI and functional suites.
4. A build that passes every test and check is posted automatically, at most once a day.

Every upgrade is judged against three goals: privacy, scalability and scarcity. Work that keeps the
network safe while those goals are pursued also counts. The release notes group the day's upgrades by
these goals.

## Authorship

Commits are published under the owner's account. Work written with AI assistance carries a
`Co-Authored-By` line that names the model. Carried commits keep their original authors.

## Licence

MIT, as upstream: see [COPYING](../COPYING). The upstream copyright notices are kept unchanged.
