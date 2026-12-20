# Single-pass regtest measurements

Build with the wallet, mining and benchmarks enabled. Use the regular
Sapling parameters. Run from the source root with a fresh temporary file.

    src/bench/bench_pivx -measure=prepare > payments.hex
    src/bench/bench_pivx -measure=verify < payments.hex
    src/bench/bench_pivx -measure=connect

Use each option alone. Check the exit status before recording output.
Generation can take several minutes. Reuse the same synthetic fixture
on each target and record its checksum. Use a fresh process for each
measurement. Record CPU, OS, build flags, worker count, emulation and
load alongside the results. Avoid comparing runs under different loads.

The first 16 payments provide 16 spend and 32 output checks, each with
a new context. Spend timing includes authorization verification and
excludes signature hashing. A separate batch of 317 distinct payments
fills 749705 of the 750000 allowed shielded bytes. Each payment has one
spend and two outputs. The payment timer covers contextual Sapling
checks including the binding signature. It excludes decoding, chain
lookups and block processing. After timing, the program checks the
complete sample payments and requires rejection of a changed copy of
every proof. Input is fixed-length transaction hex, one line per record.

The connection measurement creates a temporary chain with in-memory
databases and local block files. After coinbase maturity, each of 64
new PoW blocks spends a different mature output. Timing covers
ProcessNewBlock. Assembly, signing, solving and checking the resulting
tip and coins are outside the timer. None of these rates estimates
network capacity.
