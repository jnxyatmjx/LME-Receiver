# LME 接收服务新增 IOR_RefData 码表频道（MsgType 303 / 304）方案

> 状态：**已实施并与代码对齐，见 §8 实施结果。**
> 核实基线：`~/workspace/lme-receiver/`，梳理时 `HEAD aa11f97`；实施后本地验证通过
> （全新构建零警告、ctest 16/16），与代码对齐后一并提交至远程 main。
> 梳理模型：agy `gemini-4-carbon-medium`（Hong 指定的本项目默认模型），完整原始输出见
> `agy-iorefdata-plan.log`；实施模型：同为 agy `gemini-4-carbon-medium`，原始输出见
> `agy-iorefdata-impl.log`。本文档中的关键结论均由子代理独立复核（知识库笔记 + 原文抽取 +
> 代码 grep/行号），与 agy 输出一致处才写入；agy 发现的 3 处初步结论偏差已在第 1 节标注。
> 约定：中文叙述，英文术语、字段名、消息类型、枚举值、数值保留原文。
> 注意：§5.4 的行数与 §5.5 的表头为实施前估算/建议，**以 §8 的实际实施结果为准**。

---

## 1. 结论先行

### 1.1 303 / 304 的正确身份：MsgType，不是 Ch-ID

| 项目 | 结论 |
|---|---|
| 303 | MsgType，`Instrument Definition`（非电子参考数据） |
| 304 | MsgType，`Tradable Instrument Definition`（非电子参考数据） |
| Ch-ID | 303 / 304 不是 Ch-ID。频道表中不存在 303/304 的 Ch-ID（注意勿与 `307 = LBMA_PRM_RefPrices` 混淆） |

出处：`LMEsource Client Interface Specification v4.13` §3.3（PDF p.20）、§5.1.1 / §5.1.2
（PDF p.61–62）；中文笔记 `~/workspace/knowledge/lme/02-lmesource-interface-spec.md` §5.1。

### 1.2 正确的订阅地址（生产 v4，逐项核实无误）

| 项目 | 取值 |
|---|---|
| 逻辑频道名 | `IOR_RefData`（Interface Spec Appendix D 表中描述名为 `Non-Electronic Reference Data`） |
| 实时 Ch-ID | **200** |
| 刷新 Ch-ID | **700** |
| 实时组播 IP | Line A `224.0.240.83`，Line B `224.0.241.83` |
| 刷新组播 IP | Line A `224.0.240.84`，Line B `224.0.241.84` |
| 端口 | **UDP 61000**（生产 v4 四路 Feed 表尾均注明 `All ports are UDP 61000`） |
| Product Group | **C1, C2, C3, G1, G2, G3** |
| 承载消息 | 303、304（另见 §1.5 关于 350 的说明） |

出处：`LME Systems Connectivity Guide v5.4` **原文 §4.4** `Production LMEsource v4 Multicast
Market Information Services`（PDF p.16–19，DC1/DC2 四路 Feed 的组播目的 IP 完全相同）；
`Interface Spec v4.13` Appendix D §12.1（PDF p.150–153），303/304 行标注
`Non-Electronic Reference Data 200 / 700`。

> ⚠️ **章节号纠偏（agy 发现）**：任务背景中写的“Connectivity Guide 生产 v4 频道表 §4.5”
> 是中文笔记 `03-connectivity-guide.md` 的**自编号**；英文原文的章节号是 **§4.4**。
> 引用原文时请用 §4.4；引用中文笔记时用笔记的 §4.5。地址、端口、product group 本身逐项核对无误。

对照（测试环境 Market Test B，供联调时用，勿与生产混淆）：实时 200 =
`224.0.230.83 / 224.0.231.83`，刷新 700 = `224.0.230.84 / 224.0.231.84`，端口 **UDP 51000**，
product group 相同。出自 Connectivity Guide v5.4 §6.4.2（PDF p.27–28）及
`config/lme_receiver_testb.yaml` 第 2 行注释。

### 1.3 303 / 304 消息结构（已核实）

**303 Instrument Definition — 固定 103 字节**（Interface Spec §5.1.1，PDF p.61–62）：

| Offset | Field | Format | Len | 说明 |
|---|---|---|---|---|
| 0 | MsgSize | Uint16 | 2 | 消息大小 = 103 |
| 2 | MsgType | Uint16 | 2 | 303 |
| 4 | InstrumentID | Uint64 | 8 | 唯一 Instrument 标识（主键） |
| 12 | Name | String | 40 | 工具名称 |
| 52 | ContractCode | String | 12 | 如 `PBDF`、`OCDF` |
| 64 | UnderlyingInstrumentID | Uint64 | 8 | 标的 Instrument 引用，否则 NULL |
| 72 | ExpiryDate | Uint32 | 4 | YYYYMMDD |
| 76 | StrikePrice | Int64 | 8 | 期权行权价，期货为 NULL，隐含 6 位小数 |
| 84 | OptionType | String | 1 | C = Call；P = Put；期货为空格 |
| 85 | CFICode | String | 6 | ISO 10962 |
| 91 | ISIN | String | 12 | 不适用时为空格 |

描述一个期货 outright prompt date，或期权的 Call/Put 行权价。

**304 Tradable Instrument Definition — 头部固定 138 字节 + 变长腿**（Interface Spec §5.1.2，
PDF p.62–67）：描述 Ring（`RK`）或 Inter Office（`IO`）场所的一个 outright、strategy 或
Trade at Reference 可交易工具。**不含电子盘 `EL`**（电子盘由 301/302 定义）。主键
`TradableInstrumentID (Uint64)`。关键字段：`InstrumentID`（与 303 关联；strategy 时为 NULL）、
`TradingVenue`（`RK`/`IO`）、`BusinessDaysToExpiry`、`LastTradingDate`、`TickSizeID`、
`ContractCode`、`ContractType`（F/O）、`InstrumentType`（O = Outright；S = Strategy）、
`TradingCurrency`、`MarketCode`、`MarketSegmentCode`、`ProductCode`、`StrikePrice`（Int64，1e6）、
`TradeAtReference`（Uint8）、`PriceCode`、`PromptDateLabel`、`PromptType`、
`OptionStrikeRelativePosition`（Uint32，见 §5.3 第 3 项未确认点）、`StrategyTypeCode`、
`RemainingRecords`（Uint16）、`RecordCount`（Uint16）、`StrategyLegCount`（Uint32），
随后每腿 29 字节重复组（`LegNumber` Uint32 + `LegBuySell` String(1) + `LegRatio` Uint64 1e3 +
`LegDeltaHedgePrice` Int64 1e6 + `LegTradableInstrumentID` Uint64）。

> ⚠️ **长度公式纠偏（agy 发现，已用原文抽取复核确认）**：任务背景中写的
> “304 总长为 138 + 29×StrategyLegCount”**不准确**。规范原文表尾写的是
> `Total length: 138 + 29no (no = value of Record Count)`，即单条消息总长 =
> **138 + 29 × RecordCount**。v4.10 变更记录亦写明
> `304, 328 and 341 message length updated to value of RecordCount`
> （source-text `LMEsource_Client_Interface_Specification_v4_13.txt` L9058）。
> 区别只在**分片场景**：超长策略跨多条 304 分片时，单包长度由本包实际携带的腿数
> `RecordCount` 决定；`StrategyLegCount` 是该策略的总腿数。Outright 时
> `RecordCount = 0`，总长 138 字节。解码时长度校验必须用 `138 + 29 * record_count == size`，
> 不能用 `StrategyLegCount`。

### 1.4 发布时刻与发布节奏（已核实）

- **开盘**：LMEsource start **伦敦时间 00:30**，先发 `Sequence Reset (100)`，随后发布 303 与 304
  （全量：当日有效的 Instruments 与 Tradable Instruments）。
  出处：Interface Spec **§2.2.1 Start of Day**（PDF p.15）。
  > ⚠️ 章节纠偏：00:30 不在 §5.6；§5.6 `Publication Schedule Summary`（PDF p.96）只列
  > 08:45–18:15 的定时价格/持仓/库存消息（401–405/420–426）。
- **盘中新增**：盘中在 Inter Office 新建 outright 期权/TAPO 时增发对应的 303；
  盘中用户创建的 Tradable Instruments 增发 304（IO：期货策略、TaR、期权、TAPO；
  Ring：期货策略）。期权 304 在创建当日实时流仅发一次，次日转入开盘全量。
  出处：`Market Data Guide to Reference Data v1.00` §1.6 / §1.7（PDF p.12）；
  Interface Spec §5.1.2。
- **刷新快照**：700 刷新通道每约 **45 秒**重发**全量**快照（见 §1.5），因此日内任意时刻启动
  都能靠 700 补全完整码表，不存在“只在 00:30 发一次、日内启动收不到码表”的问题（§5.1 详述）。

### 1.5 700 刷新快照内容、顺序与周期（已核实）

- **内容**（Interface Spec §6.4.1，PDF p.105；原文抽取 L5642–L5645）：
  `A full list of all Instrument Definition (303) messages and any additions made intraday`；
  `A full list of all Tradable Instrument Definition (304) messages which includes any
  modifications or additions made intraday`。即 700 快照是**全量 303 + 全量 304（含盘中修改/新增）**。
- **顺序**（§6.4.1 `Reference Data and Intraday Statistics` 刷新通道）：
  `303 → 304 → Order Statistics - Intraday (350)`，最后以 `Refresh Complete (203)` 收尾，
  203 携带对应 200 实时流的 `LastSeqNum`。
- **周期**：标准快照间隔 **45 秒**（§2.1，PDF p.12：`The time period between snapshots is
  45 seconds, but this may vary across multicast channels`）。配置中已有
  `rfs_snapshot_interval_expected_ms: 45000` 与 `rfs_cycle_timeout_ms: 600000`（`IOR_RefData` `700` 实测单轮约 `150s`、`705` 于 2026-12-09 实测单轮精确 `480s`，超时从轮次锚点起算覆盖一整轮并留余量）与之对应。

关于 **350**：§6.4.1 的刷新顺序表把 350 列在同一 `Reference Data and Intraday Statistics`
通道内；但 Appendix D 宽表（PDF p.153，文本抽取列对齐有错位，见 02 笔记 §12.1 说明）中
350 一行标注为 `N/A / N/A`。以 §6.4.1 为准：350 与 303/304 **同在 200/700 通道内**发送，
本期方案为**显式忽略 350、不解码、不落盘**（见 §4 与 checklist B-5）。

---

## 2. 需要加的配置

### 2.1 新逻辑频道 + 4 条 endpoint（可直接贴入 `config/lme_receiver.yaml`）

```yaml
# --- 贴入 logical_channels: 列表（建议放在 Growth_Futures_RefData 之后、Core_FuturesL1_TopBook 之前）---
  - name: "IOR_RefData"
    category: "RefData"
    product_group: "C1,C2,C3,G1,G2,G3"
    depends_on_ref: ""

# --- 贴入 endpoints: 列表末尾（总端点数由 20 增至 24）---
  # 7. IOR_RefData (Realtime 200 / Refresh 700 — MsgType 303/304/350)
  - { channel_name: "IOR_RefData", ch_id: 200, multicast_ip: "224.0.240.83", port: 61000, stream_role: "Realtime", product_group: "C1,C2,C3,G1,G2,G3", line: "A", enabled: true  }
  - { channel_name: "IOR_RefData", ch_id: 200, multicast_ip: "224.0.241.83", port: 61000, stream_role: "Realtime", product_group: "C1,C2,C3,G1,G2,G3", line: "B", enabled: true  }
  - { channel_name: "IOR_RefData", ch_id: 700, multicast_ip: "224.0.240.84", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3,G1,G2,G3", line: "A", enabled: true  }
  - { channel_name: "IOR_RefData", ch_id: 700, multicast_ip: "224.0.241.84", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3,G1,G2,G3", line: "B", enabled: true  }
```

### 2.2 各字段取值依据

| 字段 | 取值 | 依据 |
|---|---|---|
| `category` | `"RefData"` | 合法枚举仅 `RefData \| MarketData \| TradeReplay \| DrControl`（`src/config_loader.cpp:142-148`）。设为 `RefData` 后，单频道 RFS 重建完成触发 `ResetChannelState` 时，`business_engine.cpp:117-120` 会调用 `ref_store_.clearChannel(ch_idx)` 清空该频道旧参考数据再重灌快照；且未来若订阅非电子行情频道（如 `205/705 Core_IOR_StatusOrdersTrade`），可直接将其 `depends_on_ref` 指向 `"IOR_RefData"`（`config_loader.cpp:266-269` 强制校验被依赖频道的 `category` 必须为 `RefData`）。 |
| `book_level` | 省略（默认 `None`） | 默认值即 `BookLevel::None`（`include/lme/config.h:66`、`src/config_loader.cpp:150-156`）。`BusinessEngine` 构造函数（`business_engine.cpp:18-26`）仅为 `L1`/`L2` 分配订单簿构建器，`RefData` 频道无订单簿。写 `"None"` 与省略等价；与现有 `Core_Futures_RefData` 一样省略即可。 |
| `depends_on_ref` | `""`（空） | `IOR_RefData` 自身就是顶层参考数据频道，无父级依赖。空字符串使 `resolveAndValidateConfig` 将 `depends_on_ref_idx` 设为 `kInvalidChannelIndex`（`config_loader.cpp:271-273`），启动时 `parent_initially_ready = true`（`recovery_coordinator.cpp:86`、`177`），直接进入 `Refreshing` 同步 700 快照，不进入 `WaitRefDep`。 |
| `product_group` | `"C1,C2,C3,G1,G2,G3"` | Connectivity Guide §4.4 生产 v4 表 `IOR_RefData` 行原文。 |
| `stream_role` / `line` / `port` | `Realtime`/`Refresh`，A/B，61000 | 与现有 20 条 endpoint 的写法完全一致；`port: 61000` 为生产 v4 组播端口。 |

### 2.3 配套联动：测试配置与测试断言必须同步改

`tests/test_config.cpp:29-32,59-60` 硬断言生产与 testb 两份配置均为
`logical_channels.size() == 6`、`endpoints.size() == 20`、`routeCount() == 20`。
只改生产 YAML 不改 testb 与断言会导致 `test_config` 失败。因此动手时必须同步：

- `config/lme_receiver_testb.yaml` 中加入同样的 `IOR_RefData` 逻辑频道与 4 条 endpoint，
  地址用测试环境子网/端口：实时 `224.0.230.83 / 224.0.231.83`，刷新
  `224.0.230.84 / 224.0.231.84`，端口 **51000**；
- `tests/test_config.cpp` 断言更新为 `7` / `24`。

---

## 3. 代码现状核实结果

### 3.1 结论：303 / 304 目前在代码中完全不存在，收到后静默计数丢弃

全仓检索 `303 | 304 | IOR_RefData` 在 `include/`、`src/`、`tests/`、`config/` 下
**0 命中**（“303/304”只出现在无关数字如端口、行权价测试数据中）。

### 3.2 逐项核实（文件名 + 行号）

| 层 | 现状 |
|---|---|
| 解码层 `include/lme/business/decode.h:13-32` | 仅定义 MsgType 常量 `300, 301, 302, 305, 311, 312, 320, 321, 322, 323–327, 329, 341, 351, 352`。**无 303、304（亦无 350）常量**。 |
| 解码层 `include/lme/business/decode.h:104-355`、`src/business/decode.cpp:82-386` | 仅实现 13 个解码函数（300/301/302/305/311/312/320/321/322/327/329/341/351）。**无 303/304 结构体与 decode 函数**。可复用基础设施：`decode.h:157` 的 `StrategyLegDef`（29 字节）与 304 腿布局逐字节一致；`decode.h:359` 的 `FragmentReassembler<RecordT>` 已实现 `RemainingRecords / RecordCount` 分片重组（`test_decode.cpp:181-193` 验证过）。 |
| 业务引擎 `src/business/business_engine.cpp:193-436` | `handleBusinessMessage()` 的 `switch (ev.msg_type)`（L199–L425）无 303/304 分支。到达时路径：① `metrics_.channels[ch].biz_msgs_processed` +1（L195–197）；② 落入 `default: break;`（L423–424）；③ 查 `custom_msg_handlers_.find(ev.msg_type)`（L427–432），默认未注册任何插件；④ `metrics_.biz_unhandled_msg_type_total.fetch_add(1)`（L435）后**静默丢弃返回**。注意：`include/lme/metrics.h:162-192` 的 10 秒周期日志 `formatSummaryLine` **未打印** `biz_unhandled_msg_type_total`，该计数只存在于 `MetricsSnapshot` 内存快照中——只加订阅不加解码时，303/304 到达后从日志里看不到任何痕迹，只能从 metrics 快照发现计数在涨。 |
| 参考数据仓库 `include/lme/business/ref_data_store.h:54-94`、`src/business/ref_data_store.cpp:41-132` | 只存 **4 种电子盘消息**：300（`contracts_`，键 `contract_code`）、301（`onOutrightDef`）、302（`onStrategyDef`）、305（`onPriceLimits`），后三者共用以 `uint64_t tradable_instrument_id` 为键的 `instruments_`。**无任何 303/304 存储结构**。 |
| 回调 `include/lme/business/business_engine.h:47-56` | `BusinessCallbacks` 仅含 6 个业务回调（`on_l1_quote`、`on_l2_book`、`on_trade`、`on_instrument_state`、`on_indicative_open`、`on_eod_stats`）+ `request_channel_resync`。**无任何参考数据回调**（300/301/302/305 入库也不经过回调）。 |
| 落盘 `include/lme/persistence/file_market_data_sink.h:22-31`、`src/persistence/file_market_data_sink.cpp:333-383` | 恰好 **6 个 `PersistStream`**（`kPersistStreamCount = 6`）：`TopOfBook`（`TopOfBook.csv`）、`AggBook`（`AggBook.csv`）、`MarketDataTrade`（`MarketDataTrade.csv`）、`InstrumentState`（`InstrumentState.csv`）、`IndicativeOpen`（`IndicativeOpen.csv`）、`EodStats`（`EodStats.csv`）。**无任何参考数据落盘流**。 |
| 配置结构 `include/lme/config.h:58-76` | `PersistenceConfig` 只有 `l1/l2/trade/instrument_state/indicative_open/eod_stats` 6 个开关，**无参考数据开关**。 |

### 3.3 只加订阅、不改代码时会发生什么

Layer 1 收包路由与 Layer 2 A/B 双线仲裁、700 RFS 快照同步切流均可正常工作——因为
Layer 2 只校验 16 字节 `XdpPacketHeader` + 4 字节 `XdpMsgHeader` 边界并识别
`100/105/203`（`src/recovery/rfs_synchronizer.cpp:29-60`），不依赖 MsgType 解码。
即：**订阅本身零代码改动即可跑通**（IGMP 加组、双线去重、RFS 快照、RefData 门控就绪全走现有通用路径），
303/304 到达业务层后按 §3.2 路径静默计数丢弃，**不入库、不落盘、不影响现有 6 个流**。
这也是分两步走的依据：第一步先上订阅验证链路与 700 快照，第二步再改代码做解码入库落盘。

---

## 4. RefData 门控逻辑核实：新增 IOR_RefData 会不会影响现有行情频道

### 4.1 结论：门控放行上 100% 不受影响；但有两个跨频道间接耦合点必须知晓

代码是**严格按每个子频道自身的 `depends_on_ref_idx` 单独等待各自的父 RefData 频道**，
**不是**等全部 RefData 频道就绪：

- `src/config_loader.cpp:259-274` 把 `depends_on_ref` 解析为单一父索引 `depends_on_ref_idx`；
- `src/recovery/recovery_coordinator.cpp:190-205` `propagateRefDataReady(ref_ch_idx)`
  仅唤醒 `depends_on_ref_idx == ref_ch_idx` 的子频道；
- 现有 `Core_FuturesL1_TopBook`、`Core_FuturesL2_AggBook`、`Core_Futures_TradeReplay` 的
  `depends_on_ref` 均绑定 `"Core_Futures_RefData"`（`lme_receiver.yaml:49-65`），
  只要 `Core_Futures_RefData`（615）就绪即刻放行，与 `IOR_RefData`（以及现有的无子频道
  `Growth_Futures_RefData`）完全独立。

### 4.2 `ref_data_ready_` 何时置 true（`src/recovery/channel_arbitrator.cpp`）

- **DualStream 拓扑 + 默认 `startup_mode == "auto_intraday_safe"`**（IOR_RefData 配了 200+700，
  属于此类）：初始 `ref_data_ready_ = false`，进入 `Refreshing`；
  **必须完成一轮完整 RFS 快照并执行 cutover 追平实时缓存、进入 `Normal` 态后，才置
  `ref_data_ready_ = true`**（`channel_arbitrator.cpp:640-644`；若切流瞬间实时缓存恰有小缺口
  进 `GapWait`，则在双线补齐回 `Normal` 时置 true，见 L948–952）。
- **RealtimeOnly 拓扑（无启用状态的 Refresh 端点）或 `startup_mode == "start_of_day"` 时**：
  构造及全市场重置时**立即置 `ref_data_ready_ = true`** 并进入 `Normal`
  （L307–312、L327–332、L488–493）。与 IOR_RefData 无关，仅作对照。

### 4.3 IOR_RefData 自身在 `auto_intraday_safe` 下的就绪步骤

1. 启动进 `Refreshing`（RFS 为 `SeekingBoundary`），Ch-ID 200 实时包全部暂存进
   `RealtimeMessageSpool`（`channel_arbitrator.cpp:877-895`）；
2. Ch-ID 700 收到空闲 Heartbeat 或上一轮末尾 `Refresh Complete (203)` 锚定起点，转入
   `Collecting`（`rfs_synchronizer.cpp:359-421`）；
3. 连续无缺口收齐整轮 700 快照（`303 → 304 → 350`）直至本轮 `Refresh Complete (203)`，
   原子投递快照至 `BusinessEngine`，丢弃 spool 中 `<= LastSeqNum` 的实时消息并回放
   `> LastSeqNum` 的消息，切入 `Normal` 并置 `ref_data_ready_ = true`
   （`channel_arbitrator.cpp:613-644`）。

**若 700 迟迟不来**：IOR_RefData 一直处于 `Refreshing` 且 `ref_data_ready_ == false`，
每 600 秒（`rfs_cycle_timeout_ms`）超时重试并打告警，Ch-ID 200 实时消息也一直扣留在 spool
中不向 `BusinessEngine` 放行；**它只阻塞 IOR_RefData 自身（无码表产出），不拖住现有的任何
行情或参考数据频道**——因为没有任何现有频道的 `depends_on_ref` 指向它。

### 4.4 两个跨频道间接耦合点（非门控，但动手前必须知道）

1. **实时流 `Sequence Reset (100)` 全市场联动**
   （`recovery_coordinator.cpp:340-393`、`451-465`）：任意实时频道（含 Ch-ID 200）收到
   非重复的 100 时，若不在 `seq_reset_dedup_window_ms (5000ms)` 的已有重置纪元内，会触发
   `executeFullMarketResync()` 清空全市场所有频道状态、重走两阶段 RFS。
   00:30 各频道同批发的 100 在 5 秒窗口内会幂等合并，无害；**仅当 200 在日内单独发实时 100、
   或晚于电子盘 > 5 秒发 100 时，会连带重置电子盘频道**（重建，不是丢数据，但会引起全市场
   RFS 重同步与短暂行情停顿）。实盘中 200 是否会单独发 100，**未确认**，需上线后观察。
2. **单频道静音/超时告警**（`recovery_coordinator.cpp:519-549`、
   `rfs_synchronizer.cpp:499-516`）：若交换机/防火墙未放通
   `224.0.240.83/.84`、`224.0.241.83/.84:61000` 就启用配置，不会阻塞电子盘收数，
   但会持续刷 `Single-line silence`、`CHANNEL_BLACKOUT` 与 `RFS sync timeout`（P0 Alert）日志。
   建议链路未确认前先把 4 条 endpoint 的 `enabled` 暂置 `false`（见 checklist B-2）。

---

## 5. 落地部分：要不要改代码、改什么、改动量

### 5.1 总结论：要落盘码表必须改代码；现有 6 个落盘流完全不需要动

| 范围 | 是否要改 |
|---|---|
| 只订阅 IOR_RefData、不入库不落盘 | **不用改代码**，只改 YAML（§2）即可；303/304 静默计数丢弃（§3.3） |
| 入库 `RefDataStore` 并落盘 CSV | **必须改代码**，全部为纯增量扩展；**现有 6 个落盘流（TopOfBook / AggBook / MarketDataTrade / InstrumentState / IndicativeOpen / EodStats）零改动**，`main.cpp` 零改动 |

### 5.2 ID 命名空间关系（存储设计的关键依据，已核实）

1. **303 的 `InstrumentID` vs 301/302/304 的 `TradableInstrumentID`：不同实体层级、不同
   ID 命名空间，数值可能重合，绝不可混用同一张 `uint64_t` 哈希表。**
   依据：`Market Data Guide to Reference Data` §1.4–§1.5 及 TIF XML 示例
   （04 笔记，如 `instrumentId=46` vs `tradableInstrumentId=4106`），两套序列各自独立分配。
2. **304 的 `TradableInstrumentID`（RK/IO）vs 电子盘 301/302 的 `TradableInstrumentID`（EL）：
   同一全局命名空间，跨所有交易场所全局唯一、永不重用，数值绝不会重合冲突。**
   依据：`Market Data Guide to Reference Data` §1.5（PDF p.12）原文：
   `TradableInstrumentIDs are unique across trading venues and are not reused.`；
   Interface Spec §5.1（PDF p.61）示例亦展示同一 `InstrumentID=11111` 下
   Electronic（86236/31963/31970）、Ring（96200）、Inter Office（97300）分配互不重叠。
   **工程建议**：尽管不会碰撞，`RefDataStore` 中仍强烈建议为 303 和 304 **分别建独立容器**
   （`instrument_defs_` 按 `InstrumentID` 索引，`non_elec_tradable_defs_` 按
   `TradableInstrumentID` 索引），**不要把 304 塞进现有的电子盘 `instruments_` /
   `contract_to_instruments_`**——因为 `src/business/market_state_tracker.cpp:19` 在收到
   电子盘 311 `MarketStateContract` 时会遍历 `ref_store_.getInstrumentsForContract(code)`，
   若混入同 `ContractCode`（如 `CADF`）的数万个 Ring/IO 304 合约，会污染电子盘
   `MarketStateTracker` 内存表。

### 5.3 两个文件还是合并一个文件：建议拆成两个

建议 `InstrumentDefinition.csv`（303）与 `TradableInstrumentDefinition.csv`（304）
**两个独立文件**，不合并：

1. 关系模型是一对多：1 条 303（`InstrumentID`）对应多条不同场所/价格代码的 304
   （`TradableInstrumentID`，通过外键 `instrument_id` 关联）；
2. 列结构差异极大：303 仅 9 个业务字段（含 40 字节 `Name`、`UnderlyingInstrumentID`），
   304 含 25 个头部业务字段 + 变长策略腿数组；硬拼成宽表每行近半数列恒为空，
   破坏现有 6 个 CSV“一表一模型、无冗余空列”的规整结构。

### 5.4 逐文件改动清单与行数估算

| 模块 / 文件 | 具体改动内容 | 估算行数 |
|---|---|---|
| **1. 解码层** `include/lme/business/decode.h`、`src/business/decode.cpp` | 新增常量 `kMsgTypeInstrumentDef = 303`、`kMsgTypeTradableInstrumentDef = 304`（建议顺带加 `kMsgTypeOrderStatsIntraday = 350` 以便显式跳过 700 中的 350）；新增 `InstrumentDefMsg`（`kFixedSize = 103`）与 `TradableInstrumentDefMsg`（`kHeaderSize = 138`，复用 `StrategyLegDef`，`kMaxInlineLegs = 46`，即单包 XDP 上限 1484 字节可容纳的腿数 `(1484-138)/29 = 46`）；实现 `decodeInstrumentDef()` 与 `decodeTradableInstrumentDef()`（**长度校验严格使用 `138 + 29 * record_count == size`**，见 §1.3 纠偏）。 | ~140 行 |
| **2. 参考数据仓库** `include/lme/business/ref_data_store.h`、`src/business/ref_data_store.cpp` | 新增 `InstrumentDefRecord`（含 `pkt_send_time_ns` + 303 字段）与 `TradableInstrumentDefRecord`（含 `pkt_send_time_ns` + 304 字段 + 重组后的 `std::vector<StrategyLegDef> legs`）；新增 `instrument_defs_`、`non_elec_tradable_defs_` 及按频道隔离的 `FragmentReassembler<StrategyLegDef>`（处理分片 304）；新增 `onInstrumentDef()`、`onTradableInstrumentDef()`、`findInstrumentDef()`、`findNonElectronicTradableInstrument()`，并在 `clearAll()` / `clearChannel()` 中同步清理。 | ~150 行 |
| **3. 业务引擎与回调** `include/lme/business/business_engine.h`、`src/business/business_engine.cpp` | `BusinessCallbacks` 新增 `on_instrument_def(LogicalChannelIndex, const InstrumentDefRecord&)` 与 `on_tradable_instrument_def(LogicalChannelIndex, const TradableInstrumentDefRecord&)`；`handleBusinessMessage()` 的 `switch` 新增 303、304 分支（解码 → 入库 → 回调，不调 `state_tracker_`），并对 350 做显式忽略以免污染 `biz_unhandled_msg_type_total`。 | ~55 行 |
| **3b. （实施扩大）电子盘回调** 同上 | Hong 定 B-1 为 300/301/302/305 也一并落盘，故实际新增回调共 6 个：`on_contract_def` / `on_outright_def` / `on_strategy_def` / `on_price_limits` / `on_instrument_def` / `on_tradable_instrument_def`；300/301/302/305 先补入库再回调。 | 见 §8 |
| **4. 配置结构与解析** `include/lme/config.h`、`src/config_loader.cpp`、`config/lme_receiver*.yaml` | `PersistenceConfig` 新增布尔开关 `instrument_def = true`（`InstrumentDefinition.csv`）与 `tradable_instrument_def = true`（`TradableInstrumentDefinition.csv`），并在 `config_loader.cpp` 的 `Section::Persistence` 解析这两个键；`lme_receiver.yaml` 与 `lme_receiver_testb.yaml` 新增开关及 IOR_RefData 频道与 4 条端点（§2）。 | ~35 行 |
| **5. 异步 CSV 落盘** `include/lme/persistence/file_market_data_sink.h`、`src/persistence/file_market_data_sink.cpp` | `PersistStream` 新增 `InstrumentDef = 6`、`TradableInstrumentDef = 7`，`kPersistStreamCount` 改为 `8`（**原有 0–5 六个流零改动**）；`makeCallbacks()` 绑定两个新回调；新增 `onInstrumentDef()` 与 `onTradableInstrumentDef()` 栈上零分配格式化 CSV 行并入队（用 `pkt_send_time_ns` 推算伦敦交易日目录，见 §5.5）。 | ~160 行 |
| **5b. （实施扩大）电子盘落盘** 同上 | Hong 定 B-1 为 300/301/302/305 也一并落盘，故实际 `PersistStream` 扩至 12 个流（ContractDef = 6、OutrightDef = 7、StrategyDef = 8、PriceLimits = 9、InstrumentDef = 10、TradableInstrumentDef = 11，`kPersistStreamCount = 12`），新增 6 个 CSV 文件；主键去重见 §8。 | 见 §8 |
| **6. 主程序接线** `src/main.cpp:45-46` | **0 行改动**：`main.cpp` 已通过 `LmeReceiver receiver(cfg, sink.makeCallbacks())` 自动传递全部回调，无需修改。 | 0 行 |
| **7. 单元测试扩展** `tests/helpers/packet_builder.h/.cpp`、`tests/test_decode.cpp`、`tests/test_refdata_gate.cpp`、`tests/test_config.cpp`、`tests/test_persistence.cpp` | `packet_builder` 新增 `buildInstrumentDefMsg`（103B）与 `buildTradableInstrumentDefMsg`（含多片分片构造）；`test_decode`：覆盖 303/304 正常解码、Null 哨兵、负行权价/差价、跨消息分片重组及长度截断拒绝；`test_refdata_gate`：验证新增独立 IOR_RefData 在 700 未完成前绝不阻塞绑定 `Core_Futures_RefData` 的 L1/L2/TradeReplay；`test_config`：更新 6→7 频道、20→24 端点断言；`test_persistence`：验证两个新 CSV 的落盘字段、Null 置空、伦敦交易日目录切分。 | ~240 行 |

- **总改动量估算**：共涉及 **10 个业务代码文件 + 2 个 YAML 配置文件 + 6 个测试文件**
  （`main.cpp` 及已有 6 个落盘流代码 0 改动），核心业务代码新增约 **500–550 行**，
  测试代码新增约 **220–260 行**，合计约 **750–800 行**。
- **实际改动量（2026-12-02 实施后，以 git diff 为准）**：23 个文件，**1728 行新增 / 66 行删除**
  （估算偏小的原因：Hong 定 B-1 把电子盘 300/301/302/305 也一并落盘，回调由 2 个增至 6 个、
  新 CSV 文件由 2 个增至 6 个，另含容量扩容与测试扩展）。详见 §8。

### 5.5 码表落盘 CSV 格式建议（严格对齐现有 `FileMarketDataSink` 风格）

- **目录与轮转**：沿用 `<base_dir>/<YYYYMMDD>/`（按 `Europe/London` 法定 GMT/BST 交易日自动切目录；
  由于 303/304 消息体无 `TimeOfEvent`，使用外层 XDP 包头 `pkt_send_time_ns` 传入
  `londonTradingDateYyyymmdd()`）。
- **数值与空值编码**：价格统一存 `int64` 原始定点整数（隐含 6 位小数，列名后缀 `*_1e6`），
  `LegRatio` 存 `uint64` 原始定点整数（隐含 3 位小数，`*_1e3`），`0` 与负数原样输出，
  所有类型 `Null` 哨兵及空格字符统一输出为空字符串 `""`；策略多腿沿用
  `MarketDataTrade.csv` 的 `;` 分隔腿、`:` 分隔腿内字段格式；`303.Name` 内部空格建议替换为
  `_`（去掉首尾空格与逗号）以保持全表无空格约定。
- **建议表头**：
  1. `InstrumentDefinition.csv`（MsgType 303）：
     ```text
     ch_id,channel_name,pkt_send_time,instrument_id,name,contract_code,underlying_instrument_id,expiry_date,strike_price_1e6,option_type,cfi_code,isin
     ```
  2. `TradableInstrumentDefinition.csv`（MsgType 304）：
     ```text
     ch_id,channel_name,pkt_send_time,tradable_instrument_id,instrument_id,trading_venue,business_days_to_expiry,last_trading_date,tick_size_id,contract_code,contract_type,instrument_type,trading_currency,market_code,market_segment_code,product_code,underlying_tradable_instrument_id,settlement_date,expiry_date,option_type,strike_price_1e6,cfi_code,isin,trade_at_reference,price_code,prompt_date_label,prompt_type,option_strike_relative_position,strategy_type_code,strategy_leg_count,legs
     ```
     其中 `legs` 列每腿格式建议
     `leg_number:leg_buy_sell:leg_ratio_1e3:leg_delta_hedge_price_1e6:leg_tradable_instrument_id`，
     多腿以 `;` 连接，Outright 时为空。

- **实际表头（2026-12-02 实施后，以 `file_market_data_sink.cpp:506-586` 的 `headerForStream()` 为准）**：
  上述 303/304 建议表头与实际完全一致；另因 Hong 定 B-1 为电子盘也一并落盘，新增 4 个文件：
  3. `ContractDefinition.csv`（MsgType 300，19 列）：
     ```text
     ch_id,channel_name,pkt_send_time,trading_venue,contract_code,name,contract_type,product_code,underlying_type,underlying_contract_code,trading_currency,settlement_type,settlement_pricing_method,exercise_style,lot_unit,lot_size,lot_size_type,price_type,first_trading_date
     ```
  4. `OutrightDefinition.csv`（MsgType 301，29 列）：
     ```text
     ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,merged_tradable_instrument_id,linked_tradable_instrument_id,product_code,contract_type,trading_currency,contract_code,expiry_date,prompt_type,strike_price_1e6,option_type,exercise_style,prompt_date_label,price_code,isin,cfi_code,market_code,market_segment_code,tick_size_id,lot_size,lot_size_type,last_trading_date,settlement_type,settlement_pricing_method,underlying_type
     ```
  5. `StrategyDefinition.csv`（MsgType 302，24 列）：
     ```text
     ch_id,channel_name,pkt_send_time,trading_venue,tradable_instrument_id,merged_tradable_instrument_id,product_code,contract_type,trading_currency,strategy_type_code,contract_code,exercise_style,price_code,market_code,market_segment_code,tick_size_id,lot_size,lot_size_type,last_trading_date,settlement_type,settlement_pricing_method,underlying_type,strategy_leg_count,legs
     ```
  6. `PriceLimits.csv`（MsgType 305，7 列）：
     ```text
     ch_id,channel_name,pkt_send_time,tradable_instrument_id,upper_price_limit_1e6,lower_price_limit_1e6,transaction_time
     ```

---

## 6. 风险与待 Hong 确认的事项

### 6.1 日内启动能否靠 700 快照补全完整码表？——可以

**结论：完全可以，不会出现“只在 00:30 发一次导致日内启动缺码表”的问题。**

依据：Interface Spec §6.4.1（PDF p.105）明确写明非电子 RFS 快照包含
`A full list of all Instrument Definition (303) messages and any additions made intraday`
以及 `A full list of all Tradable Instrument Definition (304) messages which includes any
modifications or additions made intraday`，且每约 45 秒循环重发整套全量快照（§2.1）。
在默认 `auto_intraday_safe` 模式下，任何时刻日内启动都会先从 700 拉取一轮全量
303 + 304 快照并无缝衔接 200 实时增量（最坏等待 < 2 × 45s = 90s）。

异常兜底：303/304 仅覆盖非电子盘（Ring / Inter Office）可交易工具与跨场所 Instrument；
若极端情况下 700 组播网络未通，可排查交换机 IGMP / PIM-SM RP
（`193.93.83.224 /.225`）恢复。注意 SFTP 上的 `TIData_E_*.xml` 仅含电子盘 EL 品种，
**不含** Ring/IO 的 304 及期权/TAPO，**不能替代 700**。

### 6.2 304 中 `RemainingRecords` 与 `RecordCount` 的精确语义

依据：Interface Spec §5.1.2（PDF p.66–67）与 Developer Guide v1.1 §5.3（PDF p.12）：

- `StrategyLegCount (Uint32)`：该策略可交易工具的**总腿数**（Outright 时为 `0`）。
- `RecordCount (Uint16)`：**当前这一条 304 消息内实际携带的腿记录条数**，直接决定本条消息
字节长度 `MsgSize = 138 + 29 * RecordCount`。
- `RemainingRecords (Uint16)`：**包含本条消息在内**尚待发布的剩余腿记录总数，随分片递减；
当 **`RemainingRecords == RecordCount`** 时表示这是该策略的**最后一片**
（例如 60 条腿分两片发：第 1 片 `RemainingRecords=60, RecordCount=46`，
第 2 片 `RemainingRecords=14, RecordCount=14`；单片能装下时如 2 条腿 Carry：
`RemainingRecords=2, RecordCount=2, StrategyLegCount=2`；Outright 时三者全为 `0`）。
- 现有 `decode.h:359` 的 `FragmentReassembler` 已精确按此状态机实现
（`test_decode.cpp:181-193` 验证过），304 解码可直接复用。

### 6.3 重点确认：下游真正要的是电子盘码表还是非电子盘码表？

现有已落盘的 `TopOfBook.csv (321)`、`AggBook.csv (322)`、`MarketDataTrade.csv (341)`、
`InstrumentState.csv (312)`、`IndicativeOpen.csv (320)`、`EodStats.csv (351)` 里的
`TradableInstrumentID` **全部是电子盘（`TradingVenue = EL`）ID**。

电子盘 EL 的 `TradableInstrumentID` 定义在 **301 (OutrightDef) / 302 (StrategyDef)**，
承载于**已订阅**的 `Core_Futures_RefData 115/615` 与 `Growth_Futures_RefData 135/635`，
目前已入内存 `RefDataStore`，但**未落盘 CSV**。

而本次的 `IOR_RefData (200/700)` 发出的 **304 仅包含 RK (Ring) 和 IO (Inter Office) 的
`TradableInstrumentID`，不包含电子盘 EL 的 `TradableInstrumentID`**
（电子盘 301 只能通过 `(ContractCode, ExpiryDate, ISIN)` 关联到 303 的 `InstrumentID`
及其 40 字符 `Name`）。

**请 Hong 确认**：本次落盘是**只落 303 + 304**，还是把已解码在内存里的电子盘
**300 / 301 / 302 / 305 也一并落盘成 CSV**（强烈建议顺手一起落盘，否则电子盘行情 CSV
依然没有本地同目录的 EL `TradableInstrumentID` 字典表）？

### 6.4 容量水位风险：700 快照全量条数 vs 缓冲区 / SPSC 队列容量（未确认，需实盘核实）

`IOR_RefData (700)` 单轮全量快照涵盖 Core + Growth 全部期货交割日、全部期权/TAPO 行权价
（303）以及 Ring + Inter Office 全部单腿与预定义 Carry（304）。目前**无实盘抓包，
单轮 700 快照总条数与总字节数“未确认”**。现有代码中存在三级容量上限：

- `RfsSynchronizer` 快照缓冲：`include/lme/recovery/rfs_synchronizer.h:47-48` 硬编码
`kDefaultSnapshotArenaBytes = 16 MB`、`kDefaultMaxSnapshotMsgs = 131,072`
（一旦超出，每轮 700 都会 `abortCurrentRound`，永远无法 ready）；
- Layer 2 → Layer 3 队列：`include/lme/spsc_queue.h:16`
`kDefaultLayerQueueCapacity = 65,536`（`commitHeldSnapshotAndCutover` 会在单次紧密循环内
瞬间把整轮快照全部 `tryPush` 进队列，若单轮快照 > 65,536 条且消费端来不及排空，
满溢将直接丢包并计入 `arb_queue_drops_total`）；
- 落盘队列：`lme_receiver.yaml:29` `persistence.queue_capacity = 65536`
（满溢直接丢弃，计入 `persistence_queue_drops_total`）。

**建议**：改代码时将 `RfsSynchronizer` 默认容量扩至 `32 MB / 262,144` 条
（虚拟内存按需缺页分配，不占空闲物理内存），并将 `kDefaultLayerQueueCapacity` 与
`persistence.queue_capacity` 提升至 `131072` 或 `262144`。是否扩容由 Hong 定，
见 checklist B-3。

### 6.5 规范自相矛盾项：304 偏移 122 `OptionStrikeRelativePosition` 的编码（未确认）

Interface Spec §5.1.2（PDF p.66）将该字段 `Format` 标为 **`Uint32`**，但 `Description`
写明 `ATM Strike = 0, ITM relative positions are positive, OTM positions are negative`
且期货/策略/日内新建行权价为 **`NULL`**。

按 Interface Spec §3.1.1（`decode.h:38-42`），`Uint32` 的 Null 是 `0xFFFFFFFF`
（即有符号 `-1`，恰好与 OTM 第 1 档 `-1` 冲突！），而 `Int32` 的 Null 是 `0x80000000`
（`-2147483648`）。**LME 实盘二进制流对该字段究竟发 `0x80000000`（实为 `Int32`，规范笔误
写成 `Uint32`）还是 `0xFFFFFFFF`，从现有离线文档无法确认（标注为“未确认”）**，
需上线测试环境/实盘抓包核验。解码时建议保留原始 `uint32_t` 位模式，若按 `int32_t` 解释
则先同时判 `0x80000000` 或结合 `ContractType!= 'O'` 置空。

### 6.6 落盘去重策略（待 Hong 确认）

启动首轮 700 快照会吐出全量 303/304；若日内因网络闪断触发单频道 700 RFS 重建
（或进程日内重启以 `"ab"` 追加打开当日 CSV），700 会再次重放全量数万条 303/304。
需与 Hong 确认：落盘 sink 是**按当日主键（`InstrumentID` / `TradableInstrumentID`）
做内存幂等去重（仅首次或字段变更时写盘）**，还是**原样按事件流追加**？
见 checklist B-5。

### 6.7 其他耦合风险（见 §4.4，不重复）

- Ch-ID 200 日内单独发 Sequence Reset (100) 或晚于电子盘 > 5 秒发 100 时，
会触发全市场 RFS 重同步（实盘行为未确认，需上线后观察）。
- 组播组未放通就启用配置时，只刷 P0 告警日志，不阻塞电子盘收数；链路未确认前建议
`enabled: false` 先行。

---

## 7. 待确认 Checklist（Hong 逐项打勾后再动手）

### A. 已从规范与代码独立核实确认项

- [x] **303 / 304 身份**：确认为 MsgType（303 = Instrument Definition，304 = Tradable Instrument Definition），非 Ch-ID（Interface Spec §3.3 p.20、§5.1 p.61–62）。
- [x] **消息长度公式**：303 固定 103 字节；304 单条消息总长为 **138 + 29 × RecordCount** 字节（已纠偏初步结论中的 StrategyLegCount，依据 Interface Spec §5.1.2 p.67 与 v4.10 变更记录 p.165）。
- [x] **IOR_RefData 生产 v4 四元组**：实时 Ch-ID 200（A 224.0.240.83 / B 224.0.241.83）、刷新 Ch-ID 700（A 224.0.240.84 / B 224.0.241.84）、端口 UDP 61000、Product Group C1,C2,C3,G1,G2,G3（Connectivity Guide v5.4 原文 §4.4 p.16–19；Market Test B §6.4.2 p.27–28 为 224.0.230.83/.84、224.0.231.83/.84，端口 51000）。
- [x] **700 快照全量覆盖、消息顺序与周期**：每约 45 秒重发全量 303（含盘中新增）→ 全量 304（含盘中修改/新增）→ 350，以 Refresh Complete (203) 结束；日内晚启动可直接靠 700 补全完整码表（Interface Spec §2.1 p.12、§6.4.1–§6.4.2 p.105–107、Appendix D p.153）。
- [x] **现有代码路径**：decode、RefDataStore、BusinessCallbacks、FileMarketDataSink 均无 303/304 实现；收到后经 `BusinessEngine::handleBusinessMessage` default 分支递增 `biz_unhandled_msg_type_total` 后静默丢弃（`business_engine.cpp:423-436`）。
- [x] **RefData 门控隔离性**：RecoveryCoordinator 按 `depends_on_ref_idx` 逐频道独立门控；新增 `depends_on_ref: ""` 的 IOR_RefData **不影响**绑定 Core_Futures_RefData 的 L1 / L2 / TradeReplay 放行（`recovery_coordinator.cpp:190-205`）。
- [x] **ID 命名空间关系**：303.InstrumentID 与 TradableInstrumentID 不同命名空间，必须分表；304.TradableInstrumentID (RK/IO) 与电子盘 301/302.TradableInstrumentID (EL) 同一全局命名空间且跨场所唯一不重用（Market Data Guide to Reference Data §1.5 p.12），但为避免污染电子盘 MarketStateTracker，RefDataStore 应分容器存储。

### B. 未确认事实与待 Hong 决策确认项（标注“未确认”项绝不猜测）

> 以下 7 项 Hong 已于 2026-12-02 20:22 全部定完（B-7 为上线后观察项），实施按此执行，见 §8。

- [x] **B-1落盘范围**：~~本次仅落盘非电子盘 IOR_RefData 的 303 / 304，还是将已订阅解码在内存中的**电子盘 115 / 135 码表（300 / 301 / 302 / 305）也一并落盘 CSV**？~~ **已定：303/304 + 电子盘 300/301/302/305 全部落盘**（共 6 个新 CSV 文件）。（提醒：321 / 322 订单簿中的 EL TradableInstrumentID 来自 301 / 302，不在 304 中。）
- [x] **B-2生产环境交换机/防火墙是否已放通并路由 IOR_RefData 组播组**（224.0.240.83/.84、224.0.241.83/.84:61000）：~~在未确认链路有包前，若先上配置可将 `enabled` 暂置 `false`，避免触发 `CHANNEL_BLACKOUT` / `RFS sync timeout` P0 告警。~~ **已定：链路已开通**，4 条 endpoint 直接 `enabled: true`。
- [x] **B-3Ch-ID 700 单轮全量快照的实际消息总条数与总字节数**：现有文档未给出 700 快照体量上限，需确认是否可能超过 65,536 条（SPSC 队列默认容量）或 16 MB / 131,072 条（RfsSynchronizer 默认上限）；建议改代码时同步扩容至 262,144 条 / 32 MB（是否扩容由 Hong 定）。 **已定：扩容**，RFS 缓冲 16MB → 32MB、上限 131,072 → 262,144 条；另 `arb_to_biz_queue_` 默认容量亦扩至 262,144（`spsc_queue.h:19`、`receiver.cpp:23`），`rx_to_arb_queue_` 与 `persistence.queue_capacity` 保持 65,536 不变。
- [x] **B-4304 偏移 122 `OptionStrikeRelativePosition` 的实盘二进制编码**：规范表写 Uint32 但描述含负数 OTM 与 NULL，实盘发 `0x80000000`（Int32 Null）还是 `0xFFFFFFFF`（Uint32 Null）未确认。 **已定：先按 uint32 处理**。
- [x] **B-5码表 CSV 去重与格式细节**：① 日内 RFS 重同步或进程重启时，同一交易日内相同 `InstrumentID / TradableInstrumentID` 是否按主键去重只写一次（仅新增/变更时追加）？② 拆分为 `InstrumentDefinition.csv` + `TradableInstrumentDefinition.csv` 两个文件及 §5.5 的表头、`303.Name` 空格转 `_` 规则是否认可？③ 同频道附带的 MsgType 350 (Order Statistics Intraday) 本期是否明确忽略不落盘？ **已定：① 按主键去重**（同一交易日同一主键只写第一次，内容变了才追加；300 主键取 `contract_code`，303 取 `instrument_id`，301/302/304/305 取 `tradable_instrument_id`）；**② 认可**，文件扩至 6 个（300/301/302/305 各一），表头见 §5.5 实际表头；**③ 350 明确不落盘**（仅加常量并显式跳过，`business_engine.cpp:273` 直接 return，不计入 `biz_unhandled_msg_type_total`）。
- [x] **B-6实施步骤**：~~是否分两步走——第一步只加 YAML 订阅（零代码改动）验证 200/700 链路、RFS 快照与 RefData 门控就绪（用 `biz_unhandled_msg_type_total` 计数验证 303/304 确实在到达）；第二步再按 §5.4 改代码做解码入库落盘？还是两步并作一步直接上？~~ **已定：一步到位**，订阅 + 落盘一起上。
- [x] **B-7Ch-ID 200 日内是否会单独发 Sequence Reset (100)**：若会且晚于电子盘 > 5 秒，将触发全市场 RFS 重同步（§4.4 第 1 项）。上线后观察确认，或接受该行为。 **已定：上线后观察**，本次不改代码预防。

---

## 8. 实施结果（2026-12-02，已与代码对齐）

实施模型：agy `gemini-4-carbon-medium`，原始输出见 `agy-iorefdata-impl.log`。以下内容逐项对代码核对过，与实施前 §5.4/§5.5 的估算/建议不一致处以本节为准。

### 8.1 改动总览

- **23 个文件，1728 行新增 / 66 行删除**（`git diff --stat`，相对 `HEAD aa11f97`）。
- 未动：`DESIGN.md` / `SUMMARY.md`；现有 6 个落盘流（TopOfBook/AggBook/Trade/InstrumentState/IndicativeOpen/EodStats）零改动；`src/main.cpp` 零改动（回调经 `sink.makeCallbacks()` 自动传递）。

| 模块 | 文件 | 实际改动 |
|---|---|---|
| 配置 | `config/lme_receiver.yaml`、`config/lme_receiver_testb.yaml` | 新增逻辑频道 `IOR_RefData` + 4 条 endpoint（生产：200 A 224.0.240.83 / B 224.0.241.83，700 A 224.0.240.84 / B 224.0.241.84:61000；Test B：224.0.230.83/.84、224.0.231.83/.84:51000），`enabled: true`；新增 6 个码表落盘开关；频道数 6→7、端点数 20→24 |
| 配置结构与解析 | `include/lme/config.h`、`src/config_loader.cpp` | `PersistenceConfig` 新增 6 个码表开关（默认全开）并解析 |
| 解码层 | `include/lme/business/decode.h`、`src/business/decode.cpp` | 新增 303/304/350 常量；`InstrumentDefMsg`（103B）、`TradableInstrumentDefMsg`（138 + 29×RecordCount 校验，偏移 122 按 uint32）；350 仅常量，未解码 |
| 参考数据仓库 | `include/lme/business/ref_data_store.h`、`src/business/ref_data_store.cpp` | 303/304 独立容器（`instrument_defs_`、`non_elec_tradable_defs_`，按频道隔离的 304 分片重组器）；`clearAll` / `clearChannel` 同步清理 |
| 业务引擎与回调 | `include/lme/business/business_engine.h`、`src/business/business_engine.cpp` | 新增 6 个回调（`on_contract_def` / `on_outright_def` / `on_strategy_def` / `on_price_limits` / `on_instrument_def` / `on_tradable_instrument_def`）；300/301/302/305 补入库后回调；303/304 解码→入库→回调；350 在 `business_engine.cpp:273` 显式 return 忽略 |
| 异步 CSV 落盘 | `include/lme/persistence/file_market_data_sink.h`、`src/persistence/file_market_data_sink.cpp` | `PersistStream` 扩至 12 个流（ContractDef = 6、OutrightDef = 7、StrategyDef = 8、PriceLimits = 9、InstrumentDef = 10、TradableInstrumentDef = 11，`kPersistStreamCount = 12`）；6 个新 CSV 流 + 主键去重 |
| 容量扩容 | `include/lme/recovery/rfs_synchronizer.h`、`include/lme/spsc_queue.h`、`include/lme/receiver.h`、`src/receiver.cpp` | `kDefaultSnapshotArenaBytes` 16MB → 32MB，`kDefaultMaxSnapshotMsgs` 131,072 → 262,144；新增 `kDefaultArbToBizQueueCapacity = 262144`，`arb_to_biz_queue_` 取新容量；`rx_to_arb_queue_` 与 `persistence.queue_capacity` 保持 65,536 不变 |
| 测试 | `tests/helpers/packet_builder.{h,cpp}`、`tests/test_decode.cpp`、`tests/test_refdata_gate.cpp`、`tests/test_persistence.cpp`、`tests/test_config.cpp` | 新增 303/304 解码、分片重组、容器隔离、门控独立性、CSV/去重测试；配置断言改为 7 频道 / 24 端点 |
| 文档 | `README.md` | 补码表落盘说明（表头、去重规则、开关） |

### 8.2 主键去重落实位置

- `include/lme/persistence/file_market_data_sink.h:115`：`StreamFileState::ref_dedup`（每流独立的当日“主键 → 业务字段串”哈希表）；`:138` 为 `dedup_skipped_count_` 计数。
- `src/persistence/file_market_data_sink.cpp:285`：`extractRefDataKeyAndPayload()`（剥离前 3 列，取主键：300 取 `contract_code`、303 取 `instrument_id`、301/302/304/305 取 `tradable_instrument_id`，取完整业务列串比对）；`:334` 判重调用点。
- `src/persistence/file_market_data_sink.cpp:1099`：跨伦敦交易日切换时清空旧日去重表；`:1115`：当日文件已存在时从磁盘预热（日内重启不重复写）；`:1160`：写盘线程判重——同日同主键内容不变跳过并计数，首次或内容变化才追加写并更新状态。

### 8.3 验证结果（Muse 独立复核，非仅采信 agy 自述）

- 全新构建目录干净构建（Release，`-Wall -Wextra -Wpedantic`）：**成功，0 警告 / 0 错误**。
- `ctest`：**16/16 全部通过**，含 `check_no_hardcoded_multicast`（组播地址只在 YAML 中）。
- 抽查通过：`decode.cpp` / `file_market_data_sink.cpp` 中无 `double` / `float`（价格全为 int64 原值）；`git log` 实施前仍为 `aa11f97`，无提前提交。

---

## 附录：核实所用资料

- 规范原文抽取：`~/workspace/knowledge/lme/source-text/LMEsource_Client_Interface_Specification_v4_13.txt`
（Interface Spec v4.13，2024-10-30）、`LME_Systems_Connectivity_Guide_v5.4.txt`
（Connectivity Guide v5.4）、`Market_Data_Guide_for_Ref_Data.txt`（v1.00，2024-12-19）。
- 中文笔记：`~/workspace/knowledge/lme/02-lmesource-interface-spec.md`、
`03-connectivity-guide.md`、`05-market-data-ref-data.md`。
- 原始 PDF：`~/workspace/user/files/LMEsource_Client_Interface_Specification_v4_13.pdf`、
`LME_Systems_Connectivity_Guide_v5.4.pdf`、`Market_Data_Guide_for_Ref_Data.pdf`。
- 代码基线：`~/workspace/lme-receiver/`，HEAD `aa11f97`；配置文件
`config/lme_receiver.yaml`、`config/lme_receiver_testb.yaml`。
- agy 原始输出：`~/workspace/lme-receiver/agy-iorefdata-plan.log`
（agy `gemini-4-carbon-medium --dangerously-skip-permissions -p`，只读梳理，约 15 分钟）。
