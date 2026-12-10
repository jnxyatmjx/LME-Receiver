# LMEsource v4 行情接收服务（LME Market Data Receiver）方案设计总结

> **总结对象**：[DESIGN.md](file:///home/hatch/workspace/lme-receiver/DESIGN.md)（共 13 章，889 行）  
> **参考协议基准**：《LMEsource v4 Developer Guide》（v1.1，下称《Developer Guide》）、《LMEsource Client Interface Specification》（v4.13，下称《Interface Spec》）、《LME Systems Connectivity Guide》（v5.4，下称《Connectivity Guide》）  
> **说明**：本文严格忠实于原设计文档结论，不新增设计内容、不擅改原设计定论；核对原设计与 LME 官方文档发现的明显矛盾或偏差统一单列于第 8 节“存疑点”。

---

## 1. 一页纸总览（One-Page Overview）

- **服务定位**：基于 C++ 与 **ExaNIC X10** 内核旁路（Kernel-Bypass）网卡，构建面向伦敦金属交易所（LME）LMEsource v4 协议的 UDP 组播（Multicast）低延迟行情接收、双线仲裁（Line Arbitration）、自动缺失发现与修补（Gap Detection & Recovery）以及参考数据/订单簿重建服务；默认按**支持盘中任意时刻启动与重启（Intraday Start / Restart）**设计，同时兼容 `00:30` 开盘前启动（Start of Day）。
- **三层架构一句话**：系统按单向数据流严格解耦为**接收层（Reception Layer，网卡收帧与配置化路由）$\rightarrow$ 缺失修补层（Gap Detection & Recovery Layer，消息级 A/B 仲裁与 RFS 快照修补）$\rightarrow$ 行情业务层（Market Data Business Layer，二进制解码与参考数据/订单簿重建）**，辅以旁路异步 I/O 控制线程（IGMP 保活、异步落盘、监控），层间仅通过定长结构体与无锁单生产者单消费者队列（Lock-Free SPSC Queue）通信。
- **缺失修补核心思路一句话**：同时监听完全等价的 `Line A` / `Line B` 实时频道（Realtime Channel），在消息序列号（Message Sequence Number）粒度做先到先处理（FCFS）去重、乱序重排与心跳（Heartbeat）尾包探测——小缺口经短期缓存队列（`Spool`）等待冗余线无损补齐，超时缺口、大缺口及各类冷启动/异常场景统一通过刷新服务（Refresh Service, RFS）周期性组播快照（约 45 秒/轮）与实时缓存按 `LastSeqNum` 无缝拼接重建。
- **暂不做 RTS 的边界（Non-Goals & Extension Points）**：
  - **本期不实现**基于 TCP/IP 的重传服务（Retransmission Service, RTS），即不实现 RTS 登录（`101/102`）、心跳与区间重传请求（`201/202`）；仅在缺失修补层预留 `IRetransmissionClient` 抽象接口（一期为空实现 `NullRetransmissionClient`）与配置扩展位，双线同丢的小缺口在等待超时后直接升级走 RFS。
  - **本期不展开**未订阅频道的专属业务模型（如 Level 3 逐笔簿 `113/613`、盘中统计 `116/616`、非电子 Ring/IO 及参考价/库存频道），仅在业务层预留 `IMessageHandler` 与 `IOrderBookBuilder` 扩展点（接收层与修补层已天然通用支持）。
  - **本期不包含** UDG SFTP 的 XML 格式 `Tradable Instrument File (TIF)` 拉取及 LMEselect v10 交易报单网关接入。

---

## 2. 架构图（ASCII 框图与层间契约）

```text
+======================================================================================+
|                          配置中心 (YAML: lme_receiver.yaml)                           |
|  exanic设备/端口/igmp_interface_ip | recovery_policy超时阈值 | logical_channels依赖   |
|  endpoints 组播表: (channel_name, ch_id, multicast_ip, port, stream_role, line, ...) |
+================+==================================+==================================+
                 | 启动加载只读路由表                 | 频道元数据/依赖/超时参数
                 v                                  v
+----------------------------------------+   +-----------------------------------------+
| 硬件与 OS 网络面                        |   | 线程 4: AsyncIoCtrlThread (共享核/epoll) |
|  - ExaNIC X10 Port (DMA RX Ring)       |   |  - IGMP Membership Manager (控制套接字  |
|  - Linux 内核网口 <========================|    IP_ADD/DROP_MEMBERSHIP + BPF ret #0) |
|    (仅响应交换机 IGMP Query 引流)       |   |  - 异步日志/行情批量落盘                  |
+-------------------+--------------------+   |  - Prometheus/JSON 指标采样与运维重同步  |
                    | 原始以太网帧 + hw_ts32  +----+--------------------+---------------+
                    v                             ^                    ^
+=================================================+====+               |
| 第一层: 接收层 (Reception Layer)                     |               |
| 线程 1: ExaNicRxThread (独占核, 100% 忙轮询)         |               |
|  [ExaNicRxEngine] 收帧 + 硬件时间戳展开 (ns)         |               |
|        -> 剥离 Eth(含VLAN)/IPv4(动态IHL)/UDP 头      |               |
|        -> [EndpointRouter] O(1)查表(dst_ip,dst_port) |               |
|  输入: ExaNIC 原始帧 + EndpointConfig                |               |
|  输出: RawPacketEvent                                |               |
|  严禁: 硬编码IP/解析XDP包头或消息/序列号去重/malloc   |               |
+===========================+==========================+               |
                            |  边界 1: Lock-Free SPSC (RxToArbQueue, 65,536 槽 ~96MB)
                            |  契约: RawPacketEvent { rx_hw_ns, logical_channel_idx,
                            |        ch_id, payload_len, stream_role, line_id,
                            |        src_ip_be, payload[1500] }
                            v
+======================================================+               |
| 第二层: 缺失修补层 (Gap Detection & Recovery Layer)  |               |
| 线程 2: ArbRecoveryThread (独占核, 忙轮询+单调时钟)   |               |
|  - 校验 XdpPacketHeader(16B) & XdpMsgHeader(4B) 边界 |               |
|  - [RecoveryCoordinator] RefData门控 & DR(105)全局协调|---(告警/恢复)->|
|  - [Per-Channel Arbitrator] A/B消息级去重/重排/Spool |               |
|    & 2s心跳尾包探测 & 100序列重置去重                 |               |
|  - [RFS Synchronizer] 快照边界判定/暂存/203追平裁剪  |               |
|  - [预留位] IRetransmissionClient (一期空实现)        |               |
|  输入: RawPacketEvent + MonotonicNowNs               |               |
|  输出: SequencedEvent (控制事件 + 有序原始消息)       |               |
|  严禁: 读MsgType>=300业务字段/建订单簿/写文件/调exanic|               |
+===========================+==========================+               |
                            |  边界 2: Lock-Free SPSC (ArbToBizQueue, 65,536 槽 ~96MB)
                            |  契约: SequencedEvent { is_lifecycle_event,
                            |        lifecycle_action(Stale/Reset/SnapBegin/Commit/
                            |        Recovered/ResetAll), msg_source, ch_id,
                            |        msg_seq_num, pkt_send_time_ns, rx_hw_ns,
                            |        msg_type, msg_size, msg_bytes[1484] }
                            v
+======================================================+               |
| 第三层: 行情业务层 (Market Data Business Layer)      |               |
| 线程 3: BizEngineThread (独占核, 单线程零读写锁)      |               |
|  - MsgType 分发器 + 小端/Null位模式/6位隐含小数/分片  |               |
|  - RefDataStore (300/301/302/305, MergedID映射)      |               |
|  - MarketStateTracker (311/312, 312当日屏蔽311)      |               |
|  - L1 TopBook(321+327) | L2 15档AggBook(322+327)     |               |
|  - [预留位] IOrderBookBuilder (L3: 323-326)          |               |
|  - Trade & Stats (341跨频道去重 / 320 / 351)         |               |
|  输入: SequencedEvent                                |               |
|  输出: L1Quote / L2BookSnapshot / TradeRecord / Meta |---(异步落盘)-->|
|  严禁: 感知IP/Port/Line A-B / 做序排或RFS / 同步fflush|
+===========================+==========================+
                            v
             [ 下游策略回调 / 共享内存总线 (SHM) ]
```

**层间契约核心要点**：
- **边界 1（`RawPacketEvent`）**：接收层按 UDP 头 `uh_ulen - 8` 提取精确 UDP 载荷（去除以太网最小帧填充与 FCS），打上逻辑频道紧凑索引 `logical_channel_idx`、`ch_id`、`stream_role`、`line_id`、`src_ip_be` 与硬件纳秒时间戳 `rx_hw_ns`。
- **边界 2（`SequencedEvent`）**：缺失修补层统一以单条有序业务消息（`OrderedRawMessage`，含 4B `XdpMsgHeader`）或 6 类生命周期控制指令（`MarkChannelStale`、`ResetChannelState`、`SnapshotBegin`、`SnapshotCommit`、`ChannelRecovered`、`ResetAllMarketData`）下发，使业务层完全无感知网络双线与恢复细节。

---

## 3. 关键决策表（Key Design Decisions）

| 决策主题 | 核心决策 | 为什么（Rationale） | 来源（文档 + 章节） |
|---|---|---|---|
| **三层架构与四线程无锁流水线** | 接收/修补/业务三层严格隔离；采用 `ExaNicRxThread` + `ArbRecoveryThread` + `BizEngineThread`（3 独占核）+ `AsyncIoCtrlThread`（旁路控制与落盘），层间用预分配 HugePage/`mlockall` 的无锁 SPSC 队列，热路径零 `malloc`。 | 避免落盘 `fflush`、系统调用或锁竞争阻塞 ExaNIC 2MB DMA FIFO；全部频道在单 `ArbRecoveryThread` 串行驱动，使 `RefData` 跨频道门控与 `DR 105` 原子清缓存天然无锁无竞态。 | `DESIGN.md` §2.1–§2.3、§4.1–§4.2 |
| **100% 配置驱动订阅与不绑定单源 IP** | 源码零硬编码组播 IP/端口；启动构造 `(dst_ip_be32, dst_port_be16)` 开放寻址 O(1) 路由表；不按单一源 IP 过滤（可选白名单须同时含 DC1 与 DC2 源子网）。 | 生产与 Market Test B 网段/端口不同，且 DC1/DC2 组播目的 IP 与端口相同而源 IP 不同；新增同类频道或切测试/灾备站点只需改配置、无需改代码或重启。 | `DESIGN.md` §1.1、§3.1、§3.4；《Connectivity Guide》§4.5（原注）、§6.4.2 |
| **ExaNIC DMA + 内核 IGMP 零拷贝协同** | 辅助 UDP 控制套接字在对应 Linux 内核网口调用 `IP_ADD_MEMBERSHIP` 响应交换机 IGMP Query，同时挂载经典 BPF `ret #0` 过滤器丢弃内核副本。 | ExaNIC 旁路内核收帧不会自动发 IGMP 报文，不加组会被交换机断流；BPF `ret #0` 阻止内核重复拷贝高速组播包，保持零拷贝性能。 | `DESIGN.md` §3.2、§13.1；《Connectivity Guide》§2.1 |
| **RFS 刷新流订阅模式默认常驻加组** | 支持 `on_demand`（按需加退组）与 `always_joined_soft_gate`（常驻加组 + 软件门控），**默认采用 `always_joined_soft_gate`**。 | 消除交换机 IGMP Join 传播延迟导致的错失快照首包问题；RFS 约 45 秒一轮快照，带宽开销极小，常态下软件直接忽略 `NORMAL` 态频道的 Refresh 包。 | `DESIGN.md` §3.2 |
| **双线等价 FCFS 消息级仲裁** | 同时监听 `Line A` 与 `Line B`，不分主备先到先处理，按 `PacketHeader.SeqNum` 拆解到单条消息序列号粒度去重与重排。 | LME 规范明确两线不保证谁更快，且两线装包边界（Packet Framing）可能不同，包级对齐会产生错误丢弃或错序。 | `DESIGN.md` §1.1、§6.1.1；《Developer Guide》§2.1、§6.2.2；《Interface Spec》§6.1、§6.2 |
| **心跳零推进 + 尾包丢失探测** | `MsgCount == 0` 的 2 秒心跳不递增 `nextSeqNum`；完成初始化且处于 `NORMAL` 态（`nextSeqNum > 1`）时，若 `Heartbeat.SeqNum >= nextSeqNum` 立即判定尾包丢失并进入 `GAP_WAIT`。 | 防止把心跳当数据递增序列号，同时捕获“最新消息双线丢失且后续暂无新行情”的尾包静默丢包。 | `DESIGN.md` §6.1.1；《Developer Guide》§3.3（原注）、§6.2.3；《Interface Spec》§3.4.1 |
| **暂不实现 RTS，采用 Approach 1 + RFS 兜底** | 小缺口先在 `GAP_WAIT` 等待 `50 ms` 由冗余线/乱序包补齐，超时后检查预留接口 `IRetransmissionClient`（一期恒不可用），直接 `MarkChannelStale` 并升级单频道 RFS 快照修补。 | 满足本期不做 TCP RTS 的边界约束，先用双线互补吸收绝大多数微秒/毫秒级丢包，不可恢复时靠 RFS 保证账簿正确性，并保留二期接入 RTS 的无侵入槽位。 | `DESIGN.md` §1.2、§2.3.4、§6.2–§6.3；《Developer Guide》§6.2.2.1、§6.3.2 |
| **RFS 快照暂存提交 + 双阶段 RefData 门控** | RFS 启用 A/B 双线仲裁，完整快照先写入专属 `RfsSnapshotBuffer`，无缺口收到 `Refresh Complete (203)` 后才一次性提交业务层；业务层放行严格遵循先 `RefData` 后行情频道（可后台预采集快照将冷启动耗时由 ~90s 压至 ~45s）。 | RFS 无重传服务，中途丢包须整轮丢弃以免半成品污染业务层；先同步 `RefData` 满足合约字典依赖规范。 | `DESIGN.md` §4.2、§5.3、§6.3–§6.4；《Developer Guide》§6.3.2.2.2–§6.3.2.2.4；《Interface Spec》§6.4.3–§6.4.4 |
| **盘中停机重启自动静默恢复** | 全频道双线同时断流超 `30s`（且无 `DR 105`）即标记 `UPSTREAM_BLACKOUT`；流量重现时不等 `Sequence Reset (100)`，自动清全市场缓存走两阶段 RFS，并支持运维 `SIGUSR1` 显式触发。 | LME 规范明确日内停机重启后客户端绝不能依赖一定会出现 `Sequence Reset (100)`，必须走 RFS 重建。 | `DESIGN.md` §6.5；《Developer Guide》§8.6 |
| **二进制小端定点数 + 补码 Null 判定** | 价格 `PRICE (Int64)` 全程保留 6 位隐含小数定点整数运算（`LegRatio` 为 3 位）；空值严格按各整数类型二进制补码位模式判定（如 `Int64 = INT64_MIN`、`Uint64 = UINT64_MAX`），严禁将 `0` 当 Null。 | 差价策略（Carry/TaS/TaR）真实价格可为 `0` 或负数，定点运算同时消除 `double` 精度误差导致的档位错位。 | `DESIGN.md` §7.1；《Developer Guide》§4、§5.1；《Interface Spec》§3.1.1–§3.1.2 |
| **市场状态 `312` 优先铁律** | 单工具一旦收到 `312`（实时或快照），当日剩余时间对该工具永久忽略父合约 `311`；`Technical Halt (6)` 配合 `327` 清簿，`Pause ('P')` 不清簿。 | 严格符合 LME 工具级状态覆盖合约级状态的官方处理规程。 | `DESIGN.md` §7.2；《Interface Spec》§2.4、§4.2.3、§4.3.7、§6.4.3.1 |
| **`341` 跨频道去重 + `614` 联动补成交** | `111`/`112` 发生 RFS 恢复或冷启动时联动采集 `Core_Futures_TradeReplay (614)`；业务层按五元组 `(TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)` 幂等去重。 | `611`/`612` 刷新快照不含 `341` 成交消息，需靠 `614` 补齐；同时 `111`/`112`/`614` 均发 `341`，需去重避免重复输出。 | `DESIGN.md` §5.1、§6.3、§7.3.3、§13.1；《Interface Spec》§3.7.1、附录 D、附录 G |
| **严格限定 `main_parse.cpp` 复用边界** | 仅复用 ExaNIC 句柄/RX 缓冲获取释放、`exanic_receive_frame` 收帧、硬件时间戳展开与 `timespec` 转换 3 项原语；其余 IP 路由、协议头剥离、序列仲裁、RFS、解码与线程模型全部重写。 | 避免旧参考代码的硬编码 IP、固定偏移、同步刷盘等局限污染新架构。 | `DESIGN.md` §11.1–§11.2 |

---

## 4. 缺失发现与修补流程概括（Gap Detection & Recovery Summary）

1. **小缺口（Small Gap，跨度 $\le 128$ 条）**：实时包或心跳探测到缺口且未超阈值时进入 `GAP_WAIT`，将超前消息拆条存入 `realtime_spool` 等待最多 `gap_arbitration_wait_ms`（默认 `50 ms`），由另一冗余线或乱序包补齐后按序排空 `spool` 无感回到 `NORMAL`；若超时仍未补齐（且预留 RTS 不可用），立即下发 `MarkChannelStale` 并升级为单频道 RFS 快照修补。
2. **大缺口（Large Gap，跨度 $> 128$ 条）**：直接跳过等待窗口，下发 `MarkChannelStale` 保护下游，持续在 `realtime_spool` 缓存后续实时消息，同时监听本频道 RFS 刷新流寻找完整周期起点（兼容首包为 Heartbeat、首包为 `203`、首包为半截快照 3 种情形，RFS 自身双线仲裁遇丢包则整轮丢弃等下一轮），无缺口收齐至 `Refresh Complete (203)` 后先下发 `ResetChannelState` 与整轮快照，再按 `LastSeqNum` 裁剪 `spool` 中 `seq <= LastSeqNum` 的消息并无缝追平 `seq >= LastSeqNum + 1` 的实时消息（若为 `111`/`112` 则联动采一轮 `614` 补成交）。
3. **迟启动（Late Connection / 盘中启动）**：按默认盘中安全模式启动，全频道实时消息先入各自 `realtime_spool` 缓存，严格分两阶段同步——先完成 `Core_Futures_RefData (615)` 与 `Growth_Futures_RefData (635)` 的 RFS 快照与实时追平并置位 `REF_DATA_READY`，再解除门控并行提交 `L1 (611)`、`L2 (612)` 与 `TradeReplay (614)` 的快照与实时流（允许在等待期后台预采集快照以将冷启动追平压缩至约 45 秒单轮周期）。
4. **日内重启（客户端重启 & LMEsource 日内停机重启 Intraday Restart）**：
   - *客户端应用重启*：同上述迟启动两阶段 RFS 恢复流程。
   - *LMEsource 日内停机重启*：全频道双线静默超过 `30 秒`（且无 `DR 105`）即置 `UPSTREAM_BLACKOUT` 与 `Stale`，流量恢复后**不等 `Sequence Reset (100)`** 自动下发 `ResetAllMarketData` 清空全市场旧缓存并重走两阶段 RFS 重建（同时支持运维通过控制接口或 `SIGUSR1` 手动触发 `force_full_resync`）。
5. **序列号重置（`Sequence Reset 100`）**：先用 `(last_reset_pkt_seq, last_reset_send_time_ns)` 窗口去重抑制 A/B 双线重复副本；收到有效 `100` 后忽略其自身序列号、将 `nextSeqNum` 重置为 `NewSeqNo (1)`、清空该频道缓存并下发 `ResetChannelState`，盘中或灾备恢复期随即走 RFS 同步锚定序列号（开盘初 `LastSeqNum == 0` 或无 RFS 频道直接从首包续接；若 RFS 流上收到 `100` 则清空当前快照重等下一轮）。
6. **站点切换（Site Failover，`DR Signal 105`）与组件切换（Component Failover）**：
   - *站点切换（DC1 $\rightarrow$ DC2）*：`DR_Signal (81)` 收到 `DRStatus = 1` 时全局进入 `HALTED_DR` 并下发 `ResetAllMarketData` 清空全部缓存；**首次**收到 `DRStatus = 2` 时（忽略当日后续周期重复的 `DRStatus = 2`）自动触发全频道两阶段 RFS 重建，因 DC1/DC2 组播目的 IP 与端口不变，全程免配置免重启恢复（约 45–90 秒）。
   - *组件切换（补充）*：电子频道 Active-Active 双线独立发布，单线组件中断由另一线无损接管，断线恢复后按最新序列号无缝重新加入双线仲裁，业务零感知。

---

## 5. 订单簿重建要点（Order Book Reconstruction & RefData Gating）

### 5.1 Level 1 vs Level 2 订单簿对比

| 对比维度 | Level 1 最优价簿（`Core_FuturesL1_TopBook 111/611`） | Level 2 15 档聚合订单簿（`Core_FuturesL2_AggBook 112/612`） |
|---|---|---|
| **核心行情消息** | `Top Of Book (321)`（102 字节定长）+ `Order Book Clear (327)` | `Aggregate Order Book (322)`（`23 + 43 * NoEntries` 变长）+ `Order Book Clear (327)` |
| **更新语义** | **全量覆盖语义**（无 `New/Change/Delete`）：每条 `321` 自带完整买一/卖一价、聚合量及显式/隐含订单数与量；空簿时价格为 `Null (INT64_MIN)`、量为 `0`。 | **严格有状态 15 档增量语义**：定长数组 `bids[15]` / `asks[15]`（下标 `0..14` 对应 `PriceLevel 1..15`），单条 `322` 内多个条目必须按顺序逐条执行。 |
| **档位维护与移位规则** | 直接覆盖最优档；`327` 将买卖价置 `Null`、量与订单数清零。 | `0=New` 插入并触发下方**隐式下移**，第 15 档被挤出时**隐式删除**；`1=Change` 校验越界与同价后原地更新；`2=Delete` 删除并触发下方**隐式上移**（若露出第 16 档，同条 `322` 后续条目会以 `PriceLevel=15, New` 显式补入）；`327` 将 `bid_depth/ask_depth` 置 `0`。 |
| **RFS 快照重建** | `611` 快照顺序 `312 → 311 → 320 → 329 → 321`；清空旧簿后直接写入快照 `321`，再接 `seq > LastSeqNum` 实时流。 | `612` 快照中 `322` 价格档位按最优（Level 1）到最差（Level 15）排序（v4.13 澄清）；清空旧簿后按 `PriceLevel = 1..N` 填充基准 15 档，再接 `seq > LastSeqNum` 实时增量 `322/327`。 |
| **无刷新流时的降级行为** | 允许专属降级：若配置关闭 `611`，超时缺口可标 `Stale` 后跳过缺口推进 `nextSeqNum`，靠后续 `321` 逐合约自愈最优价（但可能漏 `311/312` 状态）。 | **严禁跳过缺口继续应用 `322` 增量**；若 `612` 双线均不可达，必须保持 `Stale` 并 P0 告警，等待 `612` 恢复或 `327` 清簿重建，杜绝错位/交叉假簿流出。 |
| **不变量自检** | 覆盖写天然无档位错位风险。 | 每次 `322` 后做 O(1) 校验：买价严格递减、卖价严格递增、`ExplicitQty + ImpliedQty == AggregateVolume`、`Change/Delete` 不越界；违背立即标 `Stale` 并触发单频道 RFS 自愈。 |

> **Level 3 扩展位**：业务层通过 `IOrderBookBuilder` 预留 `L3FullBookBuilder`（`113/613`、`323–326` 按 `OrderBookPosition` 移位及 RFS 中 `323` 按序追加规则）。

### 5.2 参考数据（RefData）优先门控与关联要点

1. **跨频道依赖门控**：`Core_FuturesL1_TopBook (111/611)`、`Core_FuturesL2_AggBook (112/612)` 与 `Core_Futures_TradeReplay (614)` 在配置中显式声明 `depends_on_ref: "Core_Futures_RefData"`。启动或全量恢复时，必须等父频道 `Core_Futures_RefData (115/615)`（及 `Growth_Futures_RefData 135/635`）率先同步完 `Contract Definition (300)`、`Outright Definition (301)`、`Strategy Definition (302)`、`Price Limits (305)` 并达成 `REF_DATA_READY` 后，才向业务层放行行情频道快照与实时流。
2. **主键与合并工具映射**：以 `TradableInstrumentID (Uint64)` 为 `InstrumentRegistry` 唯一主键（未来对接非电子 `303/304/401` 时注意多对一 `InstrumentID` 映射，严禁按 `(Venue, InstrumentID)` 建唯一键）；同时维护 `TradableInstrumentID <-> MergedTradableInstrumentID` 双向索引，以处理 Single Prompt 与 Rolling Prompt（如 `3M`）到期日重合时的合并建簿。
3. **盘中新建合约微竞态缓冲**：若盘中新挂牌策略工具的 `111/112` 订单消息早于 `115` 的 `302` 到达，业务层照常按 8 字节 `TradableInstrumentID` 数值键先行建簿，待毫秒后 `301/302` 到达再补全合约代码与 `TickSize` 元信息，不丢单。
4. **市场状态与统计边界**：单工具一旦收到 `312` 即当日永久屏蔽父合约 `311`；`Trade Statistics - End of Day (351)`（在 `115/135` 发布）可能早于 `Post-Trade`/`Close` 的 `312` 到达，不过滤直接落入统计。

---

## 6. 配置与参数速查（Configuration & Parameters Quick Reference）

### 6.1 网络路由与环境对照（生产 DC1 / DC2 vs 测试 Market Test B）

| 环境与站点 | Line A 源子网 / 源 IP | Line A 目的网段 | Line B 源子网 / 源 IP | Line B 目的网段 | UDP 端口 | LMEnet RP (A / B) |
|---|---|---|---|---|---|---|
| **生产 DC1（主用）** | `213.86.73.128/29` (`.131`) | `224.0.240.0/24` | `213.86.73.136/29` (`.139`) | `224.0.241.0/24` | `61000` | `193.93.83.224` / `.225` |
| **生产 DC2（灾备）** | `213.86.73.144/29` (`.147`) | `224.0.240.0/24` | `213.86.73.152/29` (`.155`) | `224.0.241.0/24` | `61000` | `193.93.83.224` / `.225` |
| **Market Test B (v4)** | `213.86.73.176/29` (`.178`) | `224.0.230.0/24` | `213.86.73.184/29` (`.186`) | `224.0.231.0/24` | `51000` | `193.93.83.224` / `.225` |

### 6.2 频道表（Hong 现有 5 个频道 18 个生产地址 + 推荐 `DR_Signal 81` 2 个地址，UDP 61000）

| 逻辑频道名 | 类别 / 依赖 | 实时 `Ch-ID` | 实时 IP（Line A / Line B） | 刷新 `Ch-ID` | 刷新 IP（Line A / Line B） | 产品组 | 承载 `MsgType`（注：刷新不含 `327, 341`） | 原代码注释待确认项 |
|---|---|---|---|---|---|---|---|---|
| `Core_FuturesL1_TopBook` | MarketData (L1) / 依赖 `Core_Futures_RefData` | `111` | `224.0.240.11` / `224.0.241.11` | `611` | `224.0.240.12` / `224.0.241.12` | `C1` | `321, 327, 341*, 320, 311, 312` | `.241.11`、`.241.12` 已确认开启；`.240.12` 原注释，建议开启，仍待确认 |
| `Core_FuturesL2_AggBook` | MarketData (L2) / 依赖 `Core_Futures_RefData` | `112` | `224.0.240.13` / `224.0.241.13` | `612` | `224.0.240.14` / `224.0.241.14` | `C2` | `322, 327, 341*, 320, 311, 312` | `.240.14`（612 A 线）原注释，强烈建议开启 |
| `Core_Futures_RefData` | RefData / 无依赖 | `115` | `224.0.240.19` / `224.0.241.19` | `615` | `224.0.240.20` / `224.0.241.20` | `C1,C2,C3` | `300, 301, 302, 305, 351` | 全部已启用 |
| `Growth_Futures_RefData` | RefData / 无依赖 | `135` | `224.0.240.43` / `224.0.241.43` | `635` | `224.0.240.44` / `224.0.241.44` | `G1,G2,G3` | `300, 301, 302, 305, 351` | 全部已启用 |
| `Core_Futures_TradeReplay` | TradeReplay / 依赖 `Core_Futures_RefData` | — | —（无实时流） | `614` | `224.0.240.18` / `224.0.241.18` | `C1,C2,C3` | `341`（全天电子期货成交重放） | 全部已启用 |
| `DR_Signal` *(已确认订阅)* | DrControl / 无依赖 | `81` | `224.0.240.1` / `224.0.241.1` | — | —（无刷新流） | 全套餐通用 | `105`（常态仅发 Heartbeat） | 不在原 18 地址内，已确认订阅 |

### 6.3 关键超时、阈值与容量参数速查表

| 参数名 | 默认值 | 建议调优范围 | 作用与依据 |
|---|---|---|---|
| `heartbeat_interval_ms` | `2000 ms` | 协议固定参考值 | LMEsource 无行情时实时与刷新空闲期的标准心跳间隔（2 秒）。 |
| `gap_arbitration_wait_ms` | `50 ms` | `10 ms – 200 ms` | 小缺口等待冗余线或乱序包补齐的窗口；超时（且无 RTS）升级 RFS。 |
| `rfs_reorder_wait_ms` | `10 ms` | `5 ms – 30 ms` | RFS 刷新流自身 A/B 双线乱序等待窗口；超时放弃本轮快照等下一轮。 |
| `max_small_gap_msgs` | `128` 条 | `32 – 1000` 条 | 实时缺口大小分界线：$\le 128$ 走 `GAP_WAIT`，$> 128$ 直接触发 RFS。 |
| `line_silence_warn_ms` | `6000 ms` | `4500 ms – 10000 ms` | 单线（Line A 或 B）连续无包/无心跳告警阈值（3 个心跳周期，P1 告警）。 |
| `channel_blackout_ms` | `10000 ms` | `6000 ms – 15000 ms` | 单频道 A+B 双线同时无包/无心跳断流阈值，触发 `MarkChannelStale` 与 P1 告警。 |
| `intraday_restart_blackout_ms` | `30000 ms` | `20000 ms – 60000 ms` | 全频道双线同时断流全局静默阈值，流量重现按 LMEsource 日内重启全量走 RFS。 |
| `rfs_snapshot_interval_expected_ms` | `45000 ms` | 协议指示值 | LMEsource RFS 标准快照发送周期约 45 秒。 |
| `rfs_cycle_timeout_ms` | `600000 ms` | `500000 ms – 900000 ms` | 单轮已锚定 RFS 快照周期最大耗时（从轮次锚点起算；2026-12-09 实测 `705` 刷新轮次精确 `480s`、`IOR_RefData` `700` 约 `150s`，取 `600s` 覆盖一整轮并留余量），超时 P1 告警。 |
| `seq_reset_dedup_window_ms` | `5000 ms` | `1000 ms – 10000 ms` | 同频道 Line A/B 重复 `Sequence Reset (100)` 去重保护窗口。 |
| `realtime_spool_capacity_msgs` | `262144` 条/频道 | `65536 – 524288` | 单频道 `REFRESHING` 期间预分配实时缓存上限，触顶保新弃旧防 OOM。 |

---

## 7. 风险与待确认事项清单（完整保留原设计 §13）

### 7.1 主要技术风险与应对措施（原设计 §13.1）

| 风险项 | 风险描述 | 原设计缓解与应对措施 |
|---|---|---|
| **一期未接 RTS 导致的双线同丢恢复窗口（~45s）** | A、B 双线若因上游公共链路瞬断同丢同一条消息，无 RTS 时只能等待下一轮 RFS 快照（最长约 45–90s），期间频道处于 `Stale` 状态。 | 1. 确保物理与网络路由上 A/B 两线真正分集独立；<br>2. 下发 `MarkChannelStale` 防止策略基于过期簿交易；<br>3. 预留 `IRetransmissionClient` 扩展位供二期接入 TCP RTS 缩短至毫秒级。 |
| **交换机 IGMP 超时剔除组播流** | ExaNIC 旁路内核收包，无内核接口响应交换机 IGMP Query 数分钟后会被停止转发组播流。 | 接收层内置挂载零拷贝 BPF 过滤器的内核 IGMP 保活控制套接字，默认启用 `always_joined_soft_gate`，配合 6 秒单线静默告警实时监测。 |
| **盘中重启遗漏 `341` 实时成交** | `611`（L1 Refresh）与 `612`（L2 Refresh）快照中均不含 `341 Market Data Trade`。 | 协同编排 `Core_Futures_TradeReplay (614)`：盘中冷启动或 L1/L2 发生 RFS 恢复后自动联动采集一轮 `614`，业务层按 `MatchID` 复合键幂等去重。 |
| **`Sequence Reset (100)` 首包序列号双文档表述细微差异** | 《Interface Spec》§2.2.1 写 `100` 携带序列号 `1`，而 §3.4.2 与《Developer Guide》§8.4.1.1 写忽略自身序列号并设 `nextSeqNum = NewSeqNo(1)`、重置后首包序列号应为 `1`。 | 1. 收到 `100` 后统一触发 RFS 同步，由 `203` 的 `LastSeqNum` 权威锚定；<br>2. 无 RFS 频道兼容首条后续消息为 `1` 或 `2`，并在 Market Test B 实盘抓包中核验确认。 |

### 7.2 待 Hong 确认事项清单（原样保留原设计 §13.2，不增删定论）

1. **接收端运维启动方式确认**：当前默认按**必须支持盘中任意时刻启动与重启**设计（强依赖 RFS 刷新频道 `615/635/612/611/614`）。请确认生产运维是“仅在每日 `00:30` 开盘前启动且盘中不重启”，还是确实存在盘中发布/故障重启需求？
2. **Line B 组播线路实际可用性确认**：2026-11-25 实测曾发现 Line A 有 30 个频道而 Line B 仅有 4 个频道（Line B 基本中断，冗余失效）。请确认当前环境（生产 / 测试交换机及 PIM RP B `193.93.83.225` 路由）中 Line B 是否已修复可用？
3. **`Core_FuturesL2_AggBook` 刷新频道（`Ch-ID 612`）是否双线全开**：现有 18 地址列表中 `612` 仅启用了 Line B（`224.0.241.14`），Line A（`224.0.240.14`）处于注释状态。因 `322` 为增量消息，若 Line B 不可用将导致盘中启动/恢复永远拿不到基准订单簿，**强烈建议将 `224.0.240.14` 一并设为 `enabled: true`**，请确认是否同意开启。
4. **`Core_FuturesL1_TopBook`（`Ch-ID 111 / 611`）的 B 线（已确认：开启）**：Hong 已确认开启 `224.0.241.11`（111 Line B）与 `224.0.241.12`（611 Refresh B）。仍待确认：`224.0.240.12`（611 Refresh A，原注释状态）是否开启，配置示例中该项 `enabled: true` 仅为设计推荐。
5. **灾备信号专用频道 `DR_Signal`（`Ch-ID 81`：`224.0.240.1` / `224.0.241.1`）（已确认：订阅）**：Hong 已确认订阅，该频道是自动感知 LME 主备数据中心切换（`DR Signal 105`）的唯一官方通道，配置文件中双线订阅开启。
6. **生产服务器 ExaNIC 设备名与内核 IGMP 接口信息**：请确认目标生产主机上的 ExaNIC 逻辑设备名与端口号（是否为 `exanic2` / `port 0`），以及对应物理网口在 Linux 内核中的网口名/本地 IP（用于配置文件中的 `igmp_interface_ip` 发送组播加组报文）。

---

## 8. 存疑点（原设计与 LME 官方文档对照核查）

以下为通读 [DESIGN.md](file:///home/hatch/workspace/lme-receiver/DESIGN.md) 并对照 LME 三份官方 PDF 源文本核查后发现的**原设计与 LME 文档明显矛盾、逻辑隐患及引用勘误**（仅指出供评审，未对原设计结论做任何改动）：

1. **`Sequence Reset (100)` 的清理与 RFS 刷新范围：原设计仅做单频道，与 LME 官方文档要求全市场/全频道同步矛盾**
   - **原设计**（§2.3.3 `ResetChannelState`、§5.3 状态转移表第 7/12 行、§6.6 第 2 条）：实时流收到 `Sequence Reset (100)` 时仅清空**本频道**缓存（`ResetChannelState`）并仅对**本频道**启动 RFS 同步。
   - **LME 官方文档**：《Interface Spec》§3.4.2 明确要求“每当收到 `Sequence Reset` 消息时，客户端必须清除**市场上全部工具**的所有缓存数据，然后订阅刷新通道接收当前市场状态”；《Developer Guide》§6.3.2.3.1 第 3–4 步及 §8.4.1.1 第 4 步同样明确要求“订阅**所有已订阅实时组播频道**对应的刷新频道”（*Subscribe to the corresponding refresh channels of all subscribed real time multicast channels*）。若 `RefData` 频道发生重置，仅单频道重置也会导致依赖它的 `L1/L2` 字典失步。
   - **修正状态**：**已按 Hong 确认修正，见 [DESIGN.md](file:///home/hatch/workspace/lme-receiver/DESIGN.md)**。修正后结论：实时流收到有效的 `Sequence Reset (100)` 时触发**全市场重置**，清除全市场全部工具的缓存（含 `RefData` 字典、市场状态与全部 L1/L2 订单簿），并订阅全部已订阅实时频道对应的 refresh 频道按两阶段依赖顺序执行 RFS 同步（依据《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步；普通单频道缺口 RFS 仍为单频道范围，刷新流上的 `100` 仅影响该轮快照）。

2. **站点故障切换（Site Failover）“5 分钟”指标的语义与原文相反**
   - **原设计**（§1.1 第 7 条、§6.7 第 2 条、§12.1）：将 5 分钟表述为“DC2 站点就绪的 LME 设计目标为 5 分钟内”及“恢复耗时 45–90 秒远优于 5 分钟自动化恢复目标”。
   - **LME 官方文档**（《Developer Guide》§8.8）：原文为“从全部组播数据丢失（主站点关闭）到广播 `DRStatus = 2` 之间的时长**可短至 5 分钟**（*can be as short as 5 minutes*），客户端应以这 5 分钟 failover 时间作为自动化站点切换方案的设计目标”。即 5 分钟是交易所站点切换的**可能最短耗时下限**（要求客户端自身切换准备动作须快于 5 分钟完成），而非 LME 承诺“5 分钟内必恢复”的上限。
   - **修正状态**：**已按 Hong 确认修正，见 [DESIGN.md](file:///home/hatch/workspace/lme-receiver/DESIGN.md)**。修正后结论：“5 分钟”是指从主站点关闭（全部组播数据丢失）到 `DRStatus = 2` 广播可短至 5 分钟，客户端须以此作为自身自动化站点切换准备动作的设计目标，切换准备动作（含清缓存、订阅 refresh、重建镜像）须快于 5 分钟完成（依据《Developer Guide》§8.8）。

3. **`Market Data Trade (341)` 去重复合键与其括号内场景说明存在自相矛盾**
   - **原设计**（§7.3.3 第 1 条）：以五元组 `(TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)` 对 `341` 去重，并声称“兼顾同一 `MatchID` 对多个被动单成交”。
   - **矛盾点**：核对《Interface Spec》§3.7.1 与 §8.8 Example 6，主动单与多个被动单撮合时每笔成交各发一条 `341`（Example 6 中不同撮合对的 `MatchID` 分别为 `7766/7767/7768`）；若某场景（如原设计括号假设或隐含/多笔情形）真的出现“同一 `MatchID` 对应同一工具的多笔不同成交”，则该五元组复合键因不含价格/数量/子类型或区分维度，反而会把合法的多笔成交误判为重复消息丢弃。需在编码前核实 `341` 中 `MatchID` 的唯一性语义。

4. **心跳尾包丢包探测在 `nextSeqNum == 1` 时存在未明说的检测盲区**
   - **原设计**（§6.1.1 第 2 条、§6.3 第 2 条）：为兼容开盘前 `LastSeqNum == 0` 时实时频道发 `SeqNum = 1` 心跳的情形（《Developer Guide》§6.3.2.2.3 Note），限定仅当 `nextSeqNum > 1` 时才通过 `Heartbeat.SeqNum >= nextSeqNum` 触发尾包丢失探测。
   - **存疑处**：若频道处于 `nextSeqNum == 1` 且第 1 条真实消息（`SeqNum = 1`）双线丢失、随后收到 `SeqNum = 1` 心跳，该守卫条件会使其无法借心跳发现第 1 条消息丢失，只能等第 2 条消息到达才发现缺口（协议自身将 `SeqNum = 1` 心跳复用于“无消息”所致，原设计未明示该边界行为）。

5. **多处引用的官方章节号与 LME 原版 PDF 不一致（系沿用中文知识笔记编节）**
   - **《Connectivity Guide》§4.5**（原设计 §1.1、§3.1、§3.3、§6.7、§8.1、§13.2）：官方 PDF（v5.4）中生产 LMEsource v4 组播地址表实际在 **§4.4**（§4.5 为本地中文知识笔记节号）。
   - **《Developer Guide》§3.2 / §3.3**（原设计 §2.3.3、§6.1.1、§7.1）：官方 PDF（v1.1）中 Packet Header 实际在 **§3.1**、Heartbeats 实际在 **§3.2**。
   - **《Interface Spec》附录 C**（原设计 §8.2 引用于 2s 心跳与 45s 刷新周期）：官方 PDF（v4.13）的 **Appendix C（第 11 章）实际是 Expiry Dates（到期日）**，不含系统超时参数（“附录 C 关键系统参数汇总”为本地知识笔记自编速查表）。


---

## 9. 新增 6 个逻辑频道与 MsgType 落盘分类表（2026-12-08）

> 本节记录 `cf9660b` 已接入配置订阅的 6 个新增逻辑频道（生产 / Market Test B 共 13 逻辑频道、48 组播端点）及其承载 MsgType 的最终持久化分类（详细落盘设计见 [NEW_CHANNELS_PERSIST_PLAN.md](file:///home/hatch/workspace/lme-receiver/NEW_CHANNELS_PERSIST_PLAN.md)）：
> - **文件布局**：每频道一个独立 CSV 文件（共新增 6 个 CSV 文件），单文件承载该频道的异构专属 MsgType。
> - **去重策略**：State-like 消息按当日主键幂等去重（首次落盘，内容变更才追加）；Event-like 消息每条事件原样追加落盘；已在别处处理的共享 MsgType（L3 的 `320/311/312`、IOR 的 `341`）复用既有流并以 `ch_id` / `channel_name` 区分（`341` 保持五元组去重）。

| 逻辑频道名 | 实时 / 刷新 `Ch-ID` | 产品组 / 参考数据依赖 | 目标 CSV 文件 | 本频道专属 `MsgType` 与分类 | 已在别处处理的共享 `MsgType` | 实施前代码现状 |
|---|---|---|---|---|---|---|
| `Core_FuturesL3_OrderbyOrder` | `113 / 613` | `C3` / `Core_Futures_RefData` (`book_level: L3`) | `FuturesL3OrderByOrder.csv` | **Event-like**：`323` Order Add、`324` Order Amend、`325` Order Cancel、`326` Order Executed、`327` Order Book Clear | `320` Indicative Opening Price、`311` Market State - Contract、`312` Market State - Instrument | `323–326` 分发至未注册的自定义建簿插件钩子后计入 `biz_unhandled_msg_type_total`；`327` 已解码清簿但未落盘 |
| `Core_Futures_IntradayStats` | `116 / 616` | `C2,C3` / `Core_Futures_RefData` | `FuturesIntradayStats.csv` | **State-like**：`352` Trade Statistics - Intraday | — | 仅有常量 `352`，无处理器，计入 `biz_unhandled_msg_type_total` |
| `Core_IOR_StatusOrdersTrade` | `205 / 705` | `C2,C3` / `IOR_RefData` | `IorStatusOrdersTrade.csv` | **Event-like**：`310` Market State - Product、`340` Indicative Trade Price、`328` Market Data Order | `341` Market Data Trade（保持五元组去重落 `MarketDataTrade.csv`） | `310/328/340` 无常量与处理器，计入 `biz_unhandled_msg_type_total` |
| `Core_PRM_RefPrices` | `207 / 707` | `C2,C3` / `IOR_RefData` | `PrmRefPrices.csv` | **State-like**：`401` Reference Price、`402` Reference Forward Curve Price、`403` Reference FX Rate、`404` Reference Volatility Price、`405` Reference Auction Price | — | `401–405` 无常量与处理器，计入 `biz_unhandled_msg_type_total` |
| `Core_PRM_DailySummaryPositions` | `208 / 708` | `C2,C3` / `IOR_RefData` | `PrmDailySummaryPositions.csv` | **State-like**：`420` Open Interest、`421` Open Interest Band、`422` Position Band、`423` Warrant Band、`424` Trading Volume | — | `420–424` 无常量与处理器，计入 `biz_unhandled_msg_type_total` |
| `Core_PRM_DailySummaryWarrants` | `209 / 709` | `C2,C3` / `IOR_RefData` | `PrmDailySummaryWarrants.csv` | **State-like**：`426` Warehouse Stock Movement | — | `426` 无常量与处理器，计入 `biz_unhandled_msg_type_total` |
