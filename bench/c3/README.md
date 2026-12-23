# Moonlight video packet pool benchmark

## Current port on the LG C3

[PR #185](https://github.com/moonlight-stream/moonlight-common-c/pull/185) at `1355560` reduced p50 receiver thread CPU by **157 µs per frame** on the LG C3. All six alternating pairs favored pooling (8.32–16.75%, median 11.67%). Mean CPU per frame also decreased in all six pairs. Send-to-copy latency showed no improvement.

| µs/frame | Parent 10f876b | Port 1355560 | Paired change | Port lower |
|---|---:|---:|---:|---:|
| Receiver CPU p50 | 1,331 | 1,182 | −157 | 6/6 |
| Receiver CPU p99 | 1,878 | 1,730 | −138 | 5/6 |
| Send to copy p50 | 7,208 | 7,222 | +25 | 2/6 |
| Send to copy p99 | 8,526 | 8,623 | +118 | 2/6 |

The first two columns are medians of per-leg percentiles. The third is the median of within-pair differences. Each leg measured 150 frames after 30 warmup frames. Treat p99 as preliminary. Sender scheduling varied between runs.

The 2026-12-23 repeat used the original synthetic HEVC packet fixture, 16-packet bursts and the direct-submit receiver below. Both ARM builds ran on the C3 while the Home screensaver was active. Each delivered 49,287 packets per leg and matched the reconstructed bytes in separate intact and 279-erasure controls. A [repeat on x86-64](evidence/x86-repeat.csv) with the same fixture found no consistent saving (p50 receiver CPU +0.95%, port lower in 2/6). This tests the receive path through the decoder input copy. It excludes decoding, display and whole-app performance.

Summarize the [C3 data](evidence/c3-port.csv) and the x86-64 repeat with the same script.

```sh
python3 replay.py evidence/c3-port.csv
python3 replay.py evidence/x86-repeat.csv
```

## Earlier prototype

On an LG C3, the prototype reduced median receiver thread CPU time by 181 µs per frame (13.95% median paired reduction) in six alternating pairs. A 60 fps stream would save about 1.1% of one core at that rate. Median time to copy the frame into a contiguous decoder input buffer showed no clear change.

[Raw C3 measurements](evidence/c3.csv) include all 2,160 frames. Run this in the directory containing this README to reproduce the summary with Python 3.9 or newer. No build or device is required.

```sh
python3 replay.py evidence/c3.csv
```

| Metric in µs/frame | Baseline | Pool | Median paired change | Pool lower |
| --- | ---: | ---: | ---: | ---: |
| Thread CPU p50 | 1300 | 1132 | −181 | 6/6 |
| Thread CPU p99 | 1916 | 1727 | −191 | 6/6 |
| First send to completed copy p50 | 7193 | 7187 | +11 | 3/6 |
| First send to completed copy p99 | 8678 | 8340 | −204 | 6/6 |

Each column summarizes per-run quantiles. Paired differences and percentages are calculated within each pair before taking their median. Baseline p50 CPU ranged from 1254 to 1394 µs and pool p50 from 1082 to 1202 µs. The first send in the last baseline leg shifted its relative pacing reference by about 1 ms. Omitting the entire last pair leaves a 12.0% median paired CPU reduction. The p99 is the second slowest of just 150 measured frames per leg, so treat tail results as preliminary.

## What ran on the C3

The baseline was [e41355ea](https://github.com/moonlight-stream/moonlight-common-c/commit/e41355ea01670fd4c830b384009d31dd0339a705) with pinned recursive submodules. The candidate added only [the prototype diff](https://github.com/repparw/moonlight-common-c/commit/3c8649fb9e78ea0c963c7cf8328c44771080c19d). The upstream port uses a queue-owned pool, a single consumer and C11 atomics. The results in this section cover the prototype. An earlier x86-64 Linux replay with different pacing and socket handling showed no consistent CPU gain with variable-size frames.

Both static ARM binaries used the webOS SDK's GCC 14.2, -O2 and NDEBUG. They ran on the same four-core TV. Each process read a prebuilt packet fixture from RAM. A separate process sent 16-packet bursts across 8 ms per frame, at 60 fps, over connected IPv4 loopback sockets. The TV reported a 1 MiB receive buffer. The sender and receiver shared the TV CPU. Scheduling, frequency and background services were uncontrolled.

The source was 180 synthetic 3840×2160 HEVC Main10 PQ frames encoded at 150 Mbps CBR on an RX 6700 XT. Moonshine v0.22.0 used plain RTP, a negotiated packet size of 1392 and 20% FEC. Each leg received 49,287 datagrams of 1408 bytes, in order. The receiver checked headers, packet counts, frame numbers and buffer lengths. In separate in-memory controls, both builds hashed all reconstructed bytes identically with intact input and with one data shard omitted from each of 279 blocks.

The timed path includes the receive socket, RTP queue, HEVC depacketizer, direct-submit copy and buffer release. CPU deltas use CLOCK_THREAD_CPUTIME_ID between successive copies and include the preceding release. Wall times use CLOCK_MONOTONIC from the first send of a frame through its copy. Order alternates AB then BA, with 30 warmup frames excluded from each leg. This measures a receiver workload. It excludes Wi-Fi, decryption, whole-app CPU, NDL, decode, display and input-to-photon latency.

## Current port on x86-64

The upstream port at 1355560 was compared against 10f876b on a shared Linux host using the same 16-packet pacing. With the [original HEVC input](evidence/x86-hevc.csv), the pool used more p50 CPU in four of six pairs (median paired change +29 µs, +4.75%). With the [portable fixture](evidence/x86-portable.csv) each side won three pairs (−11 µs, −1.62%). There is no consistent x86 win. P99 send-to-copy time rose by a paired 2.18 ms for the portable fixture and 0.04 ms for the original. The portable run also shows large swings in sender intervals. These are short measurements on a shared host, and they do not isolate the pool as the cause of those tails. The same summary command accepts either CSV.

The current baseline and port both reproduced the prototype's reconstructed-buffer hash on the original input, intact and with 279 erasures. This was checked with native ASan and UBSan and webOS ARM builds under QEMU. No whole-application result is claimed.

## Run a portable comparison on Linux

Use Bash, Git, a current Rust toolchain supporting edition 2024, Python 3.9+, a C11 compiler, pthreads and OpenSSL development headers. The commands below use fresh checkouts and local sockets only. Run them from this directory. The generator reads two pinned source files from the Moonshine checkout. It creates a new packets.bin and refuses to overwrite an existing one.

```sh
git clone --depth 1 --branch v0.22.0 https://github.com/hgaiser/moonshine.git sender
git clone https://github.com/repparw/moonlight-common-c.git base
git -C base checkout --detach 10f876bf14af75a18e43d4ff71c3724139b466a2
git -C base submodule update --init --recursive
git clone https://github.com/repparw/moonlight-common-c.git pool
git -C pool checkout --detach 1355560cc614f67adcb9b12d6674e10d8f9b6292
git -C pool submodule update --init --recursive
bash generate.sh sender
bash build.sh base A
bash build.sh pool B
python3 replay.py local.csv --run ./A ./B
```

The portable fixture uses [the original frame lengths](sizes.txt), NAL prefixes and a synthetic picture body. It exercises packetization, FEC, ownership and copy behavior without requiring a GPU. The filler picture bodies cannot be decoded. The generator, receiver and original CSV use the same frame count and packet layout. For the original hardware workload, [encode.rs](encode.rs) is the encoder example used with PixelForge 0.11.0 at 83944c4f, run with 180 frames. Bitstreams can vary by driver and hardware. To re-packetize a matching original clip, use `bash generate.sh sender clip.hevc` in a fresh directory containing the harness. The runner checks the fixture hash and verifies the two controls before timing. It rejects unrecognized input and refuses to overwrite result files.

For the prototype comparison, use e41355ea for both source trees, update both sets of submodules, then apply the single 3c8649fb commit diff to the pool source tree. The stress test below is specific to the upstream port.

## Ownership and sanitizer checks

```sh
TEST_POOL=1 bash build.sh pool pool-test -g -fsanitize=address,undefined -fno-sanitize-recover=all
./pool-test
bash build.sh pool checked -g -fsanitize=address,undefined -fno-sanitize-recover=all
./checked 2
./checked 3
```

The stress test holds every slot, checks heap fallback, runs four concurrent returners against the allocating thread, and releases held packets after teardown and queue reinitialization. Modes 2 and 3 print the same reconstructed SHA-256 with 0 and 279 erasures respectively. Mode 1 is unpaced memory replay, and mode 0 is the timed socket path. Use release binaries for timing.
