# LMEsource v4 Market Data Receiver (`lme-receiver`)

Low-latency C++17 market data receiver, dual-line arbitrator, automatic gap/RFS recovery engine, and Level 1 / Level 2 order book reconstructor for **LMEsource v4** UDP multicast feeds (`DESIGN.md`).

---

## 1. Architecture Overview

The service enforces a strict **three-layer single-direction pipeline** connected exclusively via preallocated lock-free SPSC ring buffers (`SpscQueue<T>`), paired with an out-of-band control/logging thread:

1. **Layer 1 — Reception Layer (`include/lme/reception/`, `src/reception/`)**
   - Supports kernel-bypass **ExaNIC X10** (`ExaNicRxAdapter`, supporting both default runtime `dlopen("libexanic.so")` and compile-time static linking against `libexanic.a` via `-DEXANIC_STATIC_LIB` / `-DEXANIC_INCLUDE_DIR`, reusing only `exanic_acquire_handle`, `exanic_acquire_rx_buffer`, `exanic_receive_frame`, `exanic_expand_timestamp`, `exanic_cycles_to_timespec`, and corresponding release calls) and standard non-blocking **UDP sockets** (`SocketRxAdapter` with `IP_PKTINFO`).
   - Maintains an auxiliary Linux kernel IGMP membership socket (`IgmpManager`) with a classic BPF `ret #0` (`SO_ATTACH_FILTER`) zero-copy drop filter so switches keep forwarding multicast groups while copying zero packet bytes into kernel socket buffers.
   - Strips Ethernet (including stacked `802.1Q` / `802.1ad` VLAN tags), IPv4 (dynamic `IHL` and `tot_len`), and UDP headers (`uh_ulen - 8` exact payload extraction, excluding 64B padding or trailing FCS), routing `(dst_ip, dst_port)` in O(1) via `EndpointRouter` into `RawPacketEvent`.
   - **Zero hardcoded multicast IPs or ports** anywhere in C/C++ code (`tests/check_no_hardcoded_multicast.sh`).

2. **Layer 2 — Gap Detection & Recovery Layer (`include/lme/recovery/`, `src/recovery/`)**
   - Validates 16-byte `XdpPacketHeader` and 4-byte `XdpMsgHeader` framing without reading `MsgType >= 300` business bodies.
   - Executes active-active `Line A` / `Line B` **message-level FCFS arbitration**, deduplication, out-of-order spooling (`RealtimeMessageSpool`), Heartbeat liveness + tail-loss detection, small-gap `GAP_WAIT` (`50 ms` default, `<= 128` msgs), and Refresh Service (**RFS**) snapshot recovery (`RfsSynchronizer`, all 3 cycle-start cases + `LastSeqNum` cutover).
   - Enforces **two-phase `RefData` gating** (`depends_on_ref` — background RFS pre-collection allowed while holding delivery strictly behind `REF_DATA_READY`), `614 TradeReplay` one-round collection after cold start or L1/L2 RFS recovery, full-market `Sequence Reset (100)` coordination, `DR Signal (105)` site failover, and `UPSTREAM_BLACKOUT` intraday restart recovery.
   - Reserves `IRetransmissionClient` for future TCP RTS integration (Phase 1 ships `NullRetransmissionClient`).

3. **Layer 3 — Market Data Business Layer (`include/lme/business/`, `src/business/`)**
   - Consumes `SequencedEvent` only (zero awareness of IPs, ports, feed lines, or sequence numbers).
   - Little-endian binary decoders with strict per-type two's-complement `Null` sentinels (`0` and negative Carry/differential prices are never treated as `Null`) and 64-bit integer fixed-point `PRICE` (`10^6` scale) / `LegRatio` (`10^3` scale).
   - Maintains `RefDataStore` (`300`, `301`, `302` + 29-byte legs, `305`, and bidirectional `MergedTradableInstrumentID` indices), `MarketStateTracker` (`311`, `312` permanent intraday override, `Pause` vs `Technical Halt`), `L1TopBookBuilder` (`321` overwrite + `327` clear), `L2AggBookBuilder` (15-level stateful `322` `New`/`Change`/`Delete` with implicit level shift/eviction, snapshot fill, `327` clear, and post-message O(1) invariant self-check), `TradeDeduplicator` (`341` 5-tuple dedup + fragment reassembly), `320` IOP/IOMP, and `351` EOD stats.
   - Reserves `IOrderBookBuilder` (for L3 `323–326`) and `IMessageHandler` extension points.

---

## 2. Build, Test & Run

### Dependencies
- C++17 compiler (`g++` / `clang++`), CMake `>= 3.16`, POSIX `pthread`, `libdl` (default runtime `dlopen` mode requires no external third-party libraries at build time; static ExaNIC mode links against a local `libexanic.a` and `exanic/exanic.h`).

### Build & Run CTest Suite (Default Runtime `dlopen` Mode)
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

### Build with Static ExaNIC Library (`libexanic.a`)
For hosts that provide only the static ExaNIC archive (`libexanic.a`) without `libexanic.so`, pass **both** CMake options together (passing only one fails fast during CMake configuration):
- `-DEXANIC_STATIC_LIB=<path/to/libexanic.a>`: Path to the static `libexanic.a` archive.
- `-DEXANIC_INCLUDE_DIR=<path/to/include>`: Include root containing `exanic/exanic.h`.

When enabled, CMake defines `LME_EXANIC_STATIC_LINK` and links `libexanic.a` directly into `lme_core` / `lme_receiver` with zero runtime dependency on `libexanic.so`:
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DEXANIC_STATIC_LIB=/usr/local/lib/libexanic.a \
  -DEXANIC_INCLUDE_DIR=/usr/local/include
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

### Run Receiver Service
```bash
# Default configuration path: config/lme_receiver.yaml (Production topology)
./build/lme_receiver config/lme_receiver.yaml

# Market Test B (UAT) configuration — zero code changes or recompilation needed:
./build/lme_receiver config/lme_receiver_testb.yaml
```

- **Fail-Fast Startup (`receiver_mode: "exanic"`)**: If `ExaNicRxAdapter::open()` fails on startup (missing `libexanic.so` in default `dlopen` mode, or failed `exanic_acquire_handle` / `exanic_acquire_rx_buffer` for the configured `exanic.device` / `exanic.rx_port` in static or dynamic mode), the service flushes clear `[ERROR]` diagnostics to `stderr`, tears down IGMP sockets without starting pipeline threads, and exits immediately with code `1` (`EXIT_FAILURE`).
- **Clean Shutdown**: `SIGINT` (`Ctrl+C`) or `SIGTERM` drains SPSC queues, drops IGMP memberships, flushes async logs/metrics, and exits cleanly.
- **Manual Full Resync**: Sending `SIGUSR1` (`kill -USR1 <pid>`) triggers `force_full_resync` (`ResetAllMarketData` + full two-phase RFS rebuild).

---

## 3. Configuration & Open Items (`enabled:` Flags)

Top-level mode selection in [lme_receiver.yaml](config/lme_receiver.yaml):
- `receiver_mode`: `"socket"` (default for standard NICs / VMs) or `"exanic"` (ExaNIC X10 kernel-bypass DMA).
- `exanic.rfs_subscription_mode`: `"always_joined_soft_gate"` (recommended default) or `"on_demand"`.

### Exposure of the Two Unconfirmed Legacy Endpoints (`DESIGN.md` §3.3 & §13.2)
Both still-unconfirmed Refresh Line-A endpoints are exposed purely as standard boolean `enabled:` attributes inside the `endpoints:` sequence in [lme_receiver.yaml](config/lme_receiver.yaml) with **no special-casing in C++ code**:

1. **L1 Refresh A-line (`Ch-ID 611`, Line A)**:
   ```yaml
   - { channel_name: "Core_FuturesL1_TopBook", ch_id: 611, multicast_ip: "224.0.240.12", port: 61000, stream_role: "Refresh", product_group: "C1", line: "A", enabled: true }
   ```
2. **L2 Refresh A-line (`Ch-ID 612`, Line A)**:
   ```yaml
   - { channel_name: "Core_FuturesL2_AggBook", ch_id: 612, multicast_ip: "224.0.240.14", port: 61000, stream_role: "Refresh", product_group: "C2", line: "A", enabled: true }
   ```
Both ship with `enabled: true` per `DESIGN.md` recommendation (especially critical for `612` Line A if Line B connectivity is unavailable, since L2 `322` deltas cannot self-heal without an RFS snapshot). To revert either endpoint to its legacy commented-out state, change `enabled: true` to `enabled: false`.

---

## 4. Protocol Caveats & Design Notes

1. **Site Failover (`DR Signal 105`) `< 5 Minutes` Target (`Developer Guide` §8.8 / `SUMMARY.md` §8.2)**
   - The 5-minute interval cited by LME (*"can be as short as 5 minutes"*) is a **lower bound** on how quickly LME may complete site failover from primary shutdown to broadcasting `DRStatus = 2`. Client switchover preparation (clearing stale caches, subscribing refresh channels, initiating two-phase RFS rebuild) must therefore finish **faster than 5 minutes**. `RecoveryCoordinator` executes `ResetAllMarketData` immediately upon `DRStatus = 1` and starts two-phase RFS immediately upon the **first** `DRStatus = 2` (ignoring subsequent repeated `DRStatus = 2` messages) with zero artificial waits.

2. **`Market Data Trade (341)` 5-Tuple Deduplication Caveat (`DESIGN.md` §7.3.3 / `SUMMARY.md` §8.3)**
   - Trades received across `111` (L1), `112` (L2), and `614` (`TradeReplay`) are deduplicated by `(TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)`.
   - *Known caveat*: If a single `MatchID` ever legitimately covered multiple distinct trades for the same `TradableInstrumentID` with identical venue, cancel flag, and TaR price type, this 5-tuple would over-deduplicate. Per `Interface Spec` §3.7.1 and §8.8 Example 6 (`MatchID` `7766/7767/7768`), each matched trade pair is assigned its own distinct `MatchID`, while trade cancellations (`TradeCancelFlag = 1`) and TaS/TaR substitutions (`'D'` $\rightarrow$ `'S'`) vary the 4th and 5th fields, so the 5-tuple operates as designed.

3. **Heartbeat Tail-Loss `nextSeqNum == 1` Blind Spot (`DESIGN.md` §6.1.1 / `SUMMARY.md` §8.4)**
   - Heartbeat (`MsgCount == 0`) never advances `nextSeqNum`. Tail-loss detection (`Heartbeat.SeqNum >= nextSeqNum`) is guarded by `nextSeqNum > 1` because prior to the first message of the day (`LastSeqNum == 0`), LMEsource sends Heartbeats carrying `SeqNum = 1` (`Developer Guide` §6.3.2.2.3 Note). If real message `#1` is lost on both lines and followed by a `SeqNum = 1` Heartbeat while `nextSeqNum == 1`, the loss is indistinguishable from an idle pre-open channel until message `#2` arrives.

4. **L1 vs L2 No-Refresh Degradation Asymmetry (`DESIGN.md` §10)**
   - If `611` is disabled/absent, `L1` (`321` full-overwrite semantics) may skip an unhealed gap after `MarkChannelStale` and self-heal per instrument on subsequent `321` updates.
   - `L2` (`322` stateful delta semantics) **never** skips an unhealed gap when `612` is disabled/unreachable; it remains `Stale` and logs a `P0-ALERT` until RFS recovery or market `Order Book Clear (327)`.

5. **Notes on `DESIGN.md` vs Official LME Spec Notes (`02-lmesource-interface-spec.md`)**
   - `Sequence Reset (100)` on any **Realtime** stream triggers a **full-market reset** (clearing all instruments across `RefData`, `MarketState` including `312` override flags, and all `L1`/`L2` books, followed by two-phase RFS across all subscribed realtime channels), whereas a `100` on a **Refresh** stream clears only that round's `rfs_snapshot_buffer`. This reconciles `Interface Spec` §2.2.1 vs §3.4.2 / `Developer Guide` §8.4.1.1 by letting RFS `LastSeqNum` authoritatively anchor `nextSeqNum`.
   - In `Interface Spec` §7.9 Example 6, the extracted PDF table contains a typo (`TotalQtyOfExplicitOrders = 0` alongside `NumberOfExplicitOrders = 2`, `NumberOfImpliedOrders = 0`, `AggregateVolume = 150`); per `DESIGN.md` §7.3.2 invariant `ExplicitQty + ImpliedQty == AggregateVolume`, `test_l2_book` uses the consistent `TotalQtyOfExplicitOrders = 150`.
   - Phase-1 non-goals per `DESIGN.md` §1.2: TCP RTS (`101/102/201/202`), Level 3 full order book (`113/613`, `323–326`), intraday stats (`116/616`, `352`), non-electronic Ring/IO/PRM channels (`200/205–209`, `303/304/310/328/340/342/350/401–426`), and SFTP TIF download are not expanded in Phase 1 (extension interfaces `IRetransmissionClient`, `IOrderBookBuilder`, and `IMessageHandler` are provided).
