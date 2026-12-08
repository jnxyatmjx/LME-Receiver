# LME 接收服务新增 6 个逻辑频道（L3 / IntradayStats / IOR / PRM）异步落盘设计方案

> 状态：**设计方案（待 Hong 审阅确认后一步实施，当前未改任何代码或配置）**
> 核实基线：`~/workspace/lme-receiver/`，`HEAD cf9660b`（6 个新逻辑频道、共 13 频道 / 48 端点已写入 `config/lme_receiver.yaml` 与 `config/lme_receiver_testb.yaml`，但业务层解码与落盘尚未实现）。
> 协议依据：`LMEsource Client Interface Specification v4.13`（源文本 `LMEsource_Client_Interface_Specification_v4_13.txt` 及中文笔记 `02-lmesource-interface-spec.md`）、`LMEsource v4 Developer Guide v1.1`（`01-lmesource-developer-guide.md`）、`Market Data Guide to Reference Data v1.00`（`05-market-data-ref-data.md`）。
> 格式先例：对齐 `IOR_REFDATA_PLAN.md`（中文叙述，英文术语、字段名、消息类型、枚举值、数值保留原文）。

---

## 0. 已定边界与频道 / MsgType 最终分类（Owner Decisions）

以下 7 项决策由 Owner 已定，本方案严格作为约束执行、不重议：

1. **范围**：覆盖新增的全部 6 个逻辑频道及其承载的全部 MsgType。
2. **文件布局**：**每频道一个 CSV 文件（新增 6 个 CSV 文件）**，不按 MsgType 拆文件；单文件内承载异构 MsgType。
3. **State-like 消息去重**：按主键做当日内存幂等去重（首次到达落盘；同一伦敦交易日内仅当业务字段内容变化时追加写，复用 `IOR_REFDATA_PLAN.md` B-5 的参考数据去重机制）。
4. **Event-like 消息不去重**：每条事件原样追加落盘。
5. **已处理 MsgType 跨新频道到达**：`113/613` 上的 `320 / 311 / 312` 与 `205/705` 上的 `341` 照常落盘，通过 `ch_id` / `channel_name` 列区分来源频道；`341` 保持现有五元组去重。
6. **容量核算**：定量核算 RFS 快照缓冲、`arb_to_biz_queue_` 与 `persistence.queue_capacity`，必要时扩容。
7. **实施节奏**：单步一次性实施（不分阶段）。

### 0.1 频道与 MsgType 分类总表

| 逻辑频道名 | 实时 / 刷新 Ch-ID | Product Group / 依赖 | 对应新 CSV 文件（`PersistStream`） | 本频道专属 MsgType 与性质 | 已在别处处理的共享 MsgType | 代码现状 |
|---|---|---|---|---|---|---|
| `Core_FuturesL3_OrderbyOrder` | `113 / 613` | `C3` / `Core_Futures_RefData` (`book_level: L3`) | `FuturesL3OrderByOrder.csv` (`12`) | **Event-like**：`323` Order Add、`324` Order Amend、`325` Order Cancel、`326` Order Executed、`327` Order Book Clear | `320` Indicative Opening Price、`311` Market State - Contract、`312` Market State - Instrument（另 `613` RFS 含 `329` Quote Request，已显式忽略） | `323–326` 仅预留未注册的 `custom_book_builders_` 插件钩子后落入 `biz_unhandled_msg_type_total`；`327` 已解码清 L1/L2 簿但未落盘 |
| `Core_Futures_IntradayStats` | `116 / 616` | `C2,C3` / `Core_Futures_RefData` | `FuturesIntradayStats.csv` (`13`) | **State-like**：`352` Trade Statistics - Intraday | 无 | `decode.h` 已有常量 `352`，无结构体/解码/分支，计入 unhandled |
| `Core_IOR_StatusOrdersTrade` | `205 / 705` | `C2,C3` / `IOR_RefData` | `IorStatusOrdersTrade.csv` (`14`) | **Event-like**：`310` Market State - Product、`328` Market Data Order、`340` Indicative Trade Price | `341` Market Data Trade（五元组去重 + 分片重组 -> `MarketDataTrade.csv`） | `310/328/340` 无常量与处理器，计入 unhandled；`341` 已走通用分支落 `MarketDataTrade.csv` |
| `Core_PRM_RefPrices` | `207 / 707` | `C2,C3` / `IOR_RefData` | `PrmRefPrices.csv` (`15`) | **State-like**：`401` Reference Price、`402` Reference Forward Curve Price、`403` Reference FX Rate、`404` Reference Volatility Price、`405` Reference Auction Price | 无 | `401–405` 无常量与处理器，计入 unhandled |
| `Core_PRM_DailySummaryPositions` | `208 / 708` | `C2,C3` / `IOR_RefData` | `PrmDailySummaryPositions.csv` (`16`) | **State-like**：`420` Open Interest、`421` Open Interest Band、`422` Position Band、`423` Warrant Band、`424` Trading Volume | 无 | `420–424` 无常量与处理器，计入 unhandled |
| `Core_PRM_DailySummaryWarrants` | `209 / 709` | `C2,C3` / `IOR_RefData` | `PrmDailySummaryWarrants.csv` (`17`) | **State-like**：`426` Warehouse Stock Movement | 无 | `426` 无常量与处理器，计入 unhandled |

---

## 1. 逐 MsgType 协议二进制布局核实（Interface Spec v4.13）

所有多字节整数均为 **Little-Endian**；字符串为左对齐、空格（`0x20`）右填充 ASCII；定点数除 `LegRatio`（`1e3`）外，所有价格、汇率、Delta、波动率、期权费、仓单/持仓百分比均为 **6 位隐含小数（`1e6`）**。各整数类型的二进制补码 `Null` 哨兵遵循 §3.1.1（`Int8=0x80`、`Int16=0x8000`、`Int32=0x80000000`、`Int64=0x8000000000000000`、`Uint8=0xFF`、`Uint16=0xFFFF`、`Uint32=0xFFFFFFFF`、`Uint64=0xFFFFFFFFFFFFFFFF`；**`0` 与负数均为合法业务值，严禁当 `Null`**）。

> `327`（固定 22B，`decode.h:335`）、`311`（固定 46B，`decode.h:255`）、`312`（固定 44B，`decode.h:267`）、`320`（固定 44B，`decode.h:280`）、`341`（`63 + 21 * RecordCount`，`decode.h:354`）已在现有解码层实现并核实无误，下表列出全部需新增解码（及 `327` 复核）的 19 个新落盘 MsgType。

### 1.1 `Core_FuturesL3_OrderbyOrder (113/613)` — MsgType 323 / 324 / 325 / 326 / 327

#### (1) `323 Order Add` — 固定 **72 字节**（§4.3.3，PDF p.49，源文本 L2516–2595）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `72` |
| 2 | `MsgType` | `Uint16` | 2 | `323` |
| 4 | `TradingVenue` | `String` | 2 | `EL` |
| 6 | `TimeOfEvent` | `Uint64` | 8 | 入簿时间（UTC ns）；GTC/GTD 重载单为开盘 uncrossing 时间 |
| 14 | `T1` | `Uint64` | 8 | 网关请求时间；GTC/GTD 重载、Stop loss、Speedbump 及 **613 RFS 快照**为 `NULL` |
| 22 | `T2` | `Uint64` | 8 | 撮合捕获请求时间；同上为 `NULL` |
| 30 | `T3` | `Uint64` ⚠️ | 8 | 发布至 LMEsource 时间；同上为 `NULL`（⚠️ 源文本印为 `Unit64`，实为 `Uint64` 排版笔误） |
| 38 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID |
| 46 | `OrderID` | `Uint64` | 8 | LMEselect Order ID |
| 54 | `BuySell` | `String` | 1 | `'B'` = Buy, `'S'` = Sell |
| 55 | `Volume` | `Uint32` | 4 | 订单数量 |
| 59 | `Price` | `Int64` | 8 | 订单价格（`1e6`） |
| 67 | `OrderBookPosition` | `Uint32` | 4 | 同侧价格-时间优先相对排名（1 起）；**613 RFS 快照中不填充（`NULL = 0xFFFFFFFF`）**（§6.4.1 L5608） |
| 71 | `Filler` | `String` | 1 | 填充字节，跳过 |

#### (2) `324 Order Amend` — 固定 **72 字节**（§4.3.4，PDF p.50，源文本 L2598–2664）

与 `323` **字节偏移与字段类型 100% 相同**（`MsgType = 324`；offset 30 `T3` 同样印为 `Unit64` -> `Uint64`；offset 55 `Volume` 为修改后的绝对剩余量；`613` 刷新流不发 `324`）。解码可共用 `L3OrderMsg` 布局结构体，按 `expected_type` 区分 `323` / `324`。

#### (3) `325 Order Cancel` — 固定 **56 字节**（§4.3.5，PDF p.51，源文本 L2667–2719）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `56` |
| 2 | `MsgType` | `Uint16` | 2 | `325` |
| 4 | `TradingVenue` | `String` | 2 | `EL` |
| 6 | `TimeOfEvent` | `Uint64` | 8 | 撤单事件时间 |
| 14 | `T1` | `Uint64` | 8 | 网关请求时间；批量撤单 / Trade Halt 为 `NULL` |
| 22 | `T2` | `Uint64` | 8 | 捕获时间；同上为 `NULL` |
| 30 | `T3` | `Uint64` ⚠️ | 8 | LMEselect 撤单时间（⚠️ 源文本印为 `Unit64` -> `Uint64`） |
| 38 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID |
| 46 | `OrderID` | `Uint64` | 8 | 被撤订单 ID |
| 54 | `BuySell` | `String` | 1 | `'B'` / `'S'` |
| 55 | `Filler` | `String` | 1 | 填充字节 |

#### (4) `326 Order Executed` — 变长 **`57 + 29 * StrategyLegCount` 字节**（§4.3.6，PDF p.52–53，源文本 L2722–2834）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `57 + 29 * StrategyLegCount` |
| 2 | `MsgType` | `Uint16` | 2 | `326` |
| 4 | `TradingVenue` | `String` | 2 | `EL` |
| 6 | `TimeOfEvent` | `Uint64` | 8 | 撮合成交时间 |
| 14 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID |
| 22 | `Price` | `Int64` | 8 | 成交价（`1e6`） |
| 30 | `Volume` | `Uint32` | 4 | 成交量 |
| 34 | `OrderID` | `Uint64` | 8 | 订单 ID；此前未发布的主动单与 resting implied 单撮合或 uncrossing 时为 `NULL` |
| 42 | `MatchID` | `Uint64` | 8 | 撮合标识 |
| 50 | `TradeCancelFlag` | `Uint8` | 1 | `0` = False, `1` = True |
| 51 | `SubTypeOfTrade` | `Uint8` ⚠️ | 1 | `1`/`2`/`7`/`8`（⚠️ 源文本印为 `UiInt8` -> `Uint8`） |
| 52 | `TradeBuySell` | `String` | 1 | `'B'` / `'S'` |
| 53 | `StrategyLegCount` | `Uint32` | 4 | 策略腿数（无分片字段，单包上限 `(1484 - 57) / 29 = 49` 腿） |
| `57 + 29*i + 0` | `LegTradableInstrumentID` | `Uint64` | 8 | 腿可交易工具 ID |
| `57 + 29*i + 8` | `LegBuySell` | `String` | 1 | `'B'` / `'S'` |
| `57 + 29*i + 9` | `LegPrice` | `Int64` | 8 | 腿成交价（`1e6`） |
| `57 + 29*i + 17` | `LegVolume` | `Uint32` | 4 | 腿成交量 |
| `57 + 29*i + 21` | `LegMatchID` | `Uint64` | 8 | 腿 Match ID |

#### (5) `327 Order Book Clear` — 固定 **22 字节**（§4.3.7，已实现于 `decode.h:335`）

偏移：`0:MsgSize(2)`, `2:MsgType(2)`, `4:TradingVenue(2)`, `6:TimeOfEvent(8)`, `14:TradableInstrumentID(8)`。

---

### 1.2 `Core_Futures_IntradayStats (116/616)` — MsgType 352

#### `352 Trade Statistics - Intraday` — 固定 **46 字节**（§4.4.2，PDF p.58，源文本 L3059–3116）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `46` |
| 2 | `MsgType` | `Uint16` | 2 | `352` |
| 4 | `TradingVenue` | `String` | 2 | `EL` |
| 6 | `TimeOfEvent` | `Uint64` | 8 | 统计计算时间 |
| 14 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID |
| 22 | `OpenPrice` | `Int64` | 8 | 当日开盘价（`1e6`，无成交时为 `NULL`） |
| 30 | `TradeHigh` | `Int64` | 8 | 当日最高价（`1e6`，可为 `NULL`） |
| 38 | `TradeLow` | `Int64` | 8 | 当日最低价（`1e6`，可为 `NULL`） |

---

### 1.3 `Core_IOR_StatusOrdersTrade (205/705)` — MsgType 310 / 328 / 340

#### (1) `310 Market State - Product` — 固定 **19 字节**（§5.2.1，PDF p.67，源文本 L3542–3585）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `19` |
| 2 | `MsgType` | `Uint16` | 2 | `310` |
| 4 | `TradingVenue` | `String` | 2 | `RK` |
| 6 | `TimeofEvent` | `Uint64` | 8 | 事件时间（源文本大小写为 `TimeofEvent`，代码统一命名为 `time_of_event`） |
| 14 | `ProductCode` | `String` | 2 | 金属代码，如 `AA`, `AH`, `CA` |
| 16 | `TradingState` | `Uint8` | 1 | `2` = Open, `4` = Close |
| 17 | `RingSession` | `String` | 2 | `R1`/`R2`/`R3`/`K1`/`K2` |

#### (2) `328 Market Data Order` — 变长 **`49 + 13 * RecordCount` 字节**（§5.3.1，PDF p.68–70，源文本 L3591–3715）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `49 + 13 * RecordCount`（v4.10 明确单包长度由 `RecordCount` 决定，非 `StrategyLegCount`） |
| 2 | `MsgType` | `Uint16` | 2 | `328` |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 交易发生时间 |
| 12 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID（对应 `304`） |
| 20 | `TradingVenue` | `String` | 2 | `IO` / `RK` |
| 22 | `RingSession` | `String` | 2 | `R1..R3`, `K1..K2`, `C1..C3`, `D1..D2`，不适用为空格 |
| 24 | `CancellationReason` | `String` | 2 | `WD` = Withdrawn, `DL` = Deleted，正常报价为空格 |
| 26 | `ProductCode` | `String` | 2 | 产品代码 |
| 28 | `BuySell` | `String` | 1 | `'B'` / `'S'` |
| 29 | `Price` | `Int64` | 8 | 订单价格（`1e6`；LMEsmart 策略单可为 `NULL`） |
| 37 | `Volume` | `Uint32` | 4 | 订单数量（LMEsmart 策略单可为 `NULL`） |
| 41 | `RemainingRecords` | `Uint16` | 2 | 含本包剩余腿记录数（`RemainingRecords == RecordCount` 为末片；Outright 为 `0`） |
| 43 | `RecordCount` | `Uint16` | 2 | 本消息内携带的腿记录数（单包上限 `(1484 - 49) / 13 = 110`） |
| 45 | `StrategyLegCount` | `Uint32` | 4 | 策略总腿数 |
| `49 + 13*i + 0` | `LegBuySell` | `String` | 1 | `'B'` / `'S'` |
| `49 + 13*i + 1` | `LegPrice` | `Int64` | 8 | 腿价格（`1e6`） |
| `49 + 13*i + 9` | `LegVolume` | `Uint32` | 4 | 腿数量 |

#### (3) `340 Indicative Trade Price` — 固定 **33 字节**（§5.3.2，PDF p.70–71，源文本 L3717–3767）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `33` |
| 2 | `MsgType` | `Uint16` | 2 | `340` |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 发生时间 |
| 12 | `TradableInstrumentID` | `Uint64` | 8 | 可交易工具 ID |
| 20 | `TradingVenue` | `String` | 2 | `RK` |
| 22 | `RingSession` | `String` | 2 | `R1..R3`, `K1..K2` |
| 24 | `IndicativePriceType` | `Uint8` | 1 | `0` = Indicative trade price, `1` = Deleted |
| 25 | `IndicativeTradePrice` | `Int64` | 8 | 指示性成交价（`1e6`） |

---

### 1.4 `Core_PRM_RefPrices (207/707)` — MsgType 401 / 402 / 403 / 404 / 405

#### (1) `401 Reference Price` — 规范正文固定 **98 字节**（⚠️ 附录 E 示例印为 `102`，见注记；§5.4.1，PDF p.74–76，源文本 L3940–4041）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | 正文表 `Total length = 98`（⚠️ Appendix E §13.1–13.7 示例在偏移 `0..90` 完全相同的情况下将 `MsgSize` 印为 `102`，多出 4B 未说明，疑为 v4.08 删字段遗留笔误或隐藏 4B Filler，见 §8 Q1） |
| 2 | `MsgType` | `Uint16` | 2 | `401` |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 价格确立时间 |
| 12 | `Category` | `String` | 1 | `'I'` = Instrument, `'P'` = Product |
| 13 | `PriceType` | `String` | 32 | `Official` / `Settlement` / `Closing` / `Index` |
| 45 | `PriceStatus` | `String` | 12 | `Indicative` / `Provisional` / `Final` / `ReFinalised` |
| 57 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 61 | `InstrumentID` | `Uint64` | 8 | 关联 `303`；`PriceType = Index` 时为 `NULL` |
| 69 | `ProductCode` | `String` | 2 | 金属代码 |
| 71 | `CurrencyCode` | `String` | 3 | ISO 4217（`USD`/`GBP`/`EUR`/`JPY`） |
| 74 | `Bid` | `Int64` | 8 | 参考买价（`1e6`；仅 `Official` 填充，其余 `NULL`） |
| 82 | `Price` | `Int64` | 8 | 参考价（`1e6`；`Official` 为 `NULL`） |
| 90 | `Ask` | `Int64` | 8 | 参考卖价（`1e6`；仅 `Official` 填充，其余 `NULL`） |

#### (2) `402 Reference Forward Curve Price` — 变长 **`37 + 28 * RecordCount` 字节**（§5.4.2，PDF p.79–80，源文本 L4128–4207）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `37 + 28 * RecordCount`（⚠️ 表尾注 `no = value of NumPrices`，实指 v4.08 统一改名后的 `RecordCount`） |
| 2 | `MsgType` | `Uint16` | 2 | `402` |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 价格确立时间 |
| 12 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 16 | `ProductCode` | `String` | 2 | 金属代码 |
| 18 | `PriceStatus` | `String` | 12 | `Indicative` / `Provisional` / `Final` / `ReFinalised` |
| 30 | `CurrencyCode` | `String` | 3 | ISO 4217 |
| 33 | `RemainingRecords` | `Uint16` | 2 | 某产品曲线尚待发布的剩余价格条数 |
| 35 | `RecordCount` | `Uint16` | 2 | 本消息内携带条数（单包上限 `(1484 - 37) / 28 = 51`） |
| `37 + 28*i + 0` | `Price` | `Int64` | 8 | 远期/价差参考价（`1e6`） |
| `37 + 28*i + 8` | `PromptDate1` | `Uint32` | 4 | 第一腿/单日交割日 `YYYYMMDD` |
| `37 + 28*i + 12` | `PromptDateLabel1` | `String` | 6 | 标签（如 `CASH`, `3M`, `15M`），不适用为空格 |
| `37 + 28*i + 18` | `PromptDate2` | `Uint32` | 4 | Spread 第二腿交割日 `YYYYMMDD`；单日/升水不适用时为 `NULL (0xFFFFFFFF)` |
| `37 + 28*i + 22` | `PromptDateLabel2` | `String` | 6 | 第二腿标签，不适用为空格 |

#### (3) `403 Reference FX Rate` — 固定 **29 字节**（**无 `TimeOfEvent`**；§5.4.3，PDF p.81，源文本 L4237–4271）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `29` |
| 2 | `MsgType` | `Uint16` | 2 | `403` |
| 4 | `Category` | `String` | 1 | `'E'` = Exchange, `'C'` = Closing |
| 5 | `Type` | `String` | 2 | `DY` = Daily, `MM` = Monthly Moving Average, `MA` = Monthly Average |
| 7 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 11 | `MaturityDate` | `Uint32` | 4 | 汇率适用日 `YYYYMMDD` |
| 15 | `BaseCurrencyCode` | `String` | 3 | `'GBP'`/`'EUR'`/`'USD'` |
| 18 | `TargetCurrencyCode` | `String` | 3 | `'USD'`/`'JPY'` |
| 21 | `ConversionRate` | `Int64` | 8 | 兑换率（`1e6`） |

#### (4) `404 Reference Volatility Price` — 变长 **`36 + 50 * RecordCount` 字节**（§5.4.4，PDF p.82–83，源文本 L4303–4387）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `36 + 50 * RecordCount`（⚠️ 表尾注 `no = value of NumVolatilityRecords`，实指 `RecordCount`） |
| 2 | `MsgType` | `Uint16` | 2 | `404` |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 波动率曲面基准化时间 |
| 12 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 16 | `ContractCode` | `String` | 12 | 期权或 TAPO 合约代码（如 `AADO`, `NADT`） |
| 28 | `ExpiryDate` | `Uint32` | 4 | 期权到期日 `YYYYMMDD` |
| 32 | `RemainingRecords` | `Uint16` | 2 | 该 `(ContractCode, ExpiryDate)` 剩余点数 |
| 34 | `RecordCount` | `Uint16` | 2 | 本消息内点数（单包上限 `(1484 - 36) / 50 = 28`） |
| `36 + 50*i + 0` | `SurfaceDomain` | `String` | 1 | `'S'` = Strike, `'D'` = Delta |
| `36 + 50*i + 1` | `Delta` | `Int64` | 8 | 期权 Delta（`1e6`，可为负或 `NULL`） |
| `36 + 50*i + 9` | `StrikePrice` | `Int64` | 8 | 行权价（`1e6`） |
| `36 + 50*i + 17` | `ATM` | `Uint8` | 1 | `1` = ATM strike, `0` = delta point |
| `36 + 50*i + 18` | `CallVolatility` | `Int64` | 8 | `1e6`（非 50/ATM 点为相对 50-delta 差值，可为负） |
| `36 + 50*i + 26` | `PutVolatility` | `Int64` | 8 | `1e6` |
| `36 + 50*i + 34` | `CallPremium` | `Int64` | 8 | `1e6` |
| `36 + 50*i + 42` | `PutPremium` | `Int64` | 8 | `1e6` |

#### (5) `405 Reference Auction Price` — 双层嵌套变长 **`27 + 3 * NumPriceType + 11 * (∑NumCurrencyPrices)` 字节**（§5.4.5，PDF p.84–85，源文本 L4414–4477）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | 动态顺序扫描精确校验总长 |
| 2 | `MsgType` | `Uint16` | 2 | `405`（注：Appendix D p.152–153 标注 `405` 仅 `LBMA 307/807` 可用，但 §6.4.1 列入 Reference Prices 快照序列；本方案完整支持解码与落盘） |
| 4 | `TimeOfEvent` | `Uint64` | 8 | 价格确认时间 |
| 12 | `Category` | `String` | 1 | `'B'` = Bullion |
| 13 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 17 | `Commodity` | `String` | 2 | `PD` = Palladium, `PT` = Platinum |
| 19 | `Session` | `String` | 2 | `AM` / `PM` |
| 21 | `BidVolume` | `Uint16` | 2 | 买方意向量 |
| 23 | `AskVolume` | `Uint16` | 2 | 卖方意向量 |
| 25 | `NumPriceType` | `Uint16` | 2 | 外层组数 `P` |
| 外层组 `p` (`+0`) | `AuctionPriceType` | `String` | 1 | `'D'` = Daily, `'M'` = Monthly Average |
| 外层组 `p` (`+1`) | `NumCurrencyPrices` | `Uint16` | 2 | 内层货币记录数 `C_p` |
| 内层组 `c` (`+0`) | `CurrencyCode` | `String` | 3 | `'USD'`/`'EUR'`/`'GBP'` |
| 内层组 `c` (`+3`) | `Price` | `Uint64` ⚠️ | 8 | 确认拍卖价（`1e6`；⚠️ **唯一使用无符号 `Uint64` 的价格字段**，空值判 `kNullUint64`） |

---

### 1.5 `Core_PRM_DailySummaryPositions (208/708)` — MsgType 420 / 421 / 422 / 423 / 424（均无 `TimeOfEvent`）

#### (1) `420 Open Interest` — 固定 **36 字节**（§5.5.1，PDF p.86，源文本 L4513–4545）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `36` |
| 2 | `MsgType` | `Uint16` | 2 | `420` |
| 4 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 8 | `Type` | `String` | 1 | `'E'` = Exchange, `'M'` = Market |
| 9 | `InstrumentID` | `Uint64` | 8 | 关联 `303` |
| 17 | `ProductCode` | `String` | 2 | 金属代码 |
| 19 | `ContractCode` | `String` | 12 | 合约代码 |
| 31 | `ContractType` | `String` | 1 | `'F'` / `'O'` |
| 32 | `Volume` | `Uint32` | 4 | 持仓手数（lots） |

#### (2) `421 Open Interest Band` — 变长 **`30 + 12 * DateBandCount` 字节**（§5.5.2，PDF p.87，源文本 L4570–4616）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `30 + 12 * DateBandCount` |
| 2 | `MsgType` | `Uint16` | 2 | `421` |
| 4 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 8 | `ProductCode` | `String` | 2 | 金属代码 |
| 10 | `ContractCode` | `String` | 12 | 合约代码 |
| 22 | `ContractType` | `String` | 1 | `'F'` |
| 23 | `CurrencyCode` | `String` | 3 | ISO 4217 |
| 26 | `DateBandCount` | `Uint32` | 4 | 日期区间数（单包上限 `(1484 - 30) / 12 = 121`） |
| `30 + 12*i + 0` | `FromDate` | `Uint32` | 4 | 起始日 `YYYYMMDD`（含） |
| `30 + 12*i + 4` | `ToDate` | `Uint32` | 4 | 截止日 `YYYYMMDD`（含） |
| `30 + 12*i + 8` | `Volume` | `Uint32` | 4 | 持仓手数 |

#### (3) `422 Position Band` — 双段嵌套变长 **`18 + 20*L + 14*(∑LP_i) + 20*S + 14*(∑SP_j)` 字节**（§5.5.3，PDF p.88–90，源文本 L4640–4757）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | 动态游标步进并校验最终 `offset == size` |
| 2 | `MsgType` | `Uint16` | 2 | `422`（⚠️ §5.6 时刻表笔误将 422/423 名字写反，以 §5.5.3/§5.5.4 定义为准） |
| 4 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 8 | `ProductCode` | `String` | 2 | 金属代码 |
| 10 | `LongPositionBandCount` | `Uint32` | 4 | 多头区间数 `L` |
| 14 | `ShortPositionBandCount` | `Uint32` | 4 | 空头区间数 `S` |
| 多头区间 `i=0..L-1` | `LongPositionLowerValue` | `Int64` | 8 | 下限百分比（`1e6`） |
| `+8` | `LongPositionUpperValue` | `Int64` | 8 | 上限百分比（`1e6`） |
| `+16` | `LongPositionPromptDateCount` | `Uint32` | 4 | 本多头区间内 prompt 数 `LP_i` |
| 内层 `k=0..LP_i-1` | `PromptDateLabel` (`String 6`) + `ExpiryDate` (`Uint32 4`) + `ParticipantCount` (`Uint32 4`) | — | 14 | 每条 prompt 14 字节 |
| 空头区间 `j=0..S-1` | `ShortPositionLowerValue` | `Int64` | 8 | 下限百分比（`1e6`） |
| `+8` | `ShortPositionUpperValue` | `Int64` | 8 | 上限百分比（`1e6`；源文本描述误粘贴为 `"Long position upper..."`，字段名正确） |
| `+16` | `ShortPositionPromptDateCount` | `Uint32` | 4 | 本空头区间内 prompt 数 `SP_j` |
| 内层 `k=0..SP_j-1` | `PromptDateLabel` (`String 6`) + `ExpiryDate` (`Uint32 4`) + `ParticipantCount` (`Uint32 4`) | — | 14 | 每条 prompt 14 字节 |

#### (4) `423 Warrant Band` — 变长 **`26 + 20 * BandCount` 字节**（§5.5.4，PDF p.90–91，源文本 L4776–4840）

| Offset | Field | Format | Size | 说明 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `26 + 20 * BandCount` |
| 2 | `MsgType` | `Uint16` | 2 | `423` |
| 4 | `BusinessDate` | `Uint32` | 4 | `YYYYMMDD` |
| 8 | `Type` | `String` | 4 | `WB` / `WC` / `WT`（4 字节左对齐空格填充） |
| 12 | `ProductCode` | `String` | 2 | 金属代码 |
| 14 | `UnreportedWarrants` | `Int64` | 8 | 未报告在册仓单占比（`1e6`；仅 `WB` 适用，其余为 `NULL`） |
| 22 | `BandCount` | `Uint32` | 4 | 区间数（单包上限 `(1484 - 26) / 20 = 72`） |
| `26 + 20*i + 0` | `LowerValue` | `Int64` | 8 | 区间下限百分比（`1e6`） |
| `26 + 20*i + 8` | `UpperValue` | `Int64` | 8 | 区间上限百分比（`1e6`；`WC`/`WT` 的 `100.000000` 填 `NULL`） |
| `26 + 20*i + 16` | `ParticipantCount` | `Uint32` | 4 | 参与者数量 |

#### (5) `424 Trading Volume` — 固定 **40 字节**（§5.5.5，PDF p.92，源文本 L4874–4920）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `40` |
| 2 | `MsgType` | `Uint16` | 2 | `424` |
| 4 | `BusinessDate` | `Uint32` | 4 | 报告交易日 `YYYYMMDD` |
| 8 | `TradeDate` | `Uint32` | 4 | 成交日 `YYYYMMDD` |
| 12 | `CalculationType` | `String` | 1 | `'D'` = Daily, `'I'` = Intraday |
| 13 | `InstrumentID` | `Uint64` ⚠️ | 8 | 关联 `303`（⚠️ 源文本大小写印为 `UInt64` -> `Uint64`） |
| 21 | `ProductCode` | `String` | 2 | 金属代码 |
| 23 | `ContractCode` | `String` | 12 | 合约代码 |
| 35 | `ContractType` | `String` | 1 | `'F'` / `'O'` |
| 36 | `Volume` | `Uint32` | 4 | 成交手数 |

---

### 1.6 `Core_PRM_DailySummaryWarrants (209/709)` — MsgType 426

#### `426 Warehouse Stock Movement` — 变长 **`24 + 17 * RecordCount` 字节**（无 `TimeOfEvent`；§5.5.6，PDF p.93–95，源文本 L4942–5041）

| Offset | Field | Format | Size | 说明 / 核实注记 |
|---|---|---|---|---|
| 0 | `MsgSize` | `Uint16` | 2 | `24 + 17 * RecordCount`（⚠️ 表尾注 `no = value of NoOfRecords`，实指 `RecordCount`） |
| 2 | `MsgType` | `Uint16` | 2 | `426` |
| 4 | `ReportDate` | `Uint32` | 4 | 报告交易日 `YYYYMMDD` |
| 8 | `ReportLevel` | `String` | 12 | `Summary` / `Location` / `Grade` / `Detailed` |
| 20 | `RemainingRecords` | `Uint16` | 2 | 当前报告层级尚待发布的剩余记录数 |
| 22 | `RecordCount` | `Uint16` | 2 | 本消息记录数（单包上限 `(1484 - 24) / 17 = 85`） |
| `24 + 17*i + 0` | `ProductCode` | `String` | 2 | 金属代码 |
| `24 + 17*i + 2` | `Location` | `String` | 4 | 港口代码（§14.2）；`Summary`/`Grade` 时为空格 |
| `24 + 17*i + 6` | `GradeCode` | `String` | 4 | 等级代码（§14.1）；`Summary`/`Location` 时为空格 |
| `24 + 17*i + 10` | `StockStatus` | `String` | 3 | `CLS`/`OPN`/`DIN`/`DOT`/`MOV`/`COW`/`CCW` |
| `24 + 17*i + 13` | `StockQuantity` | `Int32` ⚠️ | 4 | 吨数（**有符号 `Int32`**，v4.10 变更，`MOV` 净变动可为负；`Null` 判 `0x80000000`） |

---

## 2. 每频道单文件 CSV Schema 设计

### 2.1 异构消息共文件 Schema 选型与论证

**选定方案：固定公共前缀列（含 `msg_type` 鉴别列）+ 本频道专属业务字段并集宽表（不适用列置空 `""`）+ 跨消息分片批量表（`402 / 404 / 426`，及 `405` 双层货币价格）按子记录展开为独立扁平行**。

与备选方案对比：

| 方案 | 做法 | 优缺点与弃用/采用理由 |
|---|---|---|
| **A. 并集宽表 + 分片批量记录展开（采用）** | 固定表头，首部放 `ch_id,channel_name,<ts>,msg_type,msg_source`；单实体多腿（`326`、`328`）和单包区间数组（`421`、`422`、`423`）沿用现有 `;`/`:` 紧凑列；**跨包分片的独立记录集合（`402` 远期曲线点、`404` 波动率点、`426` 仓库库存明细，及 `405` 拍卖货币价）每条子记录输出一行 CSV**。 | **1.** 严格符合标准 RFC-4180 / pandas / ClickHouse / DuckDB 固定列数读取，零动态 schema 解析成本。<br>**2.** 彻底消除两大致命隐患：① 若将 `402`（数千个 carry 点）或 `426 Detailed`（数千条港口等级库存）拼成单行字符串，长度达 12–60 KB，必超 `PersistedRecord::line[4080]` 发生截断；② 若不重组直接按 XDP 分片落盘并用消息头做主键去重，同一曲线的第 2 片会覆盖第 1 片的去重槽位，导致每 45 秒 RFS 重放时所有分片无限震荡重写。<br>**3.** 各频道内业务高度同源，列数控制在 **10–40 列**（远小于现有 `AggBook.csv` 的 187 列），零语义重载。 |
| B. `msg_type` + JSON / `k=v` 变长载荷列 | 仅 5 列公共头 + 1 列 JSON 或变长逗号列 | 违背现有 12 个流“纯位置列、零引号、零空格、原生定点整数直读”约定，下游需二次反序列化。 |
| C. 位置复用（列重命名如 `col1..colN`） | 不同 `msg_type` 强行复用同一物理列存放不同类型/量纲字段 | 列名失去自描述性与 `*_1e6` 定点精度标记，极易引发下游误读。 |

### 2.2 编码与命名规范（100% 对齐现有 `FileMarketDataSink`）

- **时间列、`msg_source` 列与伦敦交易日切目录**：
  - 6 个新 CSV 文件统一在 `msg_type` 后紧跟 `msg_source` 列（`0` = `Realtime`，`1` = `Refresh`），状态去重比较业务载荷时剥离含 `msg_source` 在内的前导元数据列。
  - 全部消息均携带 `TimeOfEvent` 的频道（`113`、`116`、`205`）：前 5 列统一为 `ch_id,channel_name,time_of_event,msg_type,msg_source`，以 `time_of_event` 推算 `Europe/London` 交易日目录 `<base_dir>/<YYYYMMDD>/`。
  - 含无 `TimeOfEvent` 消息的频道：
    - `207`（`401/402/404/405` 有 `TimeOfEvent`，`403` 无）：前 6 列为 `ch_id,channel_name,pkt_send_time,time_of_event,msg_type,msg_source`；切目录优先取 `time_of_event`（`403` 回退取 `pkt_send_time`），去重剥离前 6 列（`ch_id..msg_source`，主键带 `msg_type` 前缀）。
    - `208`（`420–424` 均无 `TimeOfEvent`）与 `209`（`426` 无 `TimeOfEvent`）：前 5 列为 `ch_id,channel_name,pkt_send_time,msg_type,msg_source`。
- **定点与空值编码**：所有 `1e6` 字段输出十进制 `int64`（`405.Price` 为 `uint64`）原值并带 `_1e6` 后缀；所有补码 `Null` 哨兵与全空格字符串输出为空 `""`；字符串首尾空格修剪，若内部可能含空格（如 `401.PriceType` / `PriceStatus`、`426.ReportLevel`，虽规范枚举为单词，统一用 `putStrSpacesToUnderscore` 防御）将内部空格转 `_` 保证整行零空格。
- **共享 MsgType 落盘去向（Decision 5）**：
  - `113/613` 的 `320` -> 现有 `IndicativeOpen.csv`；`312`（及 `311`，见 §4.3 与 §8 Q2）-> 现有 `InstrumentState.csv`（列首 `ch_id=113,channel_name=Core_FuturesL3_OrderbyOrder`）。
  - `205/705` 的 `341` -> 经现有 `TradeDeduplicator` 五元组去重与分片重组后落现有 `MarketDataTrade.csv`（列首 `ch_id=205,channel_name=Core_IOR_StatusOrdersTrade`）。

### 2.3 6 个新 CSV 文件的精确表头（Exact Headers）

1. **`FuturesL3OrderByOrder.csv`**（频道 `Core_FuturesL3_OrderbyOrder 113/613`，承载 `323/324/325/326/327`，**20 列**）：
   ```text
   ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,tradable_instrument_id,t1,t2,t3,order_id,buy_sell,price_1e6,volume,order_book_position,match_id,trade_cancel_flag,sub_type_of_trade,strategy_leg_count,legs
   ```
   - 字段映射：`buy_sell` 在 `323/324/325` 填 `BuySell`、在 `326` 填 `TradeBuySell`、`327` 为空；`legs` 仅 `326` 有策略腿时填充，格式为 `;` 分隔的 `leg_tradable_instrument_id:leg_buy_sell:leg_price_1e6:leg_volume:leg_match_id`。

2. **`FuturesIntradayStats.csv`**（频道 `Core_Futures_IntradayStats 116/616`，承载 `352`，**10 列**）：
   ```text
   ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,tradable_instrument_id,open_price_1e6,trade_high_1e6,trade_low_1e6
   ```

3. **`IorStatusOrdersTrade.csv`**（频道 `Core_IOR_StatusOrdersTrade 205/705`，承载 `310/328/340`，**18 列**）：
   ```text
   ch_id,channel_name,time_of_event,msg_type,msg_source,trading_venue,product_code,ring_session,tradable_instrument_id,trading_state,cancellation_reason,buy_sell,price_1e6,volume,indicative_price_type,indicative_trade_price_1e6,strategy_leg_count,legs
   ```
   - 字段映射：`328` 多片分片先按频道经 `FragmentReassembler` 重组完整后再写一行，`legs` 格式为 `;` 分隔的 `leg_buy_sell:leg_price_1e6:leg_volume`。

4. **`PrmRefPrices.csv`**（频道 `Core_PRM_RefPrices 207/707`，承载 `401/402/403/404/405`，**40 列**）：
   ```text
   ch_id,channel_name,pkt_send_time,time_of_event,msg_type,msg_source,business_date,category,price_type,price_status,fx_type,instrument_id,product_code,contract_code,expiry_date,maturity_date,currency_code,base_currency_code,target_currency_code,bid_1e6,price_1e6,ask_1e6,conversion_rate_1e6,prompt_date_1,prompt_date_label_1,prompt_date_2,prompt_date_label_2,surface_domain,delta_1e6,strike_price_1e6,atm,call_volatility_1e6,put_volatility_1e6,call_premium_1e6,put_premium_1e6,commodity,session,bid_volume,ask_volume,auction_price_type
   ```
   - 行展开规则：`401`、`403` 每消息 1 行；`402` 每条远期曲线点 1 行；`404` 每个波动率曲面点 1 行；`405` 每条 `(AuctionPriceType, CurrencyCode)` 价格记录 1 行（填入 `auction_price_type`、`currency_code`、`price_1e6`）。

5. **`PrmDailySummaryPositions.csv`**（频道 `Core_PRM_DailySummaryPositions 208/708`，承载 `420/421/422/423/424`，**25 列**）：
   ```text
   ch_id,channel_name,pkt_send_time,msg_type,msg_source,business_date,trade_date,oi_type,warrant_band_type,calculation_type,instrument_id,product_code,contract_code,contract_type,currency_code,volume,unreported_warrants_1e6,date_band_count,date_bands,long_position_band_count,long_bands,short_position_band_count,short_bands,warrant_band_count,warrant_bands
   ```
   - 重复组编码（均无逗号无空格，单消息 `<= 1484B` 格式化后最长 ~1.7 KB << `4080B`）：
     - `421 date_bands`：`from_date:to_date:volume` 以 `;` 分隔。
     - `422 long_bands` / `short_bands`：外层 band 以 `;` 分隔，格式 `lower_1e6:upper_1e6:prompt_count:label1~expiry1~participants1|label2~expiry2~participants2`（`prompt_count == 0` 时末段为空）。
     - `423 warrant_bands`：`lower_1e6:upper_1e6:participant_count` 以 `;` 分隔。

6. **`PrmDailySummaryWarrants.csv`**（频道 `Core_PRM_DailySummaryWarrants 209/709`，承载 `426`，**12 列**）：
   ```text
   ch_id,channel_name,pkt_send_time,msg_type,msg_source,report_date,report_level,product_code,location,grade_code,stock_status,stock_quantity
   ```
   - 行展开规则：`426` 消息内每条 17B 库存记录输出 1 行扁平 CSV。

---

## 3. State-like 消息主键去重设计

### 3.1 逐 MsgType 去重主键（Primary Key）与“内容变化”定义

由于单文件内混合多种 `MsgType`，**所有新 state-like 流的去重键统一以 `msg_type` 作为第一维命名空间前缀**，存储在对应 `PersistStream` 专属的 `StreamFileState::ref_dedup`（即天然隔离为 `(PersistStream/文件, msg_type, primary_key_tuple)` 三级作用域，跨文件与跨 MsgType 零碰撞）：

| 文件 (`PersistStream`) | MsgType | 去重复合主键 `pk_key`（`|` 拼接） | “内容变化”判定范围（`payload_sv`，不含包头/事件时间戳） | 依据（Interface Spec §5.4–§5.5 & §6.4.1） |
|---|---|---|---|---|
| `FuturesIntradayStats.csv` (`13`) | `352` | `352\|<tradable_instrument_id>` | `msg_type` 起整行：`trading_venue,tradable_instrument_id,open_price_1e6,trade_high_1e6,trade_low_1e6` | §6.4.1 快照保留每个 `TradableInstrumentID` 最新 `352`；日内刷出新高/新低或重启重置 OHL 时追加写，45s 快照重放相同 OHL 时跳过（同时抑制开盘首笔成交连发 3 条内容相同 `352` 中的冗余副本） |
| `PrmRefPrices.csv` (`15`) | `401` | `401\|<business_date>\|<category>\|<price_type>\|<price_status>\|<instrument_id>\|<product_code>\|<currency_code>` | `msg_type` 起全部 35 个业务列（即 `Bid / Price / Ask` 任一变化才追加） | §5.4.1.1 & §6.4.1：`MMAP (Settlement+Provisional)` 与 `Settlement+Final` 独立并存；`Closing` 经历 `Indicative -> Provisional -> Final -> ReFinalised` 状态递进（**每一新 `PriceStatus` 均必须落盘保留轨迹**）；`Index` 时 `instrument_id=""`，靠 `product_code` 区分 |
| `PrmRefPrices.csv` (`15`) | `402` | `402\|<business_date>\|<product_code>\|<price_status>\|<currency_code>\|<prompt_date_1>\|<prompt_date_2>` | `msg_type` 起全部业务列（`price_1e6` 或标签变化才追加） | 每条曲线点（Outright `prompt_date_2=""` 或 Carry `prompt_date_1+prompt_date_2`）在同一 `(ProductCode, PriceStatus, CurrencyCode)` 下唯一，多片分片重放 100% 幂等 |
| `PrmRefPrices.csv` (`15`) | `403` | `403\|<business_date>\|<category>\|<fx_type>\|<maturity_date>\|<base_currency_code>\|<target_currency_code>` | `msg_type` 起全部业务列（`conversion_rate_1e6` 变化才追加） | §6.4.1（L5698–5701）明确 Exchange（Cash prompt）与 Closing（多 `MaturityDate`）最新汇率由该六元组唯一标识 |
| `PrmRefPrices.csv` (`15`) | `404` | `404\|<business_date>\|<contract_code>\|<expiry_date>\|<surface_domain>\|<delta_1e6>\|<strike_price_1e6>\|<atm>` | `msg_type` 起全部业务列（任一 Vol / Premium 变化才追加） | 同一 `(ContractCode, ExpiryDate)` 曲面上同时存在 Delta 空间点（`D`）与 Strike 空间可交易行权价点（`S`）及 ATM 点，四维点坐标唯一确定曲面上一个点 |
| `PrmRefPrices.csv` (`15`) | `405` | `405\|<business_date>\|<category>\|<commodity>\|<session>\|<auction_price_type>\|<currency_code>` | `msg_type` 起全部业务列（含 `bid_volume,ask_volume,price_1e6`） | §5.4.5 & §6.4.1：每日 `PT`/`PD` × `AM`/`PM` × `D`/`M` × `USD`/`EUR`/`GBP` 唯一 |
| `PrmDailySummaryPositions.csv` (`16`) | `420` | `420\|<business_date>\|<oi_type>\|<instrument_id>` | `msg_type` 起全部业务列（`volume` 变化才追加） | `08:45` 发 `T-2 Market ('M')`、`09:10` 发 `T-1 Exchange ('E')`（`BusinessDate` 与 `Type` 均不同），三元组唯一 |
| `PrmDailySummaryPositions.csv` (`16`) | `421` | `421\|<business_date>\|<contract_code>` | `msg_type` 起全部业务列（含 `date_band_count,date_bands`） | §5.5.2 按 `ContractCode`（已含金属与币种）发布完整日期区间数组 |
| `PrmDailySummaryPositions.csv` (`16`) | `422` | `422\|<business_date>\|<product_code>` | `msg_type` 起全部业务列（含 `long_bands,short_bands`） | §5.5.3 每金属一条包含完整多空持仓集中度区间的汇总消息 |
| `PrmDailySummaryPositions.csv` (`16`) | `423` | `423\|<business_date>\|<warrant_band_type>\|<product_code>` | `msg_type` 起全部业务列（含 `unreported_warrants_1e6,warrant_bands`） | §5.5.4 每金属分别发布 `WB`、`WC`、`WT` 三条消息 |
| `PrmDailySummaryPositions.csv` (`16`) | `424` | `424\|<business_date>\|<trade_date>\|<calculation_type>\|<instrument_id>` | `msg_type` 起全部业务列（`volume` 变化才追加） | §5.5.5 & §6.4.1：`10:00` 发 `D`（含 T-1 与 T-2 LIS 期权，由 `trade_date` 区分）；`12:00/15:00/18:00` 发 `I`（日内快照随成交量增长自动追加新行，45s RFS 静态重放则去重跳过） |
| `PrmDailySummaryWarrants.csv` (`17`) | `426` | `426\|<report_date>\|<report_level>\|<product_code>\|<location>\|<grade_code>\|<stock_status>` | `msg_type` 起全部业务列（`stock_quantity` 变化才追加） | §5.5.6 四级层级（`Summary`/`Location`/`Grade`/`Detailed`）中空维度为空串 `""`，六元组精确锁定唯一库存指标 |

### 3.2 对现有去重机制的扩展（`file_market_data_sink.cpp`）

1. **流分类判定**：将 `isRefDataStream(PersistStream)` 泛化为 `isStateDedupStream(PersistStream)`，返回 `true` 的集合为现有 `ContractDef..TradableInstrumentDef (6..11)` + 新增 `FuturesIntradayStats (13)`、`PrmRefPrices (15)`、`PrmDailySummaryPositions (16)`、`PrmDailySummaryWarrants (17)`；新增 `FuturesL3OrderByOrder (12)` 与 `IorStatusOrdersTrade (14)` 返回 `false`（纯追加写，零哈希表开销）。
2. **键与载荷提取**：将 `extractRefDataKeyAndPayload()` 扩展为 `extractStateKeyAndPayload(PersistStream stream, std::string_view raw_line, std::string& out_pk, std::string_view& out_payload)`：
   - 现有 `6..11` 六个码表流保持原提取逻辑一字不改；
   - 新增 `13, 16, 17` 剥离前 3 列（`ch_id,channel_name,<ts>,`），`15 (PrmRefPrices)` 剥离前 4 列（`ch_id,channel_name,pkt_send_time,time_of_event,`），令 `out_payload` 指向 `msg_type,...` 起始的纯业务串；
   - 按首列 `msg_type` 用零堆分配栈上列切分（索引数组 `std::string_view cols[40]`）拼接 §3.1 规定的复合键写入 `out_pk`（`std::string` 栈小缓冲 SSO 覆盖绝大多数短键）。
3. **跨日清空与重启预热**：`ensureStreamFileOpen()` 现有逻辑（`file_market_data_sink.cpp:1099, 1114`）无需结构性改动——跨伦敦交易日目录切换时 `st.ref_dedup.clear()` 自动清空；进程日内重启打开已存在的当日 CSV 时调用 `seedStateDedupFromExistingFile()` 逐行回放恢复 `st.ref_dedup` 最新快照，保证重启后首轮 RFS 不产生重复行。

---

## 4. 业务层改动设计（Layer 3 `BusinessEngine` & `decode`）

### 4.1 `include/lme/business/decode.h` 与 `src/business/decode.cpp`

1. **新增 13 个 MsgType 常量**（补齐 `310, 328, 340, 401–405, 420–424, 426`；`323–327, 352` 已存在）：
   - `kMsgTypeMarketStateProduct = 310`、`kMsgTypeMarketDataOrder = 328`、`kMsgTypeIndicativeTradePrice = 340`
   - `kMsgTypeReferencePrice = 401`、`kMsgTypeReferenceForwardCurvePrice = 402`、`kMsgTypeReferenceFxRate = 403`、`kMsgTypeReferenceVolatilityPrice = 404`、`kMsgTypeReferenceAuctionPrice = 405`
   - `kMsgTypeOpenInterest = 420`、`kMsgTypeOpenInterestBand = 421`、`kMsgTypePositionBand = 422`、`kMsgTypeWarrantBand = 423`、`kMsgTypeTradingVolume = 424`、`kMsgTypeWarehouseStockMovement = 426`
2. **新增解码结构体与严格长度校验解码函数**（共 18 个新结构体 + 18 个 `decode*` 函数，`327` 已有）：
   - L3：`OrderAddAmendMsg`（`kFixedSize = 72`，供 `decodeOrderAdd` / `decodeOrderAmend`）、`OrderCancelMsg`（`kFixedSize = 56`）、`OrderExecutedLeg`（`29B`）+ `OrderExecutedMsg`（`57 + 29 * StrategyLegCount`）；
   - IntradayStats：`TradeStatsIntradayMsg`（`kFixedSize = 46`）；
   - IOR：`MarketStateProductMsg`（`kFixedSize = 19`）、`MarketDataOrderLeg`（`13B`）+ `MarketDataOrderMsg`（`49 + 13 * RecordCount`）、`MarketDataOrderRecord`（分片重组完成态，含 `std::vector<MarketDataOrderLeg> legs`）、`IndicativeTradePriceMsg`（`kFixedSize = 33`）；
   - PRM RefPrices：`ReferencePriceMsg`（`98B`，见 §8 Q1 关于 `102B` 兼容选项）、`ForwardCurveRecord`（`28B`）+ `ReferenceForwardCurvePriceMsg`（`37 + 28 * RecordCount`）、`ReferenceFxRateMsg`（`29B`）、`VolatilityPointRecord`（`50B`）+ `ReferenceVolatilityPriceMsg`（`36 + 50 * RecordCount`）、`AuctionCurrencyPrice` / `AuctionPriceTypeGroup` + `ReferenceAuctionPriceMsg`（使用 `std::vector` 或有界内联上限承接嵌套组，游标每步先判剩余字节再读取，最终严格校验 `cursor == size`）；
   - PRM Positions & Warrants：`OpenInterestMsg`（`36B`）、`OpenInterestDateBand`（`12B`）+ `OpenInterestBandMsg`（`30 + 12 * DateBandCount`）、`PositionPromptEntry`（`14B`）+ `PositionBandGroup` + `PositionBandMsg`（动态游标严格校验 `cursor == size`）、`WarrantBandEntry`（`20B`）+ `WarrantBandMsg`（`26 + 20 * BandCount`）、`TradingVolumeMsg`（`40B`）、`WarehouseStockRecord`（`17B`，`stock_quantity` 用 `readLeInt32`）+ `WarehouseStockMovementMsg`（`24 + 17 * RecordCount`）。

### 4.2 `BusinessCallbacks` 新增回调 vs 复用回调

- **复用现有回调（3 个）**：`on_trade`（`205/705` 的 `341`）、`on_indicative_open`（`113/613` 的 `320`）、`on_instrument_state`（`113/613` 的 `312`，及若开启 `311` 落盘，见 §8 Q2）。
- **新增回调（按消息语义清晰命名，绑定至 6 个新频道流）**：
  - L3 流（5 个）：`on_order_add`、`on_order_amend`、`on_order_cancel`、`on_order_executed`、`on_order_book_clear`（注：`on_order_book_clear` 建议仅对 `book_level == BookLevel::L3` 的频道触发落盘到 `FuturesL3OrderByOrder.csv`，避免 `111/112` 上的 `327` 混入 L3 CSV 文件！）
  - IntradayStats 流（1 个）：`on_intraday_stats(LogicalChannelIndex, const TradeStatsIntradayMsg&)`
  - IOR 流（3 个）：`on_product_state`、`on_market_data_order`（接收分片重组完成后的 `MarketDataOrderRecord`）、`on_indicative_trade_price`
  - PRM RefPrices 流（5 个）：`on_reference_price`、`on_reference_forward_curve_price`、`on_reference_fx_rate`、`on_reference_volatility_price`、`on_reference_auction_price`
  - PRM Positions 流（5 个）：`on_open_interest`、`on_open_interest_band`、`on_position_band`、`on_warrant_band`、`on_trading_volume`
  - PRM Warrants 流（1 个）：`on_warehouse_stock_movement`

### 4.3 插件钩子、簿状态隔离与 `320 / 311 / 312 / 341 / 327` 防双重处理

1. **`323–326` 插件钩子处理（Keep + Persist，不再落入 unhandled）**：
   - **保留** `custom_book_builders_[ch]` 扩展点（不破坏 `DESIGN.md` §2.3.4 接口与单元测试扩展能力），改为：**先解码消息 → 若 `custom_book_builders_[ch]` 已注册则调用 `onBookMessage(...)` → 调用对应的 `callbacks_.on_order_*` 落盘 → 直接 `return;`**（不再因无插件而 `break` 落入 `biz_unhandled_msg_type_total`）。
2. **`327 Order Book Clear` 保持清 L1/L2 簿 + 仅 L3 频道写 L3 文件**：
   - `327` 在 `111`、`112`、`113` 均会到达。现有 `l1_builders_[ch]` / `l2_builders_[ch]` / `custom_book_builders_[ch]` 按 `ch` 索引严格隔离（`113` 的 `l1_builders_[ch]` 与 `l2_builders_[ch]` 均为 `nullptr`，绝不会误清 `111/112` 的订单簿）。解码后保留原有清本频道簿逻辑，随后当 `cfg_.logical_channels[ch].book_level == BookLevel::L3` 且 `callbacks_.on_order_book_clear` 非空时写入 `FuturesL3OrderByOrder.csv`。
3. **`311 / 312 / 320` 从 L3 (`113/613`) 到达时的状态防互相踩踏**：
   - **订单簿安全**：`311/312` Technical Halt 调用 `clearInstrumentBooksForHalt(ch, ...)` 仅作用于当前 `ch`，`ch = L3` 时对 `111/112` 订单簿是空操作，**不存在重复清 L1/L2 订单簿问题**。
   - **单频道 RFS 重置归属污染防护（关键细节）**：当前 `MarketStateTracker`（`market_state_tracker.cpp:11,60`）与 `iop_channel_`（`business_engine.cpp:321`）是跨频道共享表，每次收到 `311/312/320` 都会用最新到达的 `ch` 覆盖 `source_channel_idx` / `iop_channel_[id]`。一旦 `113` 晚于 `112` 到达，记录归属被改成 `L3`；若此后 `113` 发生单频道 RFS 重置（`executeSingleChannelClear(l3_ch)`），会把 `111/112` 仍在使用的 `has_instrument_override_312` 标志与 `iop_states_` 误删！
   - **修复设计**：在 `BusinessEngine` 中，当 `cfg_.logical_channels[ch].book_level == BookLevel::L3`（无内置状态依赖 `state_tracker_` 的 L3 通道）收到 `312` / `320` 时，构造局部 `InstrumentMarketState`（从 `ref_store_` 补全 `contract_code`，保留当前 `has_instrument_override_312 = true`）与局部 `IndicativeOpeningState` 直接触发 `callbacks_.on_instrument_state(ch, ...)` / `callbacks_.on_indicative_open(ch, ...)` 落盘（若内存表尚无该工具条目则顺带写入，若已有 L1/L2 条目则**不覆盖其 `source_channel_idx` / `iop_channel_`**），彻底消除跨频道单通道重置误伤！（`311` 见 §8 Q2。）
4. **`328` 分片重组生命周期**：在 `BusinessEngine` 新增 `std::unordered_map<uint32_t, FragmentReassembler<MarketDataOrderLeg>> ior_order_frag_by_channel_`，在 `executeFullMarketClear()` 与 `executeSingleChannelClear(ch)` 时同步 `reset()`，与 `TradeDeduplicator` 处理 `341` 分片的方式完全对称。
5. **`341` 从 IOR (`205/705`) 到达**：现有 `case kMsgTypeMarketDataTrade:` 已天然支持非电子多片分片重组与五元组 `(TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)` 去重（`IO`/`RK` 与 `EL` 场所字段不同、TaR 替代前后 `'D'`/`'S'` 不同不会被误杀，`705` RFS 全天重放的重复成交则被精确拦截），无需改动 `TradeDeduplicator`。

---

## 5. 落盘层与配置改动设计（`FileMarketDataSink` & `PersistenceConfig`）

### 5.1 `PersistStream` 枚举扩容（`12 -> 18`）

在 `include/lme/persistence/file_market_data_sink.h` 中扩展：

```cpp
enum class PersistStream : uint8_t {
    TopOfBook                = 0,
    AggBook                  = 1,
    MarketDataTrade          = 2,
    InstrumentState          = 3,
    IndicativeOpen           = 4,
    EodStats                 = 5,
    ContractDef              = 6,
    OutrightDef              = 7,
    StrategyDef              = 8,
    PriceLimits              = 9,
    InstrumentDef            = 10,
    TradableInstrumentDef    = 11,
    FuturesL3OrderByOrder    = 12, // FuturesL3OrderByOrder.csv
    FuturesIntradayStats     = 13, // FuturesIntradayStats.csv
    IorStatusOrdersTrade     = 14, // IorStatusOrdersTrade.csv
    PrmRefPrices             = 15, // PrmRefPrices.csv
    PrmDailySummaryPositions = 16, // PrmDailySummaryPositions.csv
    PrmDailySummaryWarrants  = 17  // PrmDailySummaryWarrants.csv
};
inline constexpr size_t kPersistStreamCount = 18;
```

### 5.2 配置开关（`include/lme/config.h`、`src/config_loader.cpp`、两份 YAML）

`PersistenceConfig` 新增 6 个布尔开关，**默认值全部为 `true`**，并在 `config_loader.cpp` 的 `Section::Persistence` 解析分支及 `config/lme_receiver.yaml`、`config/lme_receiver_testb.yaml` 中同步补齐：

| YAML / C++ 字段名 | 默认值 | 控制的目标文件 |
|---|---|---|
| `futures_l3_order_by_order` | `true` | `FuturesL3OrderByOrder.csv` |
| `futures_intraday_stats` | `true` | `FuturesIntradayStats.csv` |
| `ior_status_orders_trade` | `true` | `IorStatusOrdersTrade.csv` |
| `prm_ref_prices` | `true` | `PrmRefPrices.csv` |
| `prm_daily_summary_positions` | `true` | `PrmDailySummaryPositions.csv` |
| `prm_daily_summary_warrants` | `true` | `PrmDailySummaryWarrants.csv` |

### 5.3 格式化方法与惰性建文件机制

- **`RowBuilder` 新增辅助方法**：新增 `putOptI32(int32_t v)`（判 `!isNullInt32(v)`，供 `426.StockQuantity` 输出含 `0` 与负数的有符号整数）和 `putPriceU64_1e6(uint64_t v)`（判 `!isNullUint64(v)`，供 `405.Price` 输出无符号 `1e6` 价格）。
- **多行展开格式化**：`onReferenceForwardCurvePrice`（遍历 `record_count` 每次 `enqueueRecord` 一行）、`onReferenceVolatilityPrice`（遍历 `record_count` 每点一行）、`onReferenceAuctionPrice`（双层遍历每币种价格一行）、`onWarehouseStockMovement`（遍历 `record_count` 每条库存一行）；其余消息均为 1 条消息格式化入队 1 条 `PersistedRecord`，全程栈上 `RowBuilder` 零堆分配。
- **惰性建文件（Lazy Creation）保持不变**：`ensureStreamFileOpen()` 仅在某流实际收到第一条记录时才创建/打开对应 CSV 文件；若当日某频道无消息（如无 `405` 或某开关置 `false`），绝不生成空文件。`src/main.cpp` 仍通过 `sink.makeCallbacks()` 自动接线，**`main.cpp` 零改动**。

---

## 6. 容量定量核算与扩容结论（Capacity Check）

### 6.1 (a) L3 `613` RFS 全量快照体量 vs `RfsSynchronizer` 缓冲（`32 MB` / `262,144` 条）

- **`613` 快照构成**（§6.4.1 L5760）：`312`（44B，仅状态覆盖工具）→ `311`（46B，~60 个 Core 合约 ≈ 2.8 KB）→ `320`（44B，**仅 `00:45–01:00` Pre-Open 期间存在**，Open 清零后快照不再携带）→ `329`（30B）→ `323 Order Add`（**72B/单**，仅显式挂单，L3 不发 implied orders）。
- **单轮体量估算**（Core `C3` 电子期货约 35,000–55,000 个 `TradableInstrumentID`，参考 `AA` 单金属 TIF 样本 `2,906` 个可交易工具）：
  - **常态盘中**：电子盘流动性集中于 6 大主金属的 `3M / Cash / Tom`、近月单日及前端 Carry，全市场静止显式挂单约 `20,000 – 70,000` 笔 + 状态消息数千条 ⇒ **约 `25,000 – 75,000` 条、`1.8 – 5.4 MB`**（距 `262,144` 条 / `32 MB` 有 **3.5×–6× 余量**）。
  - **高压峰值 / Pre-Open 极端态**：假设 `45,000` 条 `320/312` + `150,000` 笔静止显式挂单 `323` ⇒ **约 `195,000` 条、`12.8 MB`**（仍低于 `262,144` 条与 `32 MB`；注意因 `323` 仅 72B，`262,144 * 72B = 18.9 MB < 32 MB`，**消息条数上限会先于 32 MB 字节上限触顶**）。
  - 其余 5 个新刷新通道（`616` ~45k 条 `352` ≈ 2.1 MB；`705` 全天 Ring/IO 订单成交数千至两万条 ≈ 1–2 MB；`707` 曲线/波动率数千条 ≈ 2–5 MB；`708` 持仓量数万条 `420/424` ≈ 2–3 MB；`709` 仓库库存 ~100 个分片包 ≈ 0.1 MB）均远低于 `32 MB / 262,144` 条。
- **结论 (a)**：当前 `32 MB` 字节池**足够无需扩大**；`kDefaultMaxSnapshotMsgs = 262,144` 常态与高压均够用，但建议顺手将 `kDefaultMaxSnapshotMsgs` 由 `262,144` 提至 **`524,288`**（每频道 `msg_meta_` 仅多预留 `262,144 * 40B ≈ 10 MB` 虚拟地址，杜绝极端挂单日 `613` 因条数触顶而 `abortCurrentRound` 死循环）。

### 6.2 (b) L3 `01:00` 开盘突发 + RFS 切流突发 vs `persistence.queue_capacity (65,536)` 与写盘吞吐

- **双场景定量冲击测算**：
  1. **`01:00` 伦敦开盘 Uncrossing 瞬时洪峰**（§2.2.1 L170–172）：市场从 Pre-Open 切入 Open 的同一秒内，`111`（L1）、`112`（L2）、`113`（L3）、`116`（IntradayStats）并发喷发：三路 `320` 清零消息（`3 × ~40k = ~120k` 行）+ `113` 全量 `327` 清簿（`~40k` 行）+ Uncrossing `326` 成交与 `352` 统计 + 全量 GTC/GTD 及未撮合 Pre-Open 挂单的 `323` 重载入簿（`~40k–100k` 行）+ `321/322` 首轮簿更新 ⇒ **单秒瞬时入队约 `200,000 – 320,000` 行 `PersistedRecord`**。
  2. **盘中冷启动 / RFS 切流瞬时洪峰**：`613` 单轮快照切流时，`BizEngineThread` 以 `~1.5M msgs/s` 速率在 `50–100 ms` 内将 `50k–150k` 条 event-like `323` 连续推入落盘队列；且 `402/404/426` 单条 XDP 消息展开为 `28–85` 行 CSV（放大系数最高 `85×`，如 `709` 的 `3,500` 条库存明细瞬间入队 `3,500` 行、`707` 的 `402` 全金属远期曲线瞬间入队 `~20,000+` 行）。
- **写盘消费吞吐对比**：单写盘线程经 64 KB `setvbuf` 顺序 `fwrite`（L3 每行 ~110B）吞吐约 `350k–600k rows/s`（约 `40–65 MB/s`），但叠加 state-like 流的 `std::unordered_map` 字符串哈希判重以及每秒 `fflushAllOpenFiles()` 期间内核页缓存回写可能造成的 `5–30 ms` 抖动，生产者-消费者速率差在突发期会产生 **`100,000 – 250,000` 行的瞬时队列积压**。
- **结论 (b)**：**现有 `persistence.queue_capacity = 65,536` 必然在 `613` RFS 切流与 `01:00` 开盘洪峰时满溢丢行（`persistence_queue_drops_total > 0`），必须扩容！**
  - 建议将 `PersistenceConfig::queue_capacity` 默认值及两份 YAML 配置由 `65536` 扩容至 **`262144`（`2^18`）**（若服务器内存充裕 `>= 16 GB`，推荐直接设为 **`524288`（`2^19`）**）：`sizeof(PersistedRecord) == 4096B`，`262,144` 槽占 **`1,024 MB`（1 GB）** 虚拟内存，`524,288` 槽占 **`2,048 MB`（2 GB）** 虚拟内存（按需缺页分配）。

### 6.3 (c) Layer 2 → Layer 3 队列 `arb_to_biz_queue_`（当前 `262,144` 槽）

- **多子频道同父门控同步释放叠加效应**：在 `RecoveryCoordinator::propagateRefDataReady()`（`recovery_coordinator.cpp:196-203`）中，当 `Core_Futures_RefData (615)` 达成 `REF_DATA_READY` 时，已在后台预采集完快照（`CompletedHeld`）的 **4 个子频道 `611 (L1) + 612 (L2) + 613 (L3) + 616 (IntradayStats)` 会在同一个同步 `for` 循环内连续调用 `commitHeldSnapshotAndCutover()`**，紧接着唤醒 `614`！（同理，`IOR_RefData 700` 就绪时会同步释放 `705 + 707 + 708 + 709` 四个子频道。）
- **峰值叠加计算**：`611 (~45k)` + `612 (~45k)` + `613 (~80k–150k)` + `616 (~45k)` + 各频道 `spool` 追平消息 = **`215,000 – 300,000+` 条 `SequencedEvent`** 在同一次函数调用内压入 `arb_to_biz_queue_`！当前 `262,144` 处于临界满溢边缘。
- **结论 (c)**：**必须扩容**——将 `include/lme/spsc_queue.h:19` 的 `kDefaultArbToBizQueueCapacity` 由 `262,144` 提升至 **`524,288`（`2^19`）**（`524,288 * sizeof(SequencedEvent)[1536B] = 768 MB` 虚拟内存，仅增 `384 MB`），彻底兜住 4 路子频道同批切流脉冲。

### 6.4 容量核查汇总表（Verdict）

| 组件 / 参数 | 当前值 | 峰值水位估算 | 裁定 | 目标值（内存代价） |
|---|---|---|---|---|
| `RfsSynchronizer::kDefaultSnapshotArenaBytes` | `32 MB` / 频道 | `613` 高压 ~13–19 MB | **保持不变** | `32 MB` |
| `RfsSynchronizer::kDefaultMaxSnapshotMsgs` | `262,144` 条 / 频道 | `613` 极端 ~200k+ 条 | **建议扩容 2×** | **`524,288`**（每频道 `+10 MB` meta 虚拟内存） |
| `kDefaultArbToBizQueueCapacity` (`arb_to_biz_queue_`) | `262,144` 槽 (`384 MB`) | `615` 解锁 4 子频道并发切流 `215k–300k+` 条 | **必须扩容 2×** | **`524,288`**（共 `768 MB` 虚拟内存） |
| `persistence.queue_capacity` (`FileMarketDataSink`) | `65,536` 槽 (`256 MB`) | `613` 切流 / `01:00` 开盘 + 多行展开 `150k–320k` 行 | **必须扩容 4×（或 8×）** | **`262,144`**（`1 GB`；充裕时可设 `524,288` = `2 GB`） |
| `kDefaultLayerQueueCapacity` (`rx_to_arb_queue_`) | `65,536` 槽 (`~99 MB`) | 忙轮询实时排空，无整轮快照批推 | **保持不变** | `65,536` |

---

## 7. 单元测试扩展与验证步骤

### 7.1 新增与更新测试清单

1. **`tests/helpers/packet_builder.h/.cpp`**：为全部 18 个新增解码 MsgType（`310, 323–326, 328, 340, 352, 401–405, 420–424, 426`）新增二进制消息构造器（含 `328/402/404/426` 多分片及 `405/422` 双层嵌套组构造）。
2. **`tests/test_decode.cpp`**：
   - 逐一覆盖上述 18 个解码器的字段偏移精确读取、补码 `Null` 哨兵、`0` 与负价格/负 Delta/负 `426.StockQuantity (Int32)`、`405.Price (Uint64)`；
   - 覆盖 `613` RFS 快照中 `323` 的 `T1/T2/T3 = kNullUint64` 且 `OrderBookPosition = kNullUint32`；
   - 覆盖 `326/328/402/404/405/421/422/423/426` 长度不匹配、截断包、嵌套组越界拒绝（返回 `false`）。
3. **`tests/test_market_state.cpp` & 新建/扩展业务测试**：
   - 验证 L3 (`113/613`) 收到 `312`、`320`、`327` 时正常触发落盘回调，但 `113` 的单频道 `ResetChannelState(RefreshSnapshot)` **绝不清除** `111/112` 在 `MarketStateTracker` 中的 `312` 覆盖标志与 `iop_states_`，且 `111/112` 上的 `327` **不会**写入 `FuturesL3OrderByOrder.csv`；
   - 验证 `323–326` 在注册与未注册 `custom_book_builders_` 两种情况下均能正常落盘，且 `biz_unhandled_msg_type_total == 0`；
   - 验证 `205/705` 的 `341`（含多片策略成交）经五元组去重落入 `MarketDataTrade.csv`（`ch_id=205`），`328` 多片分片重组后落入 `IorStatusOrdersTrade.csv`。
4. **`tests/test_persistence.cpp`**：
   - 更新 `PersistenceConfig` 解析断言（新增 6 个开关默认 `true`、自定义 `false` 关闭对应流、容量默认 `262144`）；
   - 验证全部 6 个新 CSV 文件的表头精确匹配、零空格、零补码哨兵泄漏、惰性建文件；
   - 验证 **State-like 去重全生命周期**：`352`、`401–405`（含 `402/404` 多分片重放不震荡、`401` 的 `Indicative -> Provisional -> Final` 状态递进全保留）、`420–424`、`426`（含负库存变动与多分片重放跳过）在同日 RFS 重放时 `dedupSkippedCount()` 递增不重复写、字段变化时追加写、跨伦敦交易日目录轮转清空去重表、进程日内重启从已有 CSV 预热不重写出重行；
   - 验证 **Event-like 不去重**：`113` 的 `323–327` 与 `205` 的 `310/328/340` 相同内容连续发送两条均原样落盘。
5. **`tests/test_config.cpp`**：同步更新 `kDefaultMaxSnapshotMsgs == 524288`、`kDefaultArbToBizQueueCapacity == 524288`、`prod.persistence.queue_capacity == 262144` 断言。

### 7.2 实施后验收命令

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"   # 必须 0 warning / 0 error (-Wall -Wextra -Wpedantic)
ctest --test-dir build --output-on-failure  # 全部测试 + check_no_hardcoded_multicast 100% 通过
```

并静态核查 `decode.cpp` / `file_market_data_sink.cpp` 中零 `float` / `double` 出现。

---

## 8. 待 Owner 拍板的开放问题与风险清单（Open Questions & Risks）

以下事项未在既有 7 条决策中覆盖，实施前请 Hong 拍板确认：

1. **[需决策] `401 Reference Price` 的 `MsgSize` 规范正文 `98` vs 附录 E 示例 `102` 不一致**：
   - 规范 §5.4.1 字段表偏移严丝合缝合计 **98 字节**（`Ask` 在 offset `90`、长 `8`），但 Appendix E 全部 7 个示例均写 `MsgSize = 102`（偏移 `0..90` 完全相同，末尾多 4B 未交代）。
   - **建议默认做法**：`decodeReferencePrice()` 按 `size == 98 || size == 102` 兼容接受（前 98 字节按 §5.4.1 解码，若为 102 则忽略末尾 4B trailing filler），或首轮实盘抓包确认后收紧为精确值。请确认是否采用 `98 || 102` 兼容校验？
2. **[需决策] `311 Market State - Contract` 当前在代码中只改内存、并未写 `InstrumentState.csv`**：
   - 核实 `business_engine.cpp:277-293` 发现：现有 `311` 仅更新内存 `state_tracker_.onContractState()` 并在 Technical Halt 时清簿，**从未调用 `callbacks_.on_instrument_state`**（仅 `312` 写了 `InstrumentState.csv`；若对 `311` 展开一个合约下数万个工具逐一回调，每次全市场状态切换会瞬间刷出 ~15 万行）。
   - 对 L3（及 L1/L2）到达的 `311`：是 **(a) 维持现状**（`311` 仅维护内存状态、不落盘 CSV，仅 `312` 落 `InstrumentState.csv`），还是 **(b) 在 `InstrumentState.csv` 中为每条 `311` 落盘 1 条合约级状态行**（`tradable_instrument_id` 置空，填 `contract_code` 与 `trading_state`）？建议 **(b)** 或 **(a)**，请确认。
3. **[风险提示 / 需知悉] `Core_IOR_StatusOrdersTrade` 刷新通道 `705` 的全天历史重放放大风险**：
   - 依 Decision 4，`205/705` 上的 `310 / 328 / 340` 按 event-like 不去重处理。但需注意 Interface Spec §6.4.1（L5706–5708）规定 `705` RFS 快照包含 **`All Market Data Order (328)` 与 `All Indicative Trade Price (340)` 自开盘起的全部历史重放**（不像电子簿只发最新簿快照）。
   - 正常仅启动跑一次 `705` RFS 完全无重复；**但若盘中 `205` 发生双线丢包升级单频道 RFS 重同步、或进程盘中重启追加写 `IorStatusOrdersTrade.csv`**，`705` 会把当日早些时候已落盘过的全部 `328 / 340`（及最新 `310`）再追加写一遍（`341` 因有五元组去重不会重复）。下游消费 `IorStatusOrdersTrade.csv` 时需知晓此特性，或确认是否需要在 CSV 增加 `msg_source`（`0=Realtime / 1=Refresh`）列辅助下游识别重放。
4. **[需确认] `persistence.queue_capacity` 扩容后宿主机内存预算**：
   - `persistence.queue_capacity` 从 `65,536`（256 MB）扩至 `262,144`（**1 GB**，或 `524,288` = **2 GB**），加上 `arb_to_biz_queue_` 扩至 `524,288`（**768 MB**）及 13 个频道的 32 MB RFS 缓冲（上限 **416 MB**），进程峰值 RSS 约 **2.3 – 3.3 GB**。请确认目标生产/测试服务器物理内存（及 `mlockall` / `ulimit -l` 限额，若启用）有充足余量。
5. **[已知轻微边界，知悉即可] `405 Reference Auction Price` 在 Core 套餐下的实际流量**：
   - Appendix D 注释写明 `405` 仅在 `LBMA_PRM_RefPrices (307/807)` 提供；在 `Core_PRM_RefPrices (207/707)` 上实盘大概率不会出现 `405` 行，解码器与 `PrmRefPrices.csv` 表头保留对其完整支持无任何副作用。
