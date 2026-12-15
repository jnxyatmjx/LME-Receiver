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
   - Maintains `RefDataStore` (electronic `300`, `301`, `302` + 29-byte legs, `305`, bidirectional `MergedTradableInstrumentID` indices, plus isolated non-electronic `IOR_RefData` `303 InstrumentDefinition` keyed by `InstrumentID` and `304 TradableInstrumentDefinition` keyed by `TradableInstrumentID` with multi-message `FragmentReassembler`), `MarketStateTracker` (`311`, `312` permanent intraday override, `Pause` vs `Technical Halt`), `L1TopBookBuilder` (`321` overwrite + `327` clear), `L2AggBookBuilder` (15-level stateful `322` `New`/`Change`/`Delete` with implicit level shift/eviction, snapshot fill, `327` clear, and post-message O(1) invariant self-check), `TradeDeduplicator` (`341` 5-tuple dedup + fragment reassembly), `320` IOP/IOMP, `351` EOD stats, and explicit skip of `350` (`Order Statistics - Intraday`).
   - Reserves `IOrderBookBuilder` (for L3 `323–326`) and `IMessageHandler` extension points.
   - Emits decoded market data updates via `BusinessCallbacks` to optional downstream consumers such as `FileMarketDataSink` (`include/lme/persistence/file_market_data_sink.h`) for asynchronous CSV persistence without performing any disk I/O on `BizEngineThread`.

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
- `receiver_mode`: `"socket"` (default for standard NICs / VMs; requires host `sysctl` tuning in §4) or `"exanic"` (ExaNIC X10 kernel-bypass DMA).
- `exanic.igmp_interface_ip`: Local NIC IPv4 address used for `IP_ADD_MEMBERSHIP` in both `"socket"` and `"exanic"` modes.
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

## 4. Socket-Mode Linux System Configuration (`receiver_mode: "socket"`)

Unlike `receiver_mode: "exanic"` (which reads frames directly via ExaNIC DMA and bypasses the Linux IPv4 stack), `receiver_mode: "socket"` relies on standard kernel UDP multicast delivery (`SocketRxAdapter`). Before starting `lme_receiver` in socket mode, apply and persist the three kernel `sysctl` groups below using [scripts/setup-socket-mode-sysctl.sh](scripts/setup-socket-mode-sysctl.sh).

### Required Kernel `sysctl` Settings

1. **Reverse Path Filtering — `net.ipv4.conf.{all,default,<iface>}.rp_filter = 0`**
   - LME multicast source IPs (e.g., `213.86.73.131`, `213.86.73.139`) do not have a symmetric unicast return route out of the dedicated market-data multicast NIC.
   - Linux computes the effective setting for an interface as `max(net.ipv4.conf.all.rp_filter, net.ipv4.conf.<iface>.rp_filter)`. Setting `net.ipv4.conf.default.rp_filter = 0` affects only interfaces created *after* the sysctl is applied and does **not** retroactively update existing NICs. Both runtime tuning and `/etc/sysctl.d/99-lme.conf` persistence must therefore set `rp_filter = 0` on `all`, `default`, **and every existing interface**.

2. **Per-Socket IGMP Group Limit — `net.ipv4.igmp_max_memberships = 64` (minimum `>= 48`)**
   - `SocketRxAdapter` binds one shared UDP socket per destination port (`61000`) with `IP_PKTINFO` and joins all **48** configured LME multicast groups on that single file descriptor.
   - The Linux default (`20`) causes `setsockopt(IP_ADD_MEMBERSHIP)` to fail with `ENOBUFS` after the 20th group. Because `SocketRxAdapter::open()` logs `IP_ADD_MEMBERSHIP` failures at `WARN` level and continues running, leaving the default in place results in a running process with up to 28 multicast groups silently unsubscribed.

3. **UDP Socket Receive Buffers — `net.core.rmem_max = 8388608` & `net.core.rmem_default = 8388608` (`>= 8 MiB`)**
   - `SocketRxAdapter` requests `SO_RCVBUF = 4 MiB` (`4194304` bytes in `src/reception/socket_rx_adapter.cpp`, which Linux doubles internally for bookkeeping to `8388608` bytes) and is silently capped at `net.core.rmem_max` (default `~208 KiB` on standard distributions).
   - Measured LME market-open bursts reach `113 Mbps`; default `~208 KiB` kernel socket buffers overflow immediately under burst load.

### `rp_filter` Failure Mode & Diagnosis

- **Symptoms**: With `receiver_mode: "socket"` and `exanic.igmp_interface_ip` set to the local multicast NIC IP, startup joins all 48 multicast groups without error and `tcpdump` on the NIC shows continuous UDP `61000` multicast traffic, yet receiver metrics report `rx_frames=0` and channels enter `CHANNEL_BLACKOUT`.
- **Root Cause**: With strict reverse path filtering (`rp_filter = 1`), `fib_validate_source()` drops every incoming multicast packet *after* `AF_PACKET` (`tcpdump`) tap delivery but *before* the UDP socket layer because the packet's unicast source IP routes back via a different interface or default gateway.
- **Diagnostic Checklist**:
  ```bash
  # 1. Inspect active rp_filter values (effective value per NIC is max(all, <iface>)):
  sysctl -a 2>/dev/null | grep '\.rp_filter'

  # 2. Confirm UDP 61000 frames arrive at the NIC and note the multicast source IP:
  sudo tcpdump -ni <mcast_iface> -c 10 'udp port 61000'

  # 3. Check where the kernel routes that source IP (if egress dev != <mcast_iface>, rp_filter=1 drops 100%):
  ip route get 213.86.73.131

  # 4. Compare kernel counters across a 2-second interval:
  #    TcpExtIPReversePathFilter rising while UdpInDatagrams / IpExtInMcastPkts stay flat confirms rp_filter drops.
  nstat -az TcpExtIPReversePathFilter UdpInDatagrams IpExtInMcastPkts
  sleep 2
  nstat -az TcpExtIPReversePathFilter UdpInDatagrams IpExtInMcastPkts
  ```

### Automated Setup & Persistence Script

Use [scripts/setup-socket-mode-sysctl.sh](scripts/setup-socket-mode-sysctl.sh) to auto-detect all non-loopback interfaces from `/sys/class/net`, apply all required settings at runtime via `sysctl -w`, deterministically regenerate `/etc/sysctl.d/99-lme.conf`, and verify readback values:

```bash
# Preview detected interfaces, sysctl commands, and /etc/sysctl.d/99-lme.conf without modifying the host:
./scripts/setup-socket-mode-sysctl.sh --dry-run

# Apply at runtime, persist to /etc/sysctl.d/99-lme.conf, and verify active values (requires root):
sudo ./scripts/setup-socket-mode-sysctl.sh
```

---

## 5. Asynchronous Market Data CSV Persistence

`FileMarketDataSink` (`include/lme/persistence/file_market_data_sink.h`, `src/persistence/file_market_data_sink.cpp`) attaches as a downstream consumer via `BusinessCallbacks` outside the three core pipeline layers:

- **Zero Hot-Path I/O**: Callbacks on `BizEngineThread` format CSV lines into a stack buffer and enqueue `PersistedRecord` entries into a bounded lock-free `SpscQueue` (zero heap allocations, zero locks, zero disk syscalls on the business thread).
- **Backpressure & Metrics**: If the persistence SPSC ring buffer is full, new rows are dropped without blocking `BizEngineThread` and counted atomically in `MetricsRegistry::persistence_queue_drops_total` (`persist_drops=` in summary logs).
- **Writer Thread & Clean Shutdown**: A dedicated writer thread drains records in batches, flushes open files every `flush_interval_ms`, rotates directories/files across trading days, and drains all remaining queued rows on shutdown after `LmeReceiver::stop()` halts upstream threads.

### Trading-Day Directory Rule (`Europe/London`) & Timezone Implementation
- **Directory Layout**: `<base_dir>/<YYYYMMDD>/<StreamFile>.csv` (default `<base_dir>` is `mdlog`), where `YYYYMMDD` is the **`Europe/London` calendar date** (LME trading day) of `time_of_event`, **not** the UTC date.
- **Why `Europe/London` Instead of UTC**: LME Start of Day (SoD) occurs around `00:15–00:30` London time. During British Summer Time (`BST = UTC+1`), that corresponds to `23:15–23:30 UTC` on the previous UTC calendar day; partitioning by UTC date would split a trading day's opening reference/market-state data into the prior day's directory. Using the `Europe/London` calendar date keeps an entire LME trading day inside a single `<YYYYMMDD>` directory.
- **Null / Zero Timestamp Fallback**: When `time_of_event` is `0` or `Null` (`0xFFFFFFFFFFFFFFFF`), the writer thread falls back to the current wall-clock time (`CLOCK_REALTIME`) converted to `Europe/London` calendar date.
- **Timezone Implementation Choice — Option (b) (Statutory `GMT`/`BST` Rule)**: Because this C++17 project does not depend on C++20 `std::chrono` timezones, `londonTradingDateYyyymmdd()` implements the statutory UK `Europe/London` `GMT`/`BST` rule directly in pure integer arithmetic (`BST = UTC+1` from the last Sunday of March at `01:00:00 UTC` until the last Sunday of October at `01:00:00 UTC`; `GMT = UTC+0` otherwise). This avoids mutating process-global `TZ` environment variables and avoids runtime `tzdata` file dependencies. Directory/file rotation is performed exclusively on the writer thread.

### Value Encoding Rules
- **Delimiter & Header**: Comma-separated (`,`), zero spaces, with a 1-line column header written at the top of each newly created CSV file (intraday restarts open existing files in append mode without duplicating the header).
- **Prices (`*_1e6` Columns — 6 Implied Decimals)**: Per LMEsource specification, all `PRICE` fields are signed `int64` fixed-point integers with **6 implied decimal places** (`actual_price = raw_int64 / 1,000,000`). Prices are persisted **verbatim as base-10 `int64` integers** (e.g., `12345678` represents `12.345678`, `0` represents `0.000000`, `-2500000` represents `-2.500000`) with **no floating-point division or conversion**. Every price column header carries the `_1e6` suffix to indicate 6 implied decimals.
- **Null Values**: All LME two's-complement `Null` sentinels (`INT64_MIN`, `UINT64_MAX`, `UINT32_MAX`, `UINT16_MAX`, `UINT8_MAX`, and blank ASCII `' '` / `'\0'`) are written as **empty fields** (`""`), never as sentinel numbers. Note that `0` and negative prices are valid values and are never treated as `Null`.
- **Timestamps & Booleans**: Event/match/window timestamps (`time_of_event`, `matched_time`, `start_time`, `end_time`) are written as raw `uint64` nanoseconds since Unix epoch. Boolean flags (`is_stale`, `has_instrument_override_312`, `active`) are written as `0` or `1`.

### Per-Stream CSV Files & Column Schemas
In all files, `ch_id` and `channel_name` are resolved from `ReceiverConfig` (`logical_channels` and `endpoints`) via the callback's `LogicalChannelIndex`.

1. **`TopOfBook.csv`** (MsgType `321`, `L1Quote` — 18 columns):
   ```text
   ch_id,channel_name,time_of_event,tradable_instrument_id,trading_venue,bid_price_1e6,ask_price_1e6,aggregate_bid_volume,aggregate_ask_volume,number_bid_explicit_orders,bid_qty_explicit_orders,number_ask_explicit_orders,ask_qty_explicit_orders,number_bid_implied_orders,bid_qty_implied_orders,number_ask_implied_orders,ask_qty_implied_orders,is_stale
   ```

2. **`AggBook.csv`** (MsgType `322`, `L2Book` — 187 columns):
   - Prefix (7 columns, where `time_of_event` records `L2Book::last_time_of_event`):
     ```text
     ch_id,channel_name,time_of_event,tradable_instrument_id,bid_depth,ask_depth,is_stale
     ```
   - Followed by 15 bid levels (`i = 1..15`, 90 columns) and 15 ask levels (`i = 1..15`, 90 columns):
     ```text
     bid_<i>_price_1e6,bid_<i>_aggregate_volume,bid_<i>_number_of_explicit_orders,bid_<i>_total_qty_of_explicit_orders,bid_<i>_number_of_implied_orders,bid_<i>_total_qty_of_implied_orders
     ask_<i>_price_1e6,ask_<i>_aggregate_volume,ask_<i>_number_of_explicit_orders,ask_<i>_total_qty_of_explicit_orders,ask_<i>_number_of_implied_orders,ask_<i>_total_qty_of_implied_orders
     ```
   - Unpopulated levels (`i > bid_depth` or `i > ask_depth`) write empty fields across all 6 columns of that level.

3. **`MarketDataTrade.csv`** (MsgType `341`, `TradeRecord` — 15 columns):
   ```text
   ch_id,channel_name,time_of_event,tradable_instrument_id,trading_venue,matched_time,ring_session,trade_cancel_flag,price_1e6,volume,match_id,trade_at_reference_price_type,sub_type_of_trade,strategy_leg_count,legs
   ```
   - `legs` is empty for outright/electronic trades without leg records; when strategy leg records are present, legs are encoded without commas or spaces as `;`-delimited `leg_price_1e6:leg_volume:leg_match_id:leg_trade_at_ref_price_type` tuples.

4. **`InstrumentState.csv`** (MsgType `311/312`, `InstrumentMarketState` — 12 columns):
   ```text
   ch_id,channel_name,time_of_event,tradable_instrument_id,contract_code,source_channel_idx,trading_state,trading_state_condition,timetable_control_type,start_time,end_time,has_instrument_override_312
   ```

5. **`IndicativeOpen.csv`** (MsgType `320`, `IndicativeOpeningState` — 8 columns):
   ```text
   ch_id,channel_name,time_of_event,tradable_instrument_id,iop_1e6,iomp_1e6,volume,active
   ```

6. **`EodStats.csv`** (MsgType `351`, `EodTradeStats` — 8 columns):
   ```text
   ch_id,channel_name,time_of_event,tradable_instrument_id,open_price_1e6,trade_high_1e6,trade_low_1e6,closing_price_1e6
   ```

7. **`ContractDefinition.csv`** (MsgType `300`, Electronic `ContractDefMsg` — 19 columns, PK `contract_code`):
   ```text
   ch_id,channel_name,pkt_send_time,trading_venue,contract_code,name,contract_type,product_code,underlying_type,underlying_contract_code,trading_currency,settlement_type,settlement_pricing_method,exercise_style,lot_unit,lot_size,lot_size_type,price_type,first_trading_date
   ```

8. **`OutrightDefinition.csv`** (MsgType `301`, Electronic `OutrightDefMsg` — 29 columns, PK `tradable_instrument_id`):
   ```text
   ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,merged_tradable_instrument_id,linked_tradable_instrument_id,product_code,contract_type,trading_currency,contract_code,expiry_date,prompt_type,strike_price_1e6,option_type,exercise_style,prompt_date_label,price_code,isin,cfi_code,market_code,market_segment_code,tick_size_id,lot_size,lot_size_type,last_trading_date,settlement_type,settlement_pricing_method,underlying_type
   ```

9. **`StrategyDefinition.csv`** (MsgType `302`, Electronic `StrategyDefMsg` — 24 columns, PK `tradable_instrument_id`):
   ```text
   ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,merged_tradable_instrument_id,product_code,contract_type,trading_currency,strategy_type_code,contract_code,exercise_style,price_code,market_code,market_segment_code,tick_size_id,lot_size,lot_size_type,last_trading_date,settlement_type,settlement_pricing_method,underlying_type,strategy_leg_count,legs
   ```
   - `legs` encodes each 29-byte `StrategyLegDef` as `leg_number:leg_buy_sell:leg_ratio_1e3:leg_delta_hedge_price_1e6:leg_tradable_instrument_id`, separated by `;`.

10. **`PriceLimits.csv`** (MsgType `305`, Electronic `PriceLimitsMsg` — 7 columns, PK `tradable_instrument_id`):
    ```text
    ch_id,channel_name,pkt_send_time,tradable_instrument_id,upper_price_limit_1e6,lower_price_limit_1e6,transaction_time
    ```

11. **`InstrumentDefinition.csv`** (MsgType `303`, `IOR_RefData` `InstrumentDefRecord` — 12 columns, PK `instrument_id`):
    ```text
    ch_id,channel_name,pkt_send_time,instrument_id,name,contract_code,underlying_instrument_id,expiry_date,strike_price_1e6,option_type,cfi_code,isin
    ```
    - Internal spaces in `name` (and `300` `name` / `lot_unit`) are converted to `_` with leading/trailing spaces and commas trimmed.

12. **`TradableInstrumentDefinition.csv`** (MsgType `304`, `IOR_RefData` `TradableInstrumentDefRecord` — 31 columns, PK `tradable_instrument_id`):
    ```text
    ch_id,channel_name,pkt_send_time,tradable_instrument_id,instrument_id,trading_venue,business_days_to_expiry,last_trading_date,tick_size_id,contract_code,contract_type,instrument_type,trading_currency,market_code,market_segment_code,product_code,underlying_tradable_instrument_id,settlement_date,expiry_date,option_type,strike_price_1e6,cfi_code,isin,trade_at_reference,price_code,prompt_date_label,prompt_type,option_strike_relative_position,strategy_type_code,strategy_leg_count,legs
    ```
    - Multi-message `304` strategy definitions (`RemainingRecords` / `RecordCount`) are reassembled before persistence; `legs` uses the same `;`-delimited `leg_number:leg_buy_sell:leg_ratio_1e3:leg_delta_hedge_price_1e6:leg_tradable_instrument_id` format (empty for outrights). `option_strike_relative_position` (offset 122) is decoded and persisted as `uint32` (`0xFFFFFFFF` Null $\rightarrow$ empty). MsgType `350` (`Order Statistics - Intraday`) on `IOR_RefData` (`200/700`) is explicitly ignored and never persisted.

### Reference Data Primary-Key Deduplication
- All 6 reference-data CSV streams (`300`, `301`, `302`, `305`, `303`, `304`) enforce **intraday primary-key deduplication** on the writer thread (including seeding from any pre-existing `<YYYYMMDD>` CSV file on intraday process restart):
  - Within the same `Europe/London` trading day (`YYYYMMDD`), each primary key (`contract_code` for `300`, `instrument_id` for `303`, `tradable_instrument_id` for `301/302/304/305`) is written on first arrival;
  - Subsequent RFS snapshot replays with identical business columns (ignoring `pkt_send_time`) are skipped;
  - If any business field changes intraday for an existing primary key, a new row is appended to the CSV.

### `persistence` Configuration Reference (`config/lme_receiver.yaml`)
```yaml
persistence:
  enabled: true                   # Master switch (default: true)
  base_dir: "mdlog"               # Root output directory (default: "mdlog")
  flush_interval_ms: 1000         # Periodic stdio fflush interval in ms (default: 1000)
  queue_capacity: 65536           # SPSC queue capacity, rounded up to power of 2 (default: 65536)
  l1: true                        # Write TopOfBook.csv (default: true)
  l2: true                        # Write AggBook.csv (default: true)
  trade: true                     # Write MarketDataTrade.csv (default: true)
  instrument_state: true          # Write InstrumentState.csv (default: true)
  indicative_open: true           # Write IndicativeOpen.csv (default: true)
  eod_stats: true                 # Write EodStats.csv (default: true)
  contract_def: true              # Write ContractDefinition.csv (default: true)
  outright_def: true              # Write OutrightDefinition.csv (default: true)
  strategy_def: true              # Write StrategyDefinition.csv (default: true)
  price_limits: true              # Write PriceLimits.csv (default: true)
  instrument_def: true            # Write InstrumentDefinition.csv (default: true)
  tradable_instrument_def: true   # Write TradableInstrumentDefinition.csv (default: true)
```

---

## 6. Protocol Caveats & Design Notes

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
