# LMEsource v4 行情接收服务（LME Market Data Receiver）方案设计文档

- **目标系统**：基于 C++ 与 ExaNIC X10 内核旁路（Kernel-Bypass）网卡的伦敦金属交易所（LME）UDP 组播行情接收、自动缺失发现与修补服务
- **协议基准**：
  1. *LMEsource v4 Developer Guide*（Version 1.1，以下简称 **《Developer Guide》**）
  2. *LMEsource Client Interface Specification*（Version 4.13，以下简称 **《Interface Spec》**）
  3. *LME Systems Connectivity Guide*（Version 5.4，以下简称 **《Connectivity Guide》**）
- **术语约定**：本文关键专业术语采用“中文（English）”对照表述，所有协议字段名、消息编号（`MsgType`）、枚举常量保留 LME 官方英文原文。
- **默认运行假设**：启动方式默认按**必须支持盘中任意时刻启动与重启（Intraday Start / Restart）**设计，同时兼容开盘前（Start of Day，00:30）启动；启动方式与 Line B 实际可用性列为待 Hong 最终确认事项（见第 13 章）。

---

## 目录

1. [目标与非目标（Goals & Non-Goals）](#1-目标与非目标goals--non-goals)
2. [三层架构与层间接口设计（Three-Layer Architecture & Interfaces）](#2-三层架构与层间接口设计three-layer-architecture--interfaces)
3. [配置驱动的频道订阅机制（Configuration-Driven Channel Subscription）](#3-配置驱动的频道订阅机制configuration-driven-channel-subscription)
4. [线程、内存与无锁队列模型（Threading, Memory & Queue Model）](#4-线程内存与无锁队列模型threading-memory--queue-model)
5. [每频道状态机设计（Per-Channel State Machine）](#5-每频道状态机设计per-channel-state-machine)
6. [缺失发现与修补全流程（Gap Detection & Recovery Workflows）](#6-缺失发现与修补全流程gap-detection--recovery-workflows)
7. [行情业务解析与订单簿重建规则（Business Parsing & Order Book Reconstruction）](#7-行情业务解析与订单簿重建规则business-parsing--order-book-reconstruction)
8. [配置体系与参数参考表（Configuration Tables & Timeout Parameters）](#8-配置体系与参数参考表configuration-tables--timeout-parameters)
9. [可观测性设计（Observability: Metrics, Logging & Alerting）](#9-可观测性设计observability-metrics-logging--alerting)
10. [容错与降级策略（Fault Tolerance & Graceful Degradation）](#10-容错与降级策略fault-tolerance--graceful-degradation)
11. [ExaNIC 接收复用边界（ExaNIC Reception Reuse Boundary）](#11-exanic-接收复用边界exanic-reception-reuse-boundary)
12. [测试与验证方案（Testing & Verification Plan）](#12-测试与验证方案testing--verification-plan)
13. [风险分析与待确认事项（Risks & Open Items）](#13-风险分析与待确认事项risks--open-items)

---

## 1. 目标与非目标（Goals & Non-Goals）

### 1.1 设计目标（Goals）

1. **ExaNIC X10 低延迟组播收包**：通过 ExaNIC SDK 直接从网卡 DMA 环形缓冲区（RX Ring Buffer）收取 LMEsource v4 的 UDP 组播以太网帧，获取硬件接收时间戳并展开为纳秒级 `timespec` 时间（参考 `exanic_receive_frame` 与硬件时间戳接口）。
2. **三层严格解耦架构**：将系统严格划分为**接收层（Reception Layer）**、**缺失修补层（Gap Detection & Recovery Layer）**、**行情业务层（Market Data Business Layer）**。层间仅通过明确定义的只读数据结构与无锁单生产者单消费者队列（SPSC Queue）交互，严禁职责越界。
3. **100% 配置驱动的频道订阅（零硬编码 IP）**：所有组播 IP 地址、UDP 端口、频道 ID（`Ch-ID`）、流角色（实时频道 `Realtime` / 刷新频道 `Refresh` / 灾备信号 `DR`）、线路标识（`Line A` / `Line B`）与跨频道参考数据依赖均由配置文件加载（依据《Connectivity Guide》§4.5、§6.4.2）。支持 Hong 当前的 18 个组播地址（覆盖 5 个频道）及未来任意新增频道，**新增已支持消息类型的频道或切换生产/测试环境只需修改配置文件，无需修改或重新编译代码**。
4. **双线等价仲裁与自动缺失发现**：同时监听每个频道的 `Line A` 与 `Line B` 组播流，采用不分主备的先到先处理（First-Come-First-Served, FCFS）策略，在消息序列号（Message Sequence Number）粒度完成去重、乱序重排、心跳尾包丢包探测与缺口发现（依据《Developer Guide》§2.1、§6.2.2、§6.2.3；《Interface Spec》§6.1、§6.2）。
5. **基于冗余线缓存与 RFS 快照的自动修补**：
   - 小缺口通过短期缓存队列（`Spool`）等待冗余线或乱序包自动补齐（依据《Developer Guide》§6.2.2.1 Approach 1）；
   - 超时未补齐的缺口与普通单频道大缺口，自动通过该频道对应的刷新服务（Refresh Service, RFS）周期性组播快照（约 45 秒一轮）与实时缓存流无缝拼接执行单频道局部重建（依据《Developer Guide》§6.3.2、§8.2；《Interface Spec》§6.4）；
   - 盘中迟启动（Late Connection）、客户端重启、实时流序列号重置（`Sequence Reset 100`）及灾备切换恢复，则清除全市场全部工具缓存，并订阅所有已订阅实时频道对应的刷新频道，按两阶段依赖顺序执行全市场 RFS 同步重建（依据《Interface Spec》§3.4.2、§6.4；《Developer Guide》§6.3.2.3.1、§8.1、§8.3、§8.4.1.1 第 4 步、§8.8）。
6. **参考数据优先与确定性建簿**：严格保证先完成参考数据频道（Reference Data Channel，如 `Core_Futures_RefData 115/615`、`Growth_Futures_RefData 135/635`）同步，再放行依赖它的订单簿与成交频道（依据《Developer Guide》§6.3.2.2.4、§7、§8.1）；准确维护 Level 1 最优价簿（`321 Top Of Book`）与 Level 2 15 档聚合订单簿（`322 Aggregate Order Book` 增量维护、隐式移位与 RFS 基准建簿，依据《Interface Spec》§4.3.1、§4.3.2、§7）。
7. **全场景高可用容错**：完整覆盖开盘前启动（00:30 Start of Day）、双次初始化、盘中启动/重启、LMEsource 日内停机重启（Intraday Restart）、单线组件故障切换（Component Failover）及主备数据中心站点故障切换（Site Failover，`DR Signal 105`——《Developer Guide》§8.8 指出从主站点关闭到 `DRStatus = 2` 广播可短至 5 分钟，客户端须以 5 分钟作为自身自动化站点切换准备动作的设计目标，准备动作须快于 5 分钟完成）（依据《Developer Guide》§8.1–§8.8；《Interface Spec》§2.2.4、§3.4.3）。

### 1.2 非目标与预留扩展点（Non-Goals & Extension Points）

1. **暂不实现 TCP 重传服务（Retransmission Service, RTS）**：本期不实现基于 TCP 的 RTS 登录（`101/102`）、心跳与区间重传请求（`201/202`）（《Developer Guide》§6.3.1；《Interface Spec》§3.5、§6.3）。仅在缺失修补层预留 `IRetransmissionClient` 抽象接口与配置项扩展槽位，不在本文展开 RTS 内部实现。
2. **暂不展开未订阅频道的专属业务模型**：Hong 当前订阅列表外的频道——如 Level 3 逐笔订单簿（`113/613`，`MsgType 323–326`）、盘中统计（`116/616`，`MsgType 352`）、非电子 Ring / Inter Office 行情与参考价/库存频道（`200/205/206/207/208/209` 等，`MsgType 303/304/310/328/340/342/350/401–426`）——接收层与缺失修补层已天然通用支持，行情业务层仅预留 `IMessageHandler` 与 `IOrderBookBuilder` 插件扩展点，不在一期展开具体业务规则。
3. **不包含 SFTP TIF 参考数据文件拉取与交易报单网关**：不涉及通过 UDG SFTP 拉取 XML 格式 `Tradable Instrument File (TIF)`，亦不涉及 LMEselect v10 FIX / Binary Partition 交易网关接入。

---

## 2. 三层架构与层间接口设计（Three-Layer Architecture & Interfaces）

### 2.1 总体分层架构视图

系统严格遵循单向数据流与职责隔离原则，自底向上分为**接收层**、**缺失修补层**、**行情业务层**，辅以旁路异步 I/O 与控制线程（负责 IGMP 组播组成员维护、异步落盘与监控指标暴露）：

```mermaid
flowchart TD
    subgraph NIC["硬件与内核网络栈 (Hardware & OS)"]
        EXA["ExaNIC X10 Port (DMA Ring)"]
        IGMP["Linux 内核网口 (IGMPv2/v3 Join/Leave)"]
    end

    subgraph L1["第一层：接收层 (Reception Layer)"]
        RX["ExaNicRxEngine: 收帧 + 硬件时间戳展开"]
        NET["Eth/VLAN/IPv4/UDP 剥离与长度校验"]
        RTR["配置驱动路由表: (dst_ip, dst_port) -> EndpointRoute"]
        RX --> NET --> RTR
    end

    subgraph Q1["层间边界 1 (Lock-Free SPSC)"]
        RAWQ["RawPacketEvent Ring Buffer"]
    end

    subgraph L2["第二层：缺失修补层 (Gap Detection & Recovery Layer)"]
        HDR["XDP PacketHeader(16B) & MsgHeader(4B) 切分校验"]
        COORD["RecoveryCoordinator: RefData 依赖门控 & SeqReset(100)/DR(105) 全市场协调"]
        ARB["Per-Channel Arbitrator: A/B 消息级去重 + 重排 + Spool"]
        RFS["RFS Synchronizer: 快照边界判定 + LastSeqNum(203) 追平"]
        RTS_EXT["IRetransmissionClient (预留 RTS 扩展位, 一期空实现)"]
        HDR --> COORD --> ARB
        ARB <--> RFS
        ARB -.-> RTS_EXT
    end

    subgraph Q2["层间边界 2 (Lock-Free SPSC)"]
        SEQE["SequencedEvent Ring Buffer (LifecycleEvent + OrderedRawMessage)"]
    end

    subgraph L3["第三层：行情业务层 (Market Data Business Layer)"]
        DISP["MsgType 分发器 + 小端/Null/隐含小数基础解码器"]
        REF["RefDataStore (300/301/302/305 & 合并工具映射)"]
        STATE["MarketStateTracker (311/312, 312 优先规则)"]
        BOOK1["L1 TopBook Builder (321 + 327)"]
        BOOK2["L2 15档 AggBook Builder (322 增量/快照 + 327)"]
        BOOK3["IOrderBookBuilder 扩展点 (预留 L3 323-326)"]
        TRD["Trade & Stats Processor (341 幂等去重 / 320 / 351)"]
        DISP --> REF & STATE & BOOK1 & BOOK2 & BOOK3 & TRD
    end

    subgraph OUT["下游输出与旁路服务 (Async Output & Control)"]
        PUB["标准化行情回调 / 共享内存总线 (SHM)"]
        LOG["异步日志与行情落地线程 (Async Logger)"]
    end

    EXA --> RX
    IGMP -. "交换机组播引流" .-> EXA
    RTR --> RAWQ --> HDR
    ARB --> SEQE --> DISP
    RFS --> SEQE
    REF & STATE & BOOK1 & BOOK2 & TRD --> PUB
    L2 -. "结构化恢复/告警事件" .-> LOG
    PUB -. "异步落盘队列" .-> LOG
```

### 2.2 三层职责、输入/输出与严禁事项矩阵

| 维度 | 第一层：接收层（Reception Layer） | 第二层：缺失修补层（Gap Detection & Recovery Layer） | 第三层：行情业务层（Market Data Business Layer） |
|---|---|---|---|
| **核心职责** | 1. 管理 ExaNIC 句柄与 RX DMA 缓冲区；<br>2. 管理配置组播地址的 IGMP 加组/退组套接字；<br>3. 轮询收帧并展开硬件时间戳；<br>4. 剥离 Ethernet/VLAN/IPv4/UDP 头，按配置路由表 O(1) 匹配 `(dst_ip, dst_port)`，输出 UDP 载荷及路由标签。 | 1. 校验 16 字节 XDP `PacketHeader` 与 4 字节 `MessageHeader` 消息边界；<br>2. 每频道独立执行实时流与刷新流的 `Line A/B` 消息级仲裁（去重、乱序缓存、缺口检测）；<br>3. 处理 2 秒心跳（存活监控 + 尾包丢失探测）；<br>4. 识别控制消息 `100`、`105`、`203`，执行小缺口等待与 RFS 快照同步追平；<br>5. 维护跨频道 `RefData` 就绪门控。 | 1. 接收有序原始消息与频道生命周期控制信号；<br>2. 按 `MsgType` 解析小端二进制业务字段，处理 `Null` 值、6 位隐含小数价格与分片消息拼接；<br>3. 维护合约参考数据（`300/301/302/305`）与市场状态（`311/312`）；<br>4. 维护与重建 L1 最优价簿（`321/327`）、L2 15 档聚合簿（`322/327`）及成交去重输出（`341/320/351`）。 |
| **输入（Input）** | 1. ExaNIC 原始以太网帧（`frame_buf`, `frame_len`, `hw_ts32`）；<br>2. 启动期解析的 `EndpointConfig` 订阅表。 | 1. 接收层投递的 `RawPacketEvent`；<br>2. 单调时钟滴答 `MonotonicNowNs`（驱动超时检测）。 | 缺失修补层投递的严格保序 `SequencedEvent`（含生命周期事件与单条原始业务消息字节流）。 |
| **输出（Output）** | `RawPacketEvent`（UDP 载荷字节流 + 硬件纳秒时间戳 + 逻辑频道 ID / `Ch-ID` / `StreamRole` / `LineId`）。 | `SequencedEvent`（`ChannelLifecycleEvent` 状态指令 + `OrderedRawMessage` 有序消息切片）及监控指标事件。 | 结构化领域行情对象（`L1Quote`, `L2BookSnapshot`, `TradeRecord`, `InstrumentMeta`, `MarketState`）。 |
| **严禁事项（Prohibited）** | 1. **严禁硬编码任何组播 IP 或端口**；<br>2. **严禁解析 XDP 16B 包头或任何 LME 消息头/消息体**；<br>3. **严禁做序列号判断、心跳识别、去重或缓存**；<br>4. **严禁在收包循环做 `malloc`、锁竞争或磁盘 I/O**。 | 1. **严禁解析业务消息字段**（不读 `MsgType >= 300` 的包体，不感知 `TradableInstrumentID`、价格、数量、`UpdateAction`）；<br>2. **严禁维护订单簿或参考数据表**；<br>3. **严禁写业务行情落地文件**；<br>4. **严禁调用 `exanic_*` 硬件接口**。 | 1. **严禁感知物理网络地址（IP/Port）或 `Line A/B` 线路来源**；<br>2. **严禁自行判断包序列号连续性、缓存乱序包或操作 RFS/RTS 状态机**；<br>3. **严禁在业务解析线程执行同步阻塞文件 `fflush`**。 |

### 2.3 层间接口与核心数据结构定义（C++ 契约规范）

#### 2.3.1 枚举与基础标识类型

```cpp
namespace lme::md {

// 逻辑频道内部紧凑索引（启动时按配置文件顺序分配 0 .. N-1，避免热路径哈希查找）
using LogicalChannelIndex = uint16_t;

// 数据流角色（对应 Interface Spec §2.1 & §3.4.3）
enum class StreamRole : uint8_t {
    Realtime = 0,   // 实时组播流（如 Ch-ID 111, 112, 115, 135）
    Refresh  = 1,   // 刷新快照组播流（如 Ch-ID 611, 612, 614, 615, 635）
    DrSignal = 2    // 灾备信号专用流（如 Ch-ID 81）
};

// 双线冗余标识（对应 Developer Guide §2.1，A/B 完全等价，仅用于监控统计）
enum class FeedLine : uint8_t {
    LineA = 0,
    LineB = 1
};

// 频道功能分类（用于跨频道参考数据依赖门控，Developer Guide §6.3.2.2.4）
enum class ChannelCategory : uint8_t {
    RefData      = 0,  // 承载其他频道依赖的参考数据（如 115/615, 135/635, 200/700）
    MarketData   = 1,  // 订单簿/成交/统计等行情频道（如 111/611, 112/612）
    TradeReplay  = 2,  // 仅含 Refresh 的全天成交重放频道（如 614, 634）
    DrControl    = 3   // 站点级灾备控制频道（如 81）
};

} // namespace lme::md
```

#### 2.3.2 边界一：接收层 $\rightarrow$ 缺失修补层（`RawPacketEvent`）

接收层完成 Ethernet（含可选 802.1Q VLAN 标签自动偏移识别）、IPv4（按 `IHL * 4` 计算变长 IP 头，校验 `protocol == IPPROTO_UDP` 及总长边界）与 UDP 头剥离后，提取精确的 UDP 载荷（避免将以太网最小 64 字节填充字节或末尾 4 字节 FCS 校验和混入载荷），封装为定长对齐的 `RawPacketEvent` 写入 SPSC 队列：

```cpp
namespace lme::md {

// Interface Spec §3.2：包最大长度 1500 字节（含组播头、包头与消息）
inline constexpr size_t kMaxUdpPayloadBytes = 1500;

struct alignas(64) RawPacketEvent {
    uint64_t            rx_hw_ns;             // ExaNIC 硬件接收时间戳（UTC 纳秒）
    LogicalChannelIndex logical_channel_idx;  // 归属的逻辑频道紧凑索引
    uint16_t            ch_id;                // LME 官方 Channel ID（如 111, 612, 81）
    uint16_t            payload_len;          // UDP 载荷精确字节数（由 UDP 头 uh_ulen - 8 得出）
    StreamRole          stream_role;          // Realtime / Refresh / DrSignal
    FeedLine            line_id;              // LineA / LineB（仅供单线健康统计，仲裁不偏置）
    uint32_t            src_ip_be;            // 源 IPv4（网络序，用于站点切换源网段观测）
    uint8_t             payload[kMaxUdpPayloadBytes]; // 原始 UDP 载荷（起始即为 XDP PacketHeader）
};

// 接收层向缺失修补层暴露的唯一输出契约
class IRawPacketSink {
public:
    virtual ~IRawPacketSink() = default;
    virtual bool tryPushRawPacket(const RawPacketEvent& pkt) noexcept = 0;
};

} // namespace lme::md
```

#### 2.3.3 边界二：缺失修补层 $\rightarrow$ 行情业务层（`SequencedEvent`）

缺失修补层负责解析并消费 16 字节 `XdpPacketHeader`（《Developer Guide》§3.2；《Interface Spec》§3.2.1），切分每条消息的 4 字节 `XdpMsgHeader`（`MsgSize` + `MsgType`），完成去重、排序与 RFS 同步追平后，以**单条有序消息或明确生命周期控制指令**的形式投递给行情业务层：

```cpp
namespace lme::md {

#pragma pack(push, 1)
// 仅在缺失修补层内部读取的传输层包头（16 字节，Little-Endian，Interface Spec §3.2.1）
struct XdpPacketHeader {
    uint16_t pkt_size;    // Offset 0: 含本包头的总字节数
    uint8_t  msg_count;   // Offset 2: 包内消息条数（0 表示 Heartbeat）
    char     filler;      // Offset 3: 填充字节
    uint32_t seq_num;     // Offset 4: 包内第 1 条消息的序列号
    uint64_t send_time;   // Offset 8: LMEsource 发送 UTC 纳秒时间戳
};
static_assert(sizeof(XdpPacketHeader) == 16, "XdpPacketHeader must be 16 bytes");

// 通用消息头（4 字节，Little-Endian，Interface Spec §3.3）
struct XdpMsgHeader {
    uint16_t msg_size;    // Offset 0: 本条消息总字节数（含本头）
    uint16_t msg_type;    // Offset 2: 消息类型编号（100..426）
};
static_assert(sizeof(XdpMsgHeader) == 4, "XdpMsgHeader must be 4 bytes");
#pragma pack(pop)

// 缺失修补层向业务层下发的频道与全市场生命周期控制事件类型
enum class LifecycleAction : uint8_t {
    None               = 0,
    MarkChannelStale   = 1, // 发生未决缺口或进入刷新前：下游须将该频道订单簿标记为 Stale 不可交易
    ResetChannelState  = 2, // 状态重置事件（按触发来源区分范围）：(i) 实时流收到 Sequence Reset(100) 触发时为“全市场重置”语义，重置全部字典与订单簿；(ii) 普通单频道缺口触发的 RFS 快照提交前下发时为单频道范围，仅清空该频道旧簿
    SnapshotBegin      = 3, // 开始连续投递某频道一整轮已校验无丢包的 RFS 快照消息流
    SnapshotCommit     = 4, // 本轮 RFS 快照投递完毕（携带 LastSeqNum），准备无缝衔接缓存实时流
    ChannelRecovered   = 5, // 实时追平完成，频道恢复 NORMAL 可信状态
    ResetAllMarketData = 6  // 收到 DRStatus=1(105) 或判定 LMEsource 日内重启：清空全市场含 RefData 在内的所有缓存
};

enum class MessageSource : uint8_t {
    Realtime        = 0,    // 来自实时流仲裁后的连续消息
    RefreshSnapshot = 1,    // 来自 RFS 完整快照周期内的消息
    Retransmission  = 2     // 预留：未来来自 RTS 补发的消息
};

// 缺失修补层投递至行情业务层的统一有序事件结构
struct alignas(64) SequencedEvent {
    bool                is_lifecycle_event;   // true: 控制指令；false: 有序业务消息
    LifecycleAction     lifecycle_action;     // 当 is_lifecycle_event == true 时有效
    MessageSource       msg_source;           // Realtime / RefreshSnapshot / Retransmission
    LogicalChannelIndex logical_channel_idx;  // 归属逻辑频道
    uint16_t            ch_id;                // 源物理 Ch-ID（如 112 或 612）
    uint32_t            msg_seq_num;          // 消息级序列号（SnapshotCommit 时存 LastSeqNum）
    uint64_t            pkt_send_time_ns;     // XdpPacketHeader.SendTime
    uint64_t            rx_hw_ns;             // ExaNIC 硬件接收时间戳
    uint16_t            msg_type;             // XdpMsgHeader.MsgType（业务层据此直接分发）
    uint16_t            msg_size;             // XdpMsgHeader.MsgSize（4 <= msg_size <= 1484）
    uint8_t             msg_bytes[kMaxUdpPayloadBytes - sizeof(XdpPacketHeader)]; // 含 4B XdpMsgHeader 的完整单条消息二进制体
};

} // namespace lme::md
```

> **`ResetChannelState` 的两类触发情形与清理范围边界**：
> 1. **情形 (i) —— 因实时流收到 `Sequence Reset (100)` 而下发（全市场重置语义，`msg_source == Realtime` 且 `msg_type == 100`）**：依据《Interface Spec》§3.4.2 与《Developer Guide》§8.4.1.1 第 4 步，缺失修补层在实时流收到有效的 `Sequence Reset (100)` 后，由全局协调器通知业务层执行**全市场重置**——清空全市场全部工具（all instruments traded in the Market）的全部缓存，涵盖 `RefData` 合约/工具字典（`300/301/302/305`）、市场状态（`311/312` 及覆盖标志）与全部 L1/L2 订单簿；同时订阅所有已订阅实时频道对应的 refresh 频道，各频道并行走 RFS 同步（严格遵守 §6.4 先 `RefData`、后行情频道的两阶段依赖顺序）。
> 2. **情形 (ii) —— 因普通单频道缺口触发 RFS 恢复而下发（单频道范围，`msg_source == RefreshSnapshot` 且 `msg_type == 203`）**：依据《Developer Guide》§8.2，普通单频道小缺口等待超时或单频道大缺口触发的 RFS 快照恢复仍严格保持**单频道局部范围**——在收齐该频道完整一轮 RFS 快照准备提交前下发，仅清空 `logical_channel_idx` 对应频道的旧簿与本频道关联状态，绝不清空 `RefData` 字典或其他正常频道。

#### 2.3.4 预留扩展点接口（RTS 与业务层插件接口）

```cpp
namespace lme::md {

// 【预留扩展位】缺失修补层内部的 TCP 重传客户端抽象（一期仅提供 NullRetransmissionClient）
class IRetransmissionClient {
public:
    virtual ~IRetransmissionClient() = default;
    virtual bool isAvailable() const noexcept = 0;
    virtual bool requestRetransmit(uint16_t ch_id, uint32_t begin_seq, uint32_t end_seq) noexcept = 0;
    virtual void onSiteFailoverCompleted() noexcept = 0; // 预留：DRStatus=2 切换备用站点 RTS IP
};

// 【预留扩展位】行情业务层订单簿构建器抽象（一期实现 L1TopBookBuilder 与 L2AggBookBuilder，预留 L3FullBookBuilder）
class IOrderBookBuilder {
public:
    virtual ~IOrderBookBuilder() = default;
    virtual void onChannelReset() noexcept = 0;
    virtual void onChannelStale() noexcept = 0;
    virtual void onOrderBookClear(uint64_t tradable_instrument_id, uint64_t time_of_event) noexcept = 0;
    virtual bool onBookMessage(uint16_t msg_type, MessageSource src,
                               const uint8_t* msg_bytes, uint16_t msg_size) noexcept = 0;
};

} // namespace lme::md
```

---

## 3. 配置驱动的频道订阅机制（Configuration-Driven Channel Subscription）

### 3.1 禁止硬编码 IP 的强制设计准则

根据《Connectivity Guide》§4.5 与 §6.4.2，LMEsource v4 在生产环境使用 `224.0.240.0/24`（Line A）、`224.0.241.0/24`（Line B）与 UDP 端口 `61000`；而在 Market Test B（UAT）环境使用 `224.0.230.0/24`（Line A）、`224.0.231.0/24`（Line B）与 UDP 端口 `51000`，且涵盖 Core、Growth、LBMA、Algo 四大产品套餐共二十余个逻辑频道。因此，本设计确立以下强制红线：

1. **源码零字面量约束**：接收层、缺失修补层、行情业务层的任何 `.h` / `.cpp` 文件中**严禁出现任何组播 IP 字符串（如 `"224.0.240.11"`）或固定端口号（如 `61000` / `51000`）**，亦不许用 `if/else` 分支写死特定频道名。
2. **全量表驱动路由**：启动阶段由配置加载器解析频道订阅表（Channel Table），生成只读路由映射表 `EndpointRouter`：以 `(dst_ip_be32, dst_port_be16)` 64 位组合键做开放寻址哈希查表（O(1) 常数时间，无虚函数、无字符串比较），命中则封装 `RawPacketEvent` 分发至目标逻辑频道，未命中的无关背景流量直接丢弃并计入 `unsubscribed_pkt_filtered` 指标。
3. **不绑定单一源 IP**：《Connectivity Guide》§4.5 明确指出，DC1 主站点与 DC2 备站点的**组播目的 IP 与端口完全相同**，但组播源 IP 不同（DC1 为 `213.86.73.131` / `.139`，DC2 为 `213.86.73.147` / `.155`）。因此路由匹配只按 `(dst_ip, dst_port)` 查表；若启用可选源网段白名单校验，必须在配置中同时列入 DC1 与 DC2 源子网，确保站点切换（Site Failover）无需重启或改配置。

### 3.2 ExaNIC 内核旁路收包与 IGMP 组播加组协同机制

ExaNIC 的 `exanic_receive_frame()` 通过硬件 DMA 旁路 Linux 内核协议栈直接收取到达物理网口的全部二层以太网帧，但**不会自动向接入交换机发送 IGMP 加组报文**。而在 LME CDC 或 LMEnet 网络中，交换机与路由器依赖 IGMP Snooping / PIM-SM（RP A `193.93.83.224`、RP B `193.93.83.225`，见《Connectivity Guide》§2.1）按需转发组播流。为此，接收层内部设计双平面协同机制：

1. **控制面（IGMP Membership Manager）**：在绑定于同一物理网口的 Linux 内核网络接口（如 `exanic2` 对应的内核接口名 `enpXsY`，由配置项 `igmp_interface` 指定）上创建一个辅助 UDP 控制套接字（Control Socket），遍历配置文件中所有 `enabled: true` 的组播条目调用 `setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, ...)` 触发内核持续响应交换机的 IGMP Query。
2. **内核零拷贝静默过滤**：为防止内核协议栈重复拷贝高速组播包消耗 CPU 或触发内核缓冲区丢包告警，在该辅助 UDP 控制套接字上挂载一条极简经典 BPF 过滤器（`SO_ATTACH_FILTER`，指令 `ret #0` 拒绝全部上送字节），使内核仅维护 IGMP 组成员状态，不向 socket 接收队列拷贝任何数据包；全部数据帧由 ExaNIC DMA 零开销独占读取。
3. **RFS 刷新流订阅的两种可配置模式（`rfs_subscription_mode`）**：
   - `on_demand`（按需动态加退组）：符合《Developer Guide》§6.3.2.2.2 与《Interface Spec》§6.4.3 字面规程——频道进入 `REFRESHING` 状态时通过控制线程对 Refresh 组播 IP 执行 `IP_ADD_MEMBERSHIP`，收到 `Refresh Complete (203)` 追平后执行 `IP_DROP_MEMBERSHIP`，节省接入带宽。
   - `always_joined_soft_gate`（常驻加组 + 软件门控，**生产推荐默认项**）：启动时一次性加入所有已配置的 Realtime 与 Refresh 组播组，常态下缺失修补层直接软件忽略处于 `NORMAL` 态频道的 Refresh 包。该模式彻底消除了交换机 IGMP Join 传播延迟（数毫秒至数十毫秒）导致的错失快照首包问题，且 LMEsource 单频道 RFS 约 45 秒才发一轮快照，对万兆/千兆链路带宽占用极小。

### 3.3 配置文件格式完整示例（覆盖 Hong 现有 18 个地址 + 已确认订阅的 DR_Signal 频道）

以下采用结构清晰的 YAML 格式给出完整配置示例（每条组播端点均显式包含：**频道名 `channel_name`、`Ch-ID`、组播 IP `multicast_ip`、端口 `port`、`Realtime/Refresh` 流角色 `stream_role`、产品组 `product_group`、`Line A/B` 线路标识 `line`** 及启用开关 `enabled` 与跨频道参考数据依赖 `depends_on_ref`）：

```yaml
# /etc/lme-receiver/lme_receiver.yaml
exanic:
  device: "exanic2"                  # ExaNIC 设备名（exanic_acquire_handle 入参）
  rx_port: 0                         # 物理网口号（exanic_acquire_rx_buffer 入参）
  igmp_interface_ip: "10.x.x.x"      # 绑定该物理口的本地内核网口 IP（用于发送 IGMP Report）
  rfs_subscription_mode: "always_joined_soft_gate" # 可选: always_joined_soft_gate | on_demand

recovery_policy:
  startup_mode: "auto_intraday_safe" # 默认支持盘中启动/重启（先走 RFS 同步，若遇 00:30 SoD 100 自动切换）
  gap_arbitration_wait_ms: 50        # 小缺口等待冗余线补齐窗口
  max_small_gap_msgs: 128            # 小缺口最大消息数阈值，超出直接升级 RFS
  heartbeat_interval_ms: 2000        # LME 实时心跳标准间隔 2s（Interface Spec §2.2.2）
  line_silence_warn_ms: 6000         # 单线无包告警阈值（3 个心跳周期）
  channel_blackout_ms: 10000         # 双线全断判定阈值
  intraday_restart_blackout_ms: 30000 # 判定 LMEsource 日内停机重启的全频道静默阈值
  rfs_cycle_timeout_ms: 600000       # RFS 单轮已锚定周期同步超时（600s，从轮次锚点起算；2026-12-09 实测 705 刷新轮次精确 480s、IOR_RefData 700 约 150s，须覆盖一整轮并留余量）

# 逻辑频道元数据与依赖关系定义（Developer Guide §6.3.2.2.4 & §8.1）
logical_channels:
  - name: "Core_Futures_RefData"
    category: "RefData"
    product_group: "C1,C2,C3"
    depends_on_ref: ""               # 顶层参考数据频道，无前置依赖

  - name: "Growth_Futures_RefData"
    category: "RefData"
    product_group: "G1,G2,G3"
    depends_on_ref: ""               # 顶层参考数据频道，无前置依赖

  - name: "Core_FuturesL1_TopBook"
    category: "MarketData"
    book_level: "L1"
    product_group: "C1"
    depends_on_ref: "Core_Futures_RefData"

  - name: "Core_FuturesL2_AggBook"
    category: "MarketData"
    book_level: "L2"
    product_group: "C2"
    depends_on_ref: "Core_Futures_RefData"

  - name: "Core_Futures_TradeReplay"
    category: "TradeReplay"
    product_group: "C1,C2,C3"
    depends_on_ref: "Core_Futures_RefData"

  - name: "DR_Signal"
    category: "DrControl"
    product_group: "C1,C2,C3,G1,G2,G3,L1,A1"
    depends_on_ref: ""

# 组播订阅端点表（Channel Multicast Endpoints Table）
# 完整覆盖 Hong 的 5 个频道共 18 个生产 v4 地址 + 已确认订阅的 DR_Signal 双线地址
# 注：enabled 字段反映推荐全开状态；若需保持 Hong 原代码注释状态，仅将对应项改为 false 即可
endpoints:
  # 1. Core_FuturesL1_TopBook (Realtime 111 / Refresh 611)
  - { channel_name: "Core_FuturesL1_TopBook",   ch_id: 111, multicast_ip: "224.0.240.11", port: 61000, stream_role: "Realtime", product_group: "C1",       line: "A", enabled: true  }
  - { channel_name: "Core_FuturesL1_TopBook",   ch_id: 111, multicast_ip: "224.0.241.11", port: 61000, stream_role: "Realtime", product_group: "C1",       line: "B", enabled: true  }
  - { channel_name: "Core_FuturesL1_TopBook",   ch_id: 611, multicast_ip: "224.0.240.12", port: 61000, stream_role: "Refresh",  product_group: "C1",       line: "A", enabled: true  } # 待确认项：原代码注释，建议开启
  - { channel_name: "Core_FuturesL1_TopBook",   ch_id: 611, multicast_ip: "224.0.241.12", port: 61000, stream_role: "Refresh",  product_group: "C1",       line: "B", enabled: true  }

  # 2. Core_FuturesL2_AggBook (Realtime 112 / Refresh 612)
  - { channel_name: "Core_FuturesL2_AggBook",   ch_id: 112, multicast_ip: "224.0.240.13", port: 61000, stream_role: "Realtime", product_group: "C2",       line: "A", enabled: true  }
  - { channel_name: "Core_FuturesL2_AggBook",   ch_id: 112, multicast_ip: "224.0.241.13", port: 61000, stream_role: "Realtime", product_group: "C2",       line: "B", enabled: true  }
  - { channel_name: "Core_FuturesL2_AggBook",   ch_id: 612, multicast_ip: "224.0.240.14", port: 61000, stream_role: "Refresh",  product_group: "C2",       line: "A", enabled: true  } # 待确认项：原代码注释，强烈建议开启以防 B 线不可用
  - { channel_name: "Core_FuturesL2_AggBook",   ch_id: 612, multicast_ip: "224.0.241.14", port: 61000, stream_role: "Refresh",  product_group: "C2",       line: "B", enabled: true  }

  # 3. Core_Futures_RefData (Realtime 115 / Refresh 615)
  - { channel_name: "Core_Futures_RefData",     ch_id: 115, multicast_ip: "224.0.240.19", port: 61000, stream_role: "Realtime", product_group: "C1,C2,C3", line: "A", enabled: true  }
  - { channel_name: "Core_Futures_RefData",     ch_id: 115, multicast_ip: "224.0.241.19", port: 61000, stream_role: "Realtime", product_group: "C1,C2,C3", line: "B", enabled: true  }
  - { channel_name: "Core_Futures_RefData",     ch_id: 615, multicast_ip: "224.0.240.20", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3", line: "A", enabled: true  }
  - { channel_name: "Core_Futures_RefData",     ch_id: 615, multicast_ip: "224.0.241.20", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3", line: "B", enabled: true  }

  # 4. Growth_Futures_RefData (Realtime 135 / Refresh 635)
  - { channel_name: "Growth_Futures_RefData",   ch_id: 135, multicast_ip: "224.0.240.43", port: 61000, stream_role: "Realtime", product_group: "G1,G2,G3", line: "A", enabled: true  }
  - { channel_name: "Growth_Futures_RefData",   ch_id: 135, multicast_ip: "224.0.241.43", port: 61000, stream_role: "Realtime", product_group: "G1,G2,G3", line: "B", enabled: true  }
  - { channel_name: "Growth_Futures_RefData",   ch_id: 635, multicast_ip: "224.0.240.44", port: 61000, stream_role: "Refresh",  product_group: "G1,G2,G3", line: "A", enabled: true  }
  - { channel_name: "Growth_Futures_RefData",   ch_id: 635, multicast_ip: "224.0.241.44", port: 61000, stream_role: "Refresh",  product_group: "G1,G2,G3", line: "B", enabled: true  }

  # 5. Core_Futures_TradeReplay (仅 Refresh 614，无 Realtime)
  - { channel_name: "Core_Futures_TradeReplay", ch_id: 614, multicast_ip: "224.0.240.18", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3", line: "A", enabled: true  }
  - { channel_name: "Core_Futures_TradeReplay", ch_id: 614, multicast_ip: "224.0.241.18", port: 61000, stream_role: "Refresh",  product_group: "C1,C2,C3", line: "B", enabled: true  }

  # 6. DR_Signal (站点故障切换专用频道 Ch-ID 81，仅 Realtime 控制流，无 Refresh，Connectivity Guide §4.5)
  - { channel_name: "DR_Signal",                ch_id: 81,  multicast_ip: "224.0.240.1",  port: 61000, stream_role: "DrSignal", product_group: "ALL",      line: "A", enabled: true  }
  - { channel_name: "DR_Signal",                ch_id: 81,  multicast_ip: "224.0.241.1",  port: 61000, stream_role: "DrSignal", product_group: "ALL",      line: "B", enabled: true  }
```

### 3.4 新增频道与环境切换的“只改配置、不改代码”机制

1. **新增同类业务频道（零代码改动）**：例如后续需新增订阅 `Growth_FuturesL1_TopBook`（`131/631`，`224.0.240.35/.36` 与 `224.0.241.35/.36`）、`Growth_FuturesL2_AggBook`（`132/632`，`224.0.240.37/.38` 与 `224.0.241.37/.38`）或 `Algo_FuturesL2_AggBook`（`102/602`），只需在 `logical_channels` 增加频道项并指向对应的 `depends_on_ref`（如 `Growth_Futures_RefData`），在 `endpoints` 追加 4 行组播地址配置即可。接收层自动加入新组播组并路由，缺失修补层自动实例化独立 `ChannelArbitrator`，业务层自动按 `TradableInstrumentID` 建簿，**无需修改任何一行 C++ 代码**。
2. **切换至测试环境 Market Test B（零代码改动）**：只需替换配置文件，将组播网段改为 `224.0.230.x` / `224.0.231.x`、端口改为 `51000`（依据《Connectivity Guide》§6.4.2），程序二进制完全复用。
3. **新增含全新 `MsgType` 的频道（仅业务层插件扩展）**：接收层与缺失修补层与业务 `MsgType` 完全解耦，永远无需改动；即使某频道混入了业务层尚未注册处理器的 `MsgType`，业务层分发器也会利用通用消息头 `XdpMsgHeader.msg_size` 安全跳过并递增 `unhandled_msg_type_count` 计数，绝不破坏消息边界或影响其他消息处理。

---

## 4. 线程、内存与无锁队列模型（Threading, Memory & Queue Model）

### 4.1 四线程无锁流水线设计（CPU 绑核隔离）

为防止磁盘落盘、系统调用或跨频道锁竞争阻塞 ExaNIC 的 2MB 硬件接收 FIFO，系统采用 **4 个职责专一的常驻线程 + 全链路无锁 SPSC（Single-Producer Single-Consumer）环形队列**：

| 线程名称 | 所属架构层 | CPU 策略 | 核心循环与职责 |
|---|---|---|---|
| **1. `ExaNicRxThread`** | 接收层 | 独占隔离物理核（`isolcpus`），100% 忙轮询（Busy-Spin） | 紧凑循环调用 `exanic_receive_frame` $\rightarrow$ 展开硬件时间戳 $\rightarrow$ 剥离 Eth/IP/UDP 头 $\rightarrow$ 查 `EndpointRouter` $\rightarrow$ 写入 `RxToArbQueue`（SPSC）。无任何系统调用或分支阻塞。 |
| **2. `ArbRecoveryThread`** | 缺失修补层 | 独占隔离物理核，忙轮询 + 轻量纳米睡眠策略 | 单线程确定性消费 `RxToArbQueue` 并读取 `CLOCK_MONOTONIC` 时钟滴答 $\rightarrow$ 驱动全部已配置频道的 `ChannelArbitrator`、RFS 同步器与全局 `RecoveryCoordinator`（`RefData` 门控 + `Sequence Reset 100` / `DR 105` 全市场重置协调） $\rightarrow$ 输出 `SequencedEvent` 至 `ArbToBizQueue`（SPSC）。 |
| **3. `BizEngineThread`** | 行情业务层 | 独占隔离物理核 | 消费 `ArbToBizQueue` $\rightarrow$ 独占维护 `RefDataStore`、`MarketStateTracker`、`L1BookStore`、`L2BookStore`、`TradeDeduplicator`（单线程拥有全部领域状态，**零读写锁开销**） $\rightarrow$ 触发低延迟内存行情发布，并将格式化日志记录推入 `BizToLogQueue`（SPSC）。 |
| **4. `AsyncIoCtrlThread`** | 旁路控制与持久化 | 普通共享核，`epoll` / 定时唤醒 | 1. 消费 `ArbToLogQueue` 与 `BizToLogQueue` 批量写入磁盘（异步落盘，彻底消除热路径 `fflush` 抖动）；<br>2. 执行 IGMP 控制套接字管理；<br>3. 暴露共享内存/HTTP Prometheus 监控指标与接收运维重同步指令。 |

> **设计依据与优势**：将全部频道（5 个乃至 20 个频道）的缺失修补统一放在单个 `ArbRecoveryThread` 中串行驱动，不仅使 `ExaNicRxThread` 只需向**唯一一条** SPSC 队列写数据（消除多消费者竞争与缓存行伪共享 False Sharing），而且使跨频道协同——如 `Core_Futures_RefData (115)` 对 `Core_FuturesL2_AggBook (112)` 的就绪门控（《Developer Guide》§6.3.2.2.4）以及 `Sequence Reset (100)` 与 `DR Signal (81)` 对全市场缓存的原子清理与全频道重同步协调（《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1、§8.8）——天然在单线程内无锁、无竞态完成。当未来接入超高吞吐的 L3 全市场频道时，只需按产品组（Core vs Growth）将流水线水平分片为两组独立 `Arb + Biz` 线程即可。

### 4.2 预分配内存池与零动态分配（Zero-Malloc Hot Path）

1. **层间 SPSC 环形缓冲区（Ring Buffer）**：
   - `RxToArbQueue`：容量 `65,536` 槽位（$2^{16}$，约可缓冲突发峰值下数百毫秒流量），每槽位 `sizeof(RawPacketEvent) ≈ 1536 Bytes`，启动时一次性在 HugePage（大页内存）或 `mlockall` 锁定物理内存中连续分配（约 96 MB），读写索引按 64 字节 Cache Line 对齐隔离。
   - `ArbToBizQueue`：容量 `65,536` 槽位，存放 `SequencedEvent`（约 96 MB）。
2. **缺失修补层 `Spool` 与 RFS 快照内存池（Slab Pool）**：
   - 实时缺口/同步缓存池（`RealtimeMessageSpool`）：当频道处于 `GAP_WAIT`（最长约 50–200 ms）或 `REFRESHING`（最长约 45–90 s 等待一至两轮 RFS 快照）时，必须缓存期间到达的所有实时消息（《Developer Guide》§6.3.2.2.2 Step 1）。按单频道缓存上限 `262,144` 条消息预分配定长块池（Slab Arena），以消息序列号 `msg_seq_num` 建立定长环形槽位索引（`slot = msg_seq_num & (Capacity - 1)`，辅以区间树/位图标记有效位），实现 O(1) 插入、O(1) 按序列号去重与 O(1) 连续出队。
   - RFS 快照暂存池（`RfsSnapshotBuffer`）：单轮 RFS 快照（如全市场合约定义 `301/302` 或 15 档订单簿 `322`）通常为数千至数万条消息，预分配专属连续字节缓冲区（如每频道 16 MB Arena），收到 `Refresh Complete (203)` 提交或遇丢包放弃时仅需将写指针归零（O(1) 回收）。

---

## 5. 每频道状态机设计（Per-Channel State Machine）

### 5.1 三类频道流拓扑模式

针对配置文件中的不同频道形态，状态机支持三种流拓扑模式：

1. **`DualStream`（实时 + 刷新双流配对模式）**：如 `Core_Futures_RefData (115/615)`、`Growth_Futures_RefData (135/635)`、`Core_FuturesL1_TopBook (111/611)`、`Core_FuturesL2_AggBook (112/612)`。具备完整的实时仲裁与 RFS 快照恢复能力。
2. **`RefreshOnly`（纯刷新重放模式）**：如 `Core_Futures_TradeReplay (614)`（《Interface Spec》附录 D §12.1）。无实时流，仅在启动追平、L1/L2 发生过 RFS 恢复需补齐遗漏的 `341` 成交、或定时对账时执行一轮完整快照采集（等周期边界 $\rightarrow$ 收齐至 `203` $\rightarrow$ 投递业务层幂等去重 $\rightarrow$ 进入 `IDLE_SYNCED` 休眠忽略后续重复轮次）。
3. **`RealtimeOnly`（纯实时/控制流模式）**：如 `DR_Signal (81)`，或用户显式在配置中关闭 `611` Refresh 的降级版 L1 频道。无 RFS 流，依靠双线仲裁与业务消息自愈。

### 5.2 每频道核心状态机图（`DualStream` 标准模式）

```mermaid
stateDiagram-v2
    [*] --> INIT
    INIT --> WAIT_REF_DEP : 启动且配置了 depends_on_ref 尚未就绪
    INIT --> REFRESHING_BOUNDARY : 启动无前置依赖 (默认盘中安全启动)

    WAIT_REF_DEP --> REFRESHING_BOUNDARY : 父 RefData 频道达成 REF_DATA_READY

    state REFRESHING {
        REFRESHING_BOUNDARY --> REFRESHING_COLLECTING : RFS 收到首条 Heartbeat 或首条 Refresh Complete(203)
        REFRESHING_COLLECTING --> REFRESHING_BOUNDARY : RFS 检测到序列号缺口 (无重传, 丢弃本轮等下一轮)
    }

    REFRESHING_COLLECTING --> CUTOVER : RFS 收到完整轮次的 Refresh Complete(203, LastSeqNum)
    REFRESHING --> REFRESHING_BOUNDARY : 实时流收到 Sequence Reset(100) (全市场重置, 各频道并行进入 REFRESHING_BOUNDARY)

    CUTOVER --> NORMAL : 裁剪实时缓存(<=LastSeqNum)后剩余缓存连续追平完毕
    CUTOVER --> GAP_WAIT : 剩余实时缓存首条 seq > LastSeqNum + 1 (存在未决缺口)

    NORMAL --> GAP_WAIT : 实时流 pkt.SeqNum > nextSeqNum 或 Heartbeat.SeqNum >= nextSeqNum (小缺口)
    NORMAL --> REFRESHING_BOUNDARY : 本频道超大缺口(>阈值, 单频道RFS) 或 实时流收到 Sequence Reset(100) (全市场重置, 各频道并行进入 REFRESHING_BOUNDARY)

    GAP_WAIT --> NORMAL : 冗余线在超时前补齐 [nextSeqNum..gap_end] 并排空连续 Spool
    GAP_WAIT --> REFRESHING_BOUNDARY : 缺口等待超时(gap_arbitration_wait_ms) 或 Spool 满

    NORMAL --> HALTED_DR : 全局收到 DR Signal(105) DRStatus=1
    GAP_WAIT --> HALTED_DR : 全局收到 DR Signal(105) DRStatus=1
    REFRESHING --> HALTED_DR : 全局收到 DR Signal(105) DRStatus=1

    HALTED_DR --> WAIT_REF_DEP : 全局首次收到 DRStatus=2 (有前置 RefData 依赖)
    HALTED_DR --> REFRESHING_BOUNDARY : 全局首次收到 DRStatus=2 (自身为 RefData 频道)
```

### 5.3 状态转移规则详表

| 当前状态 | 触发事件 / 守卫条件 | 执行动作（缺失修补层 & 下发生命周期事件） | 下一状态 | 规范依据 |
|---|---|---|---|---|
| `INIT` | 进程启动，该频道 `depends_on_ref` 非空且父频道未就绪 | 开始在 `realtime_spool` 缓存本频道实时消息，暂不启动 RFS 提交 | `WAIT_REF_DEP` | 《Developer Guide》§6.3.2.2.4、§8.1 |
| `INIT` | 进程启动，无未就绪依赖（如 `RefData 115/135` 自身） | 下发 `MarkChannelStale`；持续缓存实时流；开启 RFS 流寻找快照周期起点 | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.3.2.2.2、§8.1 |
| `WAIT_REF_DEP` | 父 `RefData` 频道首次进入 `NORMAL`（广播 `REF_DATA_READY`） | 开启本频道 RFS 流寻找完整快照周期起点（期间实时流已在缓存） | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.3.2.2.4 |
| `REFRESHING_BOUNDARY` | RFS 流收到 `Heartbeat (MsgCount=0)` 或收到 `Refresh Complete (203)` | 清空 `rfs_snapshot_buffer`；锚定 RFS 期望序列号（收到 `203` 则设为 `seq_203 + 1`），准备接收下一轮首条快照数据 | `REFRESHING_COLLECTING` | 《Developer Guide》§6.3.2.2.3 Case 1 & 2 |
| `REFRESHING_BOUNDARY` | RFS 流收到普通业务消息（非 HB、非 `203`） | 判定正处于半截快照周期中，**全部丢弃**，继续等待本轮末尾的 `203` | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.3.2.2.3 Case 3 |
| `REFRESHING_COLLECTING` | RFS 双线仲裁后仍存在无法补齐的序列号缺口 | RFS 无重传，立即清空 `rfs_snapshot_buffer`，递增 `rfs_cycle_aborted` 指标，退回等下一轮 `203` 边界 | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.3.2.2.4；《Interface Spec》§6.4.4 |
| `REFRESHING_*` | 刷新中途任一实时流收到非重复的 `Sequence Reset (100)` | 触发**全市场重置**：协调器下发全市场范围的 `ResetChannelState`（清除全市场全部工具的 `RefData` 字典、市场状态与全部 L1/L2 订单簿）；丢弃各频道当前已收集的 RFS 快照并清空早于该 Reset 的实时缓存，各频道置 `nextSeqNum = NewSeqNo (1)`；订阅全部已订阅实时频道对应的 refresh 频道，各频道并行进入 `REFRESHING_BOUNDARY` 重走两阶段 RFS 同步（先提交 `RefData`、后放行行情频道） | `REFRESHING_BOUNDARY` | 《Interface Spec》§3.4.2；《Developer Guide》§6.3.2.3.1、§8.4.1.1 第 4 步 |
| `REFRESHING_COLLECTING` | RFS 连续无缺口收到 `Refresh Complete (203)` | 记录 `LastSeqNum`；向业务层依次下发单频道范围的 `ResetChannelState`（仅清空该频道旧簿）$\rightarrow$ `SnapshotBegin` $\rightarrow$ 全部 `rfs_snapshot_buffer` 消息 $\rightarrow$ `SnapshotCommit(LastSeqNum)`；关闭/门控 RFS 流 | `CUTOVER` | 《Developer Guide》§6.3.2.2.2 Steps 3–5；《Interface Spec》§6.4.3 |
| `CUTOVER` | 丢弃 `realtime_spool` 中 `seq <= LastSeqNum` 消息（保留 `100`）；检查剩余消息 | 置 `nextSeqNum = (LastSeqNum == 0 ? 1 : LastSeqNum + 1)`；按序投递从 `nextSeqNum` 起连续的缓存消息并推进 `nextSeqNum`。若无断档则下发 `ChannelRecovered` | `NORMAL`（若存在断档则入 `GAP_WAIT`） | 《Developer Guide》§6.3.2.2.2 Steps 6–7、§6.3.2.2.3 Note |
| `NORMAL` | 实时包/心跳揭示缺口，且缺口跨度 `<= max_small_gap_msgs` | 将超前消息存入 `realtime_spool`；记录缺口起点与发现时间戳（小缺口不立即打断，等待冗余线微秒/毫秒级到达） | `GAP_WAIT` | 《Developer Guide》§6.2.2.1 Approach 1 |
| `NORMAL` | 实时缺口跨度 `> max_small_gap_msgs`（普通单频道大缺口） | 下发 `MarkChannelStale`；超前消息继续入 `realtime_spool`；直接开启该频道单通道日内 RFS 快照同步 | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.3.2、§8.2 |
| `NORMAL` | 任一实时流收到非重复的 `Sequence Reset (100)` | 触发**全市场重置**：协调器下发全市场范围的 `ResetChannelState`（清除全市场全部工具的 `RefData` 字典、市场状态与全部 L1/L2 订单簿）；清空各频道 `realtime_spool` 并置 `nextSeqNum = NewSeqNo (1)`；订阅全部已订阅实时频道对应的 refresh 频道，各频道并行进入 `REFRESHING_BOUNDARY` 按两阶段依赖顺序执行 RFS 同步 | `REFRESHING_BOUNDARY` | 《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步 |
| `GAP_WAIT` | 冗余线补齐缺口，使 `realtime_spool` 在 `nextSeqNum` 处连续 | 循环弹出并向业务层投递所有连续消息，直至遇到下一个缺口（留 `GAP_WAIT`）或 `spool` 排空（回 `NORMAL`） | `NORMAL` 或 `GAP_WAIT` | 《Developer Guide》§6.2.2.1 & Appendix A |
| `GAP_WAIT` | 等待时间超过 `gap_arbitration_wait_ms`（且预留 RTS 不可用） | 下发 `MarkChannelStale`；递增 `gap_escalated_to_rfs` 计数；开启该频道单通道日内 RFS 刷新 | `REFRESHING_BOUNDARY` | 《Developer Guide》§6.2.2.1、§8.2 |
| 任意状态 | `DR Signal (81)` 收到 `MsgType=105, DRStatus=1` | 全局协调器下发一次 `ResetAllMarketData`；清空所有频道实时与刷新缓存，挂起 RFS 同步 | `HALTED_DR` | 《Developer Guide》§8.8；《Interface Spec》§3.4.3 |
| `HALTED_DR` | `DR Signal (81)` **首次**收到 `MsgType=105, DRStatus=2` | 解除挂起，严格按迟启动流程先同步 `RefData` 频道，再同步其余行情频道（忽略当日后续周期性重复的 `DRStatus=2`） | `REFRESHING_BOUNDARY` 或 `WAIT_REF_DEP` | 《Developer Guide》§8.8；《Interface Spec》§3.4.3 |

---

## 6. 缺失发现与修补全流程（Gap Detection & Recovery Workflows）

### 6.1 双线仲裁（Line Arbitration）与消息级去重/缺口检测算法

#### 6.1.1 为什么必须在“消息级”而非“包级”仲裁

《Developer Guide》§2.1 与《Interface Spec》§6.2 明确指出：`Line A` 与 `Line B` 发布的业务消息内容与顺序完全一致，但**两线的装包边界（Packet Framing）不保证相同**（例如 `Line A` 第 3 包为 `SeqNum=10, MsgCount=3` 含消息 `10, 11, 12`；而 `Line B` 第 3 包为 `SeqNum=9, MsgCount=4` 含消息 `9, 10, 11, 12`）。同时，`Line A` 不保证比 `Line B` 更快。

因此，缺失修补层在收到 `Line A` 或 `Line B` 任一数据包时，完全不区分主备优先级，统一按 16 字节包头中的 `pkt_seq = PacketHeader.SeqNum` 与 `msg_count = PacketHeader.MsgCount` 执行如下精确判定：

1. **包结构合法性预检**：
   - 校验 `payload_len >= sizeof(XdpPacketHeader) (16)`，且 `pkt_hdr.pkt_size == payload_len`（防止截断包或畸形帧）及 `pkt_hdr.pkt_size <= 1500`（《Interface Spec》§3.2）。
   - 若 `msg_count > 0`，先做一次轻量级消息边界扫描：从偏移 `16` 起循环累加 `msg_hdr.msg_size` 共 `msg_count` 次，校验 `msg_hdr.msg_size >= 4` 且最终偏移精确等于 `pkt_hdr.pkt_size`（单条消息永不跨包分片，《Developer Guide》§3.1）。校验失败则丢弃该包并记录 `corrupt_xdp_pkt_count`，由另一条冗余线无缝补齐。
2. **心跳包分支（`msg_count == 0`）**：
   - 心跳包 `pkt_size == 16, msg_count == 0`，**绝不递增 `nextSeqNum`**（《Developer Guide》§3.3；《Interface Spec》§3.4.1）。
   - 更新对应线路 `last_rx_mono_ns[line_id]`，清零单线静默计时。
   - **心跳暴露尾包丢失（Tail-Loss Detection）**：由于心跳包头的 `SeqNum` 等于该频道上一条已发送消息的序列号，当频道已完成初始化（`nextSeqNum > 1`）且当前处于 `NORMAL` 态时：
     - 若 `pkt_seq == nextSeqNum - 1`：说明最新一条消息已收齐，双端完全同步；
     - 若 `pkt_seq < nextSeqNum - 1`：说明这是慢速线路迟到的旧心跳，直接忽略；
     - 若 **`pkt_seq >= nextSeqNum`**：说明 LMEsource 已发送了序列号在 `[nextSeqNum, pkt_seq]` 区间内的消息，而本端双线均未收到且后续暂无新行情触发包头比对（即《Developer Guide》§6.2.3 表中 `103` 丢包后收到 `103 (Heartbeat)` 的典型场景）！立即登记缺口 `[nextSeqNum, pkt_seq]`，进入 `GAP_WAIT` 启动缺口计时器。
3. **数据包分支（`msg_count > 0`）**：
   - 先扫描包内是否含 `Sequence Reset (MsgType = 100)`：若有，按 §6.6 优先执行每频道 A/B 双线去重判定；确认有效后，实时流上的 `100` 交由全局协调器触发全市场重置并订阅全部已订阅实时频道对应的 refresh 频道（依据《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步），刷新流上的 `100` 则仅重置该频道当前轮 RFS 快照缓冲。
   - **整包重复快速跳过（O(1)）**：包内最后一条消息的序列号为 `last_msg_seq = pkt_seq + msg_count - 1`。若 `pkt_seq + msg_count <= nextSeqNum`（等价于 `last_msg_seq < nextSeqNum`），整包均为已处理过的重复消息，直接递增 `dup_pkt_skipped` 返回（《Developer Guide》§6.2.2；《Interface Spec》§6.1）。
   - **包含期望序列号（`pkt_seq <= nextSeqNum < pkt_seq + msg_count`，含首尾精确命中与异构装包部分重叠）**：
     遍历包内第 `i = 0 .. msg_count - 1` 条消息（对应消息序列号 `cur_seq = pkt_seq + i`）：
     - 若 `cur_seq < nextSeqNum`：因两线异构装包产生的部分重复消息，跳过并递增 `dup_msg_skipped`；
     - 若 `cur_seq == nextSeqNum`：向 `ArbToBizQueue` 投递 `OrderedRawMessage`，并将 `nextSeqNum` 加 `1`！
     包内遍历结束后，立即检查 `realtime_spool` 头部是否存在等于新 `nextSeqNum` 的已缓存消息，若有则连续排空直至 `spool` 为空或遇到下一处断档。
   - **超前乱序或缺口（`pkt_seq > nextSeqNum`）**：
     检测到序列号缺口 `[nextSeqNum, pkt_seq - 1]`！将包内全部 `msg_count` 条消息按各自的 `cur_seq = pkt_seq + i` 拆解存入 `realtime_spool`（若某 `cur_seq` 已在 `spool` 中则自动去重丢弃），并按缺口跨度走 §6.2 或 §6.3 修补分支。

### 6.2 小缺口处理（Small Gap — 冗余线微突发重排与等待）

《Developer Guide》§6.2.2.1 给出了两种缺口处理策略：**Approach 1（先等待冗余线路或乱序包补齐，超时再请求恢复）** 与 **Approach 2（检测即刻发重传请求）**。由于本期不启用 RTS，本设计采用 **Approach 1** 并针对多缺口并发场景做严密约束：

1. **等待窗口与多缺口跟踪**：当检测到缺口 `gap_len = pkt_seq - nextSeqNum <= max_small_gap_msgs`（默认 `128` 条）时，频道进入 `GAP_WAIT`，记录当前阻塞点 `missing_begin = nextSeqNum` 的首次缺口发现时间 `gap_start_mono_ns`。在等待期间到达的所有后续实时包（来自 Line A 或 Line B）均拆分为单条消息写入 `realtime_spool`。若等待期间又出现第二个、第三个不连续缺口，`realtime_spool` 按 `msg_seq_num` 精确记录每一处空洞，且**绝不跨过未补齐的 `nextSeqNum` 向下游业务层释放任何超前消息**（严格遵守《Developer Guide》§6.2.2.1 注意事项第 2 条：只能处理 `spool` 中连续的一系列消息）。
2. **冗余线秒补恢复（零损无感）**：正常双线冗余或交换机微突发乱序通常在数十微秒至数毫秒内由另一条线路补上缺失的 `nextSeqNum`。一旦补齐，立即按序排空 `realtime_spool` 中所有连续区间：
   - 若 `realtime_spool` 完全排空，状态无感切回 `NORMAL`，下游业务层完全不感知此次单线丢包；
   - 若排空至下一处未补齐的空洞 `nextSeqNum'`，则将 `gap_start_mono_ns` 更新为该空洞的首次发现时间，继续留在 `GAP_WAIT` 检查超时。
3. **超时升级 RFS（及未来 RTS 挂载位）**：`ArbRecoveryThread` 每毫秒检查处于 `GAP_WAIT` 频道的 `now_ns - gap_start_mono_ns`：
   - 若超过 `gap_arbitration_wait_ms`（默认 `50 ms`）：先调用预留接口 `rts_client_->isAvailable()`（一期恒返回 `false`）；不可用时立即下发 `MarkChannelStale` 保护下游风控，并转入 `REFRESHING_BOUNDARY`，通过该频道的 RFS 刷新流执行单频道日内快照恢复（《Developer Guide》§6.2.2.1 第 5 条、§8.2）。

### 6.3 大缺口与 RFS 快照修补流程（Large Gap & RFS Snapshot Recovery）

当实时缺口跨度超过 `max_small_gap_msgs`（如进程短暂停顿导致成百上千条消息缺失），或小缺口等待超时后，启动 RFS 快照修补（《Developer Guide》§6.3.2.2；《Interface Spec》§6.4.3）。完整交互时序如下：

```mermaid
sequenceDiagram
    participant RT as 实时流 (Line A+B)
    participant RFS as 刷新流 RFS (Line A+B)
    participant ARB as 缺失修补层 (ChannelArbitrator)
    participant BIZ as 行情业务层 (BusinessEngine)

    RT->>ARB: 发现大缺口或小缺口等待超时 (nextSeqNum 断档)
    ARB->>BIZ: SequencedEvent(MarkChannelStale)
    Note over ARB: 状态 -> REFRESHING_BOUNDARY, 实时消息持续入 realtime_spool
    RFS->>ARB: 收到半截快照业务包 (非 HB, 非 203)
    Note over ARB: 处于周期中途, 全部丢弃
    RFS->>ARB: 收到第一条 Refresh Complete(203) 或空闲期 Heartbeat
    Note over ARB: 锁定快照起点边界 -> REFRESHING_COLLECTING
    RFS->>ARB: 下一轮快照消息流 (经 RFS A/B 仲裁连续无缺口)
    Note over ARB: 暂存于 rfs_snapshot_buffer (防止中途丢包污染业务层)
    RFS->>ARB: 收到第二条 Refresh Complete(203, LastSeqNum = K)
    ARB->>BIZ: SequencedEvent(ResetChannelState, 单频道旧簿清理)
    ARB->>BIZ: SequencedEvent(SnapshotBegin)
    ARB->>BIZ: 按序批量投递 rfs_snapshot_buffer 全部快照消息
    ARB->>BIZ: SequencedEvent(SnapshotCommit, LastSeqNum = K)
    Note over ARB: 关闭/门控 RFS 流; 丢弃 realtime_spool 中 seq <= K 的消息(保留100)
    ARB->>BIZ: 投递 realtime_spool 中 seq >= K + 1 的连续实时消息
    ARB->>BIZ: SequencedEvent(ChannelRecovered)
    Note over ARB: nextSeqNum 追平实时流 -> 恢复 NORMAL 态
```

**关键边界细节设计**：
1. **RFS 周期起点的全部 3 种情形处理**（严格遵循《Developer Guide》§6.3.2.2.3）：
   - **情形 1（首包为 Heartbeat）**：说明刷新流正处于两轮快照之间的空闲期，随后到达的第一条非 Heartbeat 消息即为完整快照起点，收至第一条 `Refresh Complete (203)` 即完成同步（最快仅需 ≤ 45 秒）。
   - **情形 2（首包即为 `Refresh Complete 203`）**：忽略该条 `203` 及随后的 Heartbeat，下一条非 Heartbeat 消息为完整快照起点，收至第二条 `Refresh Complete (203)` 完成同步。
   - **情形 3（首包为普通快照数据）**：正处于某轮快照半途，丢弃本轮剩余全部消息直至看见第一条 `Refresh Complete (203)`；注意规范特别提示**两轮快照间隔 ≤ 2 秒时可能不发 Heartbeat 而紧接着发送下一轮快照**，因此只要收到第一条 `203` 即刻进入 `REFRESHING_COLLECTING`，无需等待 Heartbeat，收至第二条 `203` 完成同步（最坏耗时 < 2 × 45s = 90 秒）。
2. **`LastSeqNum == 0` 特殊情形**（《Developer Guide》§6.3.2.2.3 注释）：开盘前或尚无实时业务的频道，RFS 返回的 `Refresh Complete (203)` 中 `LastSeqNum` 可能为 `0`，同时实时频道仅发送 `SeqNum = 1` 的 Heartbeat。此时判定对应实时频道尚未发布业务消息，将实时 `nextSeqNum` 设为 `1`（若此前已处理过 `SeqNum = 1` 的 `Sequence Reset 100` 则保持 `2`），不得误判丢包。
3. **RFS 自身丢包处理**：RFS 同样启用 `Line A + Line B` 双线仲裁，最大程度吸收单线丢包；若双线同时丢包导致 RFS 序列号断档，因 RFS 无重传服务（《Interface Spec》§6.4.4），立即清空 `rfs_snapshot_buffer`（绝不向业务层投递残缺快照），退回 `REFRESHING_BOUNDARY` 等待约 45 秒后的下一轮快照。
4. **单频道局部刷新原则**：日内运行期间若仅某一个行情频道（如 `Core_FuturesL2_AggBook 112`）出现不可恢复的普通缺口（小缺口等待超时或单频道大缺口，非 `Sequence Reset 100` 触发），**只对该频道单独执行 RFS 刷新（`612`）**，仅清空该频道旧簿，不影响 `RefData` 或 `L1` 等其他正常频道（《Developer Guide》§8.2）；同时若该频道为电子行情频道（`111` 或 `112`），因 `611`/`612` 快照不含 `341 Market Data Trade`（《Interface Spec》附录 D 注释），协调器同步唤醒一次 `Core_Futures_TradeReplay (614)` 补齐缺口期间可能遗漏的成交记录。**边界说明**：本条单频道局部刷新严格限定于非 `100` 触发的普通单频道缺口；一旦实时流收到 `Sequence Reset (100)`，则严禁只刷新单频道，必须按 §6.6 执行全市场重置并刷新所有已订阅实时频道（《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步）。

### 6.4 开盘前启动、迟启动（盘中启动）与客户端日内重启

1. **开盘前启动（Start of Day，建议 ≥ 00:30 伦敦时间）**（《Developer Guide》§2.3、§6.1、§8.5；《Interface Spec》§2.2.1）：
   - `00:00–00:30` 为维护窗口（Maintenance Window），LMEsource 可能间歇启停并偶发 `Sequence Reset (100)`；建议运维定时任务在 `00:30` 或略后启动，或即使提前启动也能自动兼容多次重置。
   - 若在 `00:30` LMEsource 启动前已监听，各频道首条消息将收到 `Sequence Reset (100)`，随后在 `RefData (115/135)` 连续收到 `300/301/302/305`，`00:45` 进入 Pre-Open 收到 `311/312/320`，`01:00` 进入 Uncrossing 与 Open 收到 `341/327/321/322`。
   - **开盘前二次启动容错（LMEsource Restarts before Market Open，《Developer Guide》§8.5）**：若首次 Start-of-Day 出错，LMEsource 会执行第二次 Start-of-Day 并在所有频道重发 `Sequence Reset (100)`。缺失修补层在实时流收到新的 `100` 后立即触发全市场重置——清空首次缓存、向业务层下发全市场范围的 `ResetChannelState` 重置全部字典（`RefData` 字典、市场状态及全部 L1/L2 订单簿），并订阅所有已订阅实时频道对应的 refresh 频道，按两阶段顺序无缝切入第二次初始化（《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步、§8.5）。
2. **迟启动 / 盘中启动与客户端应用重启（Late Connection / Client Application Restart）**（《Developer Guide》§6.3.2.2.4、§8.1、§8.3）：
   - 默认按盘中启动处理：启动时错过了 `00:30` 的 `Sequence Reset (100)` 与开盘参考数据流，所有频道实时消息立即进入各自的 `realtime_spool` 缓存。
   - **严格的两阶段依赖刷新顺序**：
     - **第一阶段（RefData 优先同步）**：`Core_Futures_RefData (615)` 与 `Growth_Futures_RefData (635)` 立即采集完整 RFS 快照并追平实时流（`115` / `135`），使业务层完整建立全部 `Outright (301)`、`Strategy (302)`、`Price Limits (305)` 与 `Contract (300)` 字典，置位各自的 `REF_DATA_READY = true`。
     - **第二阶段（订单簿与成交重放并行同步）**：门控解除后，`Core_FuturesL1_TopBook (611)`、`Core_FuturesL2_AggBook (612)` 与 `Core_Futures_TradeReplay (614)` 并行采集各自下一轮完整 RFS 快照并追平实时流（事实上，在等待第一阶段的同时，也可以提前在 `rfs_snapshot_buffer` 预采集快照，只要确保向业务层投递 `SequencedEvent` 的顺序严格晚于父 `RefData` 频道的 `SnapshotCommit` 即可，从而将总冷启动追平耗时从 $2 \times 45\text{s}$ 压缩至**单轮 $45\text{s}$ 左右**！）。

### 6.5 LMEsource 日内停机重启（Intraday Restart）

依据《Developer Guide》§8.6：若 LMEsource 在盘中因故障执行关闭再重启（关闭期间所有实时与刷新频道无任何流量及心跳，中断可能长达 1 小时），**重启后客户端绝不能依赖频道中一定会出现 `Sequence Reset (100)` 消息，必须走 RFS 快照重建**。本设计提供双重保障：

1. **自动静默恢复检测**：当全局 `RecoveryCoordinator` 监测到所有已启用频道同时发生双线断流（`CHANNEL_BLACKOUT`）持续超过 `intraday_restart_blackout_ms`（默认 `30 秒`），且 `DR Signal (81)` 未发出站点切换信号，自动将系统标记为 `UPSTREAM_BLACKOUT` 并下发 `MarkChannelStale`；一旦任意频道重新检测到有效组播包到达，协调器**不等 `Sequence Reset (100)`**，立即自动下发 `ResetAllMarketData` 清空全市场旧缓存，全频道重走 §6.4 的两阶段迟启动 RFS 重建流程。
2. **运维显式指令触发**：支持运维在收到 LME 官方重启完成通知（LMEselect news / 邮件 / 官网公告）后，通过本地控制接口或 `SIGUSR1` 信号主动触发 `force_full_resync` 全量清理与 RFS 重建。

### 6.6 `Sequence Reset (100)` 处理规程

综合《Interface Spec》§2.2.1、§3.4.2 与《Developer Guide》§6.1、§6.3.2.3.1、§8.4、§8.7：

1. **双线重复 `Sequence Reset (100)` 抑制**：由于 `Line A` 和 `Line B` 会各自发送一份相同的 `Sequence Reset (100)`，每频道记录最近一次处理的 `Sequence Reset` 包头特征 `(last_reset_pkt_seq, last_reset_send_time_ns)`。若在已触发重置且尚未推进新会话后续序列号窗口内收到另一条线同特征的 `Sequence Reset (100)`，直接判定为冗余线副本跳过，防止误清空刚从快线收到的新会话首包！
2. **全市场重置与全频道 RFS 同步衔接**（依据《Interface Spec》§3.4.2；《Developer Guide》§6.3.2.3.1、§8.4.1.1 第 4 步）：实时流收到有效的新 `Sequence Reset (100)` 时，忽略该消息自身序列号，将实时流期望序列号 `nextSeqNum` 重置为消息体中的 `NewSeqNo`（恒为 `1`），由全局协调器**清除全市场全部工具（all instruments traded in the Market）的全部缓存并向业务层下发全市场重置事件（全市场范围的 `ResetChannelState`，清空全部 `RefData` 字典、市场状态与全部 L1/L2 订单簿），同时订阅所有已订阅实时频道对应的 refresh 频道（Subscribe to the corresponding refresh channels of all subscribed real time multicast channels）**，各频道并行进入 `REFRESHING_BOUNDARY` 按 §6.4 先 `RefData`、后行情频道的两阶段依赖顺序执行 RFS 同步：
   - **具备对应 RFS 刷新流的实时频道**（含盘中、灾备恢复期及开盘初）：统一进入 `REFRESHING_BOUNDARY` 通过 RFS 快照同步当前市场状态，由 RFS 完成后的 `LastSeqNum` 权威锚定实时流后续序列号；若发生在开盘初尚无业务消息导致 RFS 返回 `LastSeqNum == 0`，则按 §6.3 第 2 条自然切回实时首包连续处理。
   - **纯实时无 RFS 控制频道**（如 `DR_Signal 81`）：重置 `nextSeqNum = 1` 后直接从首包开始连续处理；若首个后续包序列号大于期望值（如丢掉了首包直接收到 `SeqNum = 2`，《Developer Guide》§8.4.1.2），则走 `GAP_WAIT` 从冗余线恢复。
3. **刷新流上的 `Sequence Reset (100)`**（《Developer Guide》§8.7）：若在 RFS 刷新频道收到 `100`，清空当前 `rfs_snapshot_buffer`，重置该 RFS 流的期望序列号，重新等待完整快照周期。注意：**刷新流上的 `100` 只影响该轮快照，不触发全市场重置（全市场重置只由实时流上的 `100` 触发）**。
4. **并发全市场重置的幂等合并**：开盘前（Start of Day）或全局重置期间各实时频道都会各自发送 `Sequence Reset (100)`；多次全市场重置是严格幂等的——后续频道相继到达的 `100` 只会重置该频道自身 `nextSeqNum = 1`、重复清空本就已空的缓存并复用已在进行的 RFS 同步，`RecoveryCoordinator` 将同一重置窗口内各频道并发的 `100` 合并为一次全市场重同步，绝不会造成重复建簿或状态错乱。
5. **消除 `RefData` 与 `L1/L2` 字典失步**：由于实时流 `100` 触发的是全市场同步重置，`RefData` 字典与 `L1/L2` 订单簿及状态字典会同时清空，再严格按 `RefData` 优先的两阶段顺序经 RFS 重建，从根本上消除了“只重置 `RefData` 频道而 `L1/L2` 仍持有旧合约/工具字典”的跨频道失步隐患。

### 6.7 组件故障切换（Component Failover）与站点灾备切换（Site Failover `DR Signal 105`）

1. **组件级故障切换（Component Failover）**（《Developer Guide》§8.7；《Interface Spec》§2.2.4.1）：
   - **电子交易频道（Electronic Channels，含 Hong 全部 5 个订阅频道）**：LMEsource 采用 Active-Active 双路独立生成发布，单组件故障仅中断一条线（如 `Line A` 停发），`Line B` 持续无损发送，下游业务零感知；当 `Line A` 恢复服务后，**中断期间的消息不会在 `Line A` 补发**，直接以当前最新序列号继续发送，此时本端 `nextSeqNum` 早已由 `Line B` 推进到最新值，双线仲裁自然无缝恢复。
   - **非电子频道扩展位（Non-Electronic Channels）**：组件切换可能导致几秒中断，恢复后服务器以新时间戳与新递增 `SeqNum` 重发最新市场镜像（Recovery Messages），缺失修补层按连续递增序列号正常透传，业务层按主键覆盖更新即可。
2. **站点级灾备切换（Site Failover：DC1 $\rightarrow$ DC2）**（《Developer Guide》§6.2.4、§8.8；《Interface Spec》§2.2.4.2、§3.4.3；《Connectivity Guide》§4.1、§4.5）：
   - 正常交易日，专用频道 `DR Signal (Ch-ID 81)` 全天仅发送 2 秒一次的 Heartbeat。
   - 当主站点（DC1）发生重大故障向灾备站点（DC2）切换时：
     1. 所有实时与刷新频道停发数据与心跳；`DR Signal (81)` 持续广播 `MsgType = 105, DRStatus = 1 (DR in progress)`；
     2. `RecoveryCoordinator` 检测到 `DRStatus == 1` 后立即进入全局 `HALTED_DR` 状态，向业务层发送 `ResetAllMarketData` 清空全部订单簿、市场状态与参考数据缓存，清空所有频道 `spool`；
     3. DC2 就绪后，`DR Signal (81)` 切换为持续广播 `MsgType = 105, DRStatus = 2 (DR completed)` 直至收盘，且**所有频道的组播目的 IP 与 UDP 端口保持不变**（源 IP 自动变为 DC2 的 `213.86.73.147` / `.155`）；从主站点关闭（全部组播数据丢失）到 `DRStatus = 2` 广播可短至 5 分钟（《Developer Guide》§8.8），客户端的切换准备动作须在此之前完成；
     4. `RecoveryCoordinator` 在**首次**观测到状态迁移至 `DRStatus == 2` 时（忽略当日后续周期性重复广播的 `DRStatus == 2`），自动触发全频道两阶段 RFS 刷新重建（先 `RefData 615/635`，再 `L1/L2/TradeReplay`），全程无需人工干预；全频道两阶段 RFS 重建耗时仅取决于一轮 RFS 快照周期（约 45–90 秒），客户端切换准备动作（含清缓存、订阅 refresh、重建镜像）须快于 5 分钟完成（《Developer Guide》§8.8）。
     5. 若客户端在 `DRStatus == 1` 期间恰好经历停机重启，启动后直接看到 `DRStatus == 2`，由于启动初始缓存本就为空且默认走两阶段 RFS 同步，同样天然满足《Developer Guide》§8.8 的不依赖 `DRStatus == 1` 清缓存要求。

---

## 7. 行情业务解析与订单簿重建规则（Business Parsing & Order Book Reconstruction）

### 7.1 二进制编码、Null 值、隐含小数与分片消息统一规范

行情业务层严格依照《Interface Spec》第 3 章与《Developer Guide》第 4、5 章实现零歧义解码：

1. **字节序与结构体安全边界**：全部整数均为 **Little-Endian（小端序）**（x86_64 架构原生一致，严禁对 XDP 包头或消息体字段误调 `ntohs`/`ntohl`）。解析任何消息前必须先校验 `msg_size >= FixedHeaderLen`，对含重复组（Repeating Groups）的消息（如 `302`、`322`、`341`），必须校验 `FixedHeaderLen + count * EntryLen == msg_size`，防止越界读。
2. **空值（Null Values）严格按类型位模式判定**（《Developer Guide》§5.1；《Interface Spec》§3.1.1）：
   - `Int8`: `0x80` (`INT8_MIN`)
   - `Int32`: `0x80000000` (`INT32_MIN`)
   - `Int64`: `0x8000000000000000` (`INT64_MIN`)
   - `Uint8`: `0xFF` (`UINT8_MAX`)
   - `Uint16`: `0xFFFF` (`UINT16_MAX`)
   - `Uint32`: `0xFFFFFFFF` (`UINT32_MAX`)
   - `Uint64`: `0xFFFFFFFFFFFFFFFF` (`UINT64_MAX`)
   > **关键规则**：价格字段（如 Carry 差价策略或 TaS/TaR 差价成交）的真实业务值完全可能等于 `0` 或负数！**严禁将 `0` 当作 `Null` 或将 `Null` 静默替换为 `0.0` 输出**——内部领域对象统一用显式 `is_null` 标志或保留 `INT64_MIN` 哨兵值，输出格式化时将 `Null` 渲染为空字符串 `""` 或 `NULL`。
3. **隐含小数（Implied Decimal）定点数处理**（《Interface Spec》§3.1.2）：
   - `PRICE` 类型（`Int64`）：统一含 **6 位隐含小数**（缩放因子 $10^6$，例如 `9489500000` 表示 `9489.500000`）。在订单簿比较、排序与内部存储中**全程保持 `int64_t` 原始定点整数运算**，彻底杜绝 `double` 浮点精度误差导致的档位错位；仅在最终文本格式化输出时按整数商与余数拆分为 6 位小数文本（或转为 `double = static_cast<double>(raw_price) * 1e-6` 供浮点接口使用）。
   - `Strategy Definition (302)` 中的 `LegRatio`（`Uint64`）：含 **3 位隐含小数**（缩放因子 $10^3$，《Interface Spec》§4.1.2.2）。
4. **ASCII 字符串与时间戳注意项**：
   - 字符串字段（`String`）为 ASCII 左对齐、右侧空格（`0x20`）填充（《Interface Spec》§3.1），解析时统一裁剪尾部空格并补 `\0`。
   - 时间戳（`TIME`, `Uint64`）为自 Unix Epoch 起的 UTC 纳秒数（精度微秒）；注意英国夏令时（BST）期间伦敦时间 `00:00:00–00:59:59.999 BST` 对应的 UTC 时间戳日期为前一日 `23:xx UTC`（《Developer Guide》§3.2），切勿按 UTC 自然日切分交易日会话。
5. **分片消息（Fragmented Messages）重组**（《Developer Guide》§5.3；《Interface Spec》§3.7.1、§5.4.2、§5.4.4、§5.5.6）：
   - 对携带 `RemainingRecords` 与 `RecordCount` 的消息（如非电子策略成交 `341`，以及未来扩展的 `402`、`404`、`426`）：当 `RecordCount == 0`（电子场所 `341` 恒为 0）时单条即完整；当 `RecordCount > 0` 时，按分片缓冲累加，直至 **`RemainingRecords == RecordCount`** 判定为该系列最后一条分片并整体提交。

### 7.2 参考数据（RefData）与市场状态（Market State）维护规则

1. **参考数据表（`Core_Futures_RefData 115/615`、`Growth_Futures_RefData 135/635`）**：
   - `Contract Definition (300)`：以 `ContractCode (String[12])` 为键维护合约级属性（`ProductCode`、`TradingCurrency`、`LotSize` 等）。
   - `Outright Definition (301)` 与 `Strategy Definition (302)`：统一以 **`TradableInstrumentID (Uint64)`** 为唯一主键存入 `InstrumentRegistry`（《Interface Spec》§4.1.2、§7.1）。
   - `Price Limits (305)`：按 `TradableInstrumentID` 挂载当日涨跌停价 `UpperPriceLimit` / `LowerPriceLimit`。
   - **合并工具映射（Merged Instruments，《Interface Spec》§4.1.2.3）**：当单日 Single Prompt 与 Rolling Prompt（如 `3M`）到期日重合时，多条 `301`/`302` 的 `MergedTradableInstrumentID` 均指向滚动工具 ID，且当日订单簿与成交均以该滚动工具 ID 发布。字典同时维护 `TradableInstrumentID -> MergedTradableInstrumentID` 正反向索引。
   - **多对一 `InstrumentID` 映射警示（《Interface Spec》§5）**：未来关联非电子 `303/304/401` 时，一个 `InstrumentID` 可对应多个 `TradableInstrumentID`（如电子 3M、电子 3M 等价日、电子 3M TaS/TaR、Ring 3M、IO 3M 五个 `TradableInstrumentID` 映射到同一个 `InstrumentID`），映射表严禁按 `(Venue, InstrumentID)` 建唯一键，必须以 `TradableInstrumentID` 为主键。
   - **盘中新建合约跨频道微竞态缓冲（《Developer Guide》§7）**：盘中若新挂牌策略工具，行情频道（`111`/`112`）的订单消息可能比 `RefData (115)` 的 `302` 消息早到数微秒至数毫秒。若 `BizEngineThread` 收到未知 `TradableInstrumentID` 的订单簿更新，照常按 `TradableInstrumentID` 建簿维护（因为 L1/L2 建簿本身只依赖 8 字节 `TradableInstrumentID` 数值键！），待毫秒后 `301/302` 到达即自动补全合约代码与 TickSize 元信息，彻底消除跨频道竞态丢单。
2. **市场状态优先级铁律（`311` vs `312`，《Interface Spec》§4.2.3、§6.4.3.1）**：
   - 每个 `TradableInstrumentID` 维护标志位 `has_instrument_override_312`，在收到重置事件时按触发来源决定清零范围：当 `ResetChannelState` 由实时流 `Sequence Reset (100)` 触发时（或收到 `ResetAllMarketData`），清空全市场所有工具的旧簿、`RefData` 字典及全部工具的 `has_instrument_override_312` 标志（依据《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步）；当 `ResetChannelState` 由普通单频道 RFS 快照提交触发时，仅清空该频道的旧簿与本频道所辖工具对应的 `has_instrument_override_312` 状态（依据《Developer Guide》§8.2）。
   - 无论在实时流还是 RFS 快照中，一旦某工具收到 `Market State - Instrument (312)`（或收到与 `311` 相同 `TimeOfEvent` 的 `312`），立即以该 `312` 更新工具状态并置 `has_instrument_override_312 = true`，**在当日剩余时间内对该工具完全忽略其父合约 `ContractCode` 的任何 `Market State - Contract (311)` 消息**！仅当 `has_instrument_override_312 == false` 时，父合约的 `311` 才传播至旗下可交易工具。
   - **技术性停牌清簿（`Technical Halt`，《Interface Spec》§2.4、§4.2）**：当 `TradingState == 6 (Technical Halt)` 或 `TradingStateCondition == 'H' (Halt)` 配合 `Order Book Clear (327)` 到达时，立即清空对应工具订单簿（注意 `TradingStateCondition == 'P' (Pause)` 仅暂停新单录入，订单簿保持活跃，**不清空订单簿**，《Interface Spec》§4.3.7）。

### 7.3 订单簿维护与重建规则（L1 / L2 及 L3 扩展点）

#### 7.3.1 Level 1 最优价簿（`Core_FuturesL1_TopBook 111/611`）

- **标识键**：`TradableInstrumentID (Uint64)`。
- **`Top Of Book (321)` 处理**（《Interface Spec》§4.3.1）：`321` 为**全量覆盖语义**（无 `New/Change/Delete` 增量动作）。收到后直接覆盖该工具的买一价 `BidPrice`、买一聚合量 `AggregateBidVolume`、买一显式/隐含订单数与量，以及卖一对应字段。当买方或卖方簿空时，`BidPrice` / `AskPrice` 为 `Null`（`INT64_MIN`）且对应量与订单数为 `0`。
- **`Order Book Clear (327)` 处理**（《Interface Spec》§4.3.7）：将该工具买卖最优价置为 `Null`、全部数量与订单数清零。
- **RFS 快照重建（`611`）**：按照《Interface Spec》§6.4.1，电子 L1 快照依次下发 `312` $\rightarrow$ `311` $\rightarrow$ `320` $\rightarrow$ `329` $\rightarrow$ `321`。收到 `ResetChannelState` 时由触发来源决定清理范围——当由实时流 `Sequence Reset (100)` 触发时，清空全市场所有工具的旧簿与全部字典（《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步）；当由 `611` 单频道 RFS 快照提交触发时，只清空本 L1 频道的旧簿（《Developer Guide》§8.2）。清理完成后，直接按快照中的 `321` 写入最新最优档位，随后无缝承接 `seq > LastSeqNum` 的实时 `321/327`。

#### 7.3.2 Level 2 15 档聚合订单簿（`Core_FuturesL2_AggBook 112/612`）

依据《Interface Spec》§4.3.2、§6.4.1 与第 7 章（§7.1–§7.9 示例 1–6），L2 聚合簿为**严格有状态的 15 档增量维护模型**：

1. **内存数据结构**：每个 `TradableInstrumentID` 维护定长双边数组 `LevelEntry bids[15]` 与 `LevelEntry asks[15]`（下标 `0..14` 严格对应协议 `PriceLevel 1..15`，`1` 为最优价档），附带当前有效档数 `bid_depth (0..15)` 与 `ask_depth (0..15)`。因最大深度固定为 15，数组移位（`memmove`）仅在单侧几百字节内即刻完成，缓存局部性极佳。
2. **单条 `Aggregate Order Book (322)` 内多条目顺序执行**：一条 `322` 消息含 `NoEntries`（`Uint8`）个 43 字节条目，**必须严格按消息内条目先后顺序逐条应用到簿上**（因为后一条目的 `PriceLevel` 是基于前一条目引发隐式移位后的新档位编号计算的，见《Interface Spec》§7.6 Example 3 与 §7.7 Example 4）：
   - **校验 `PriceLevel`**：合法范围为 `1 .. 15`（令数组下标 `idx = PriceLevel - 1`）。
   - **`UpdateAction == 0 (New)` —— 插入新价格档位与隐式下移/淘汰**：
     - 将原数组 `[idx .. min(depth, 14) - 1]` 整体向后顺移一位至 `[idx + 1 .. min(depth, 14)]`（**隐式档位调整 Implicit Level Adjustment**，服务器不会为被挤下去的旧档位额外发送 Change 消息，《Interface Spec》§7.5 Example 2）；
     - 若原 `depth == 15`，原第 15 档（`bids[14]` / `asks[14]`）自动被挤出 15 档可视范围并丢弃（**隐式删除 Implicit Deletion**，《Interface Spec》§7.6 Example 3）；否则 `depth++`；
     - 在 `side[idx]` 写入新条目的 `Price`、`AggregateVolume`、显式与隐含订单数及数量。
   - **`UpdateAction == 1 (Change)` —— 原地更新已有价格档位**：
     - 校验 `idx < depth` 且（实时增量态下）`side[idx].price == entry.Price`；原地覆盖该档位的 `AggregateVolume`、显式与隐含订单数及数量（《Interface Spec》§7.8 Example 5、§7.9 Example 6）。
   - **`UpdateAction == 2 (Delete)` —— 删除价格档位与隐式上移**：
     - 校验 `idx < depth`；将 `[idx + 1 .. depth - 1]` 整体向前上移一位覆盖 `[idx .. depth - 2]`，清空末尾槽位并令 `depth--`（若簿外原本有第 16 档重新进入前 15 档，LMEsource 会在同一条 `322` 消息后续条目中显式附带一条 `PriceLevel = 15, UpdateAction = 0 (New)`，见《Interface Spec》§7.7 Example 4，按上述 `New` 规则自然补入）。
3. **`Order Book Clear (327)` 处理**：收到后立即将指定 `TradableInstrumentID` 的 `bid_depth = 0, ask_depth = 0` 清空（适用于 `Pre-Open -> Open`、`Open -> Post-Trade` 及 `Trade Halt` 转换；随后若重新开盘，残留挂单会由服务器重发 `322` 重建，《Interface Spec》§4.3.7）。
4. **RFS 快照重建（`612`）**：
   - 《Interface Spec》§6.4.1（v4.13 明确澄清）：RFS 快照中的 `Aggregate Order Book (322)` 代表当前最新 15 档价格簿，且**价格档位严格按从最优（Level 1）到最差（最高 Level 15）顺序排列**。
   - 收到 `ResetChannelState` 时由触发来源决定清理范围——当由实时流 `Sequence Reset (100)` 触发时，清空全市场所有工具的旧簿与全部字典（《Interface Spec》§3.4.2；《Developer Guide》§8.4.1.1 第 4 步）；当由 `612` 单频道 RFS 快照提交触发时，只清空本 L2 频道的旧簿（《Developer Guide》§8.2）。在随后的 `SnapshotBegin .. SnapshotCommit` 期间处理快照 `322` 条目时，按 `PriceLevel = 1..N` 顺序直接填充 `bids[0..N-1]` 与 `asks[0..M-1]`（兼容 `UpdateAction == 0 (New)` 或覆盖写），快照提交后即获得完整 15 档基准簿，随后无缝应用 `seq > LastSeqNum` 的实时增量 `322` 与 `327`。
5. **订单簿不变量自检（Book Invariant Self-Check）**：
   每次 `322` 应用完毕后执行 O(1) 校验：买方价格严格递减（`bids[0].price > bids[1].price > ...`）、卖方价格严格递增（`asks[0].price < asks[1].price < ...`）、每个档位 `TotalQtyOfExplicitOrders + TotalQtyOfImpliedOrders == AggregateVolume`，以及 `Change/Delete` 未越界。一旦发现任何不变量违背（例如配置误关了 `612` 或极端异常），立即将该合约标记为 `Stale` 并向缺失修补层请求单频道 RFS 重建，**绝不向下游输出错乱的 15 档簿**。

#### 7.3.3 成交（`341`）、开盘指示价（`320`）、日终统计（`351`）与 L3 扩展位

1. **`Market Data Trade (341)` 跨频道幂等去重**：
   - 在 Hong 的订阅组合中，`341` 会同时出现在 `111 (L1)`、`112 (L2)` 与 `614 (TradeReplay)` 上（《Interface Spec》附录 D §12.1）。
   - 业务层内置当日成交幂等去重集合，以复合键 `(TradingVenue, TradableInstrumentID, MatchID, TradeCancelFlag, TradeAtReferencePriceType)` 去重（兼顾同一 `MatchID` 对多个被动单成交、撤单标志翻转 `TradeCancelFlag=1`、以及 TaS/TaR 先发差价 `'D'` 后发替代价 `'S'` 的合法二次发布，见《Interface Spec》§3.7.1 与附录 G §15.1），确保下游只收到一次不重复、不遗漏的成交事件。
2. **`Indicative Opening Price (320)`**：维护 Pre-Open 阶段的 `IOP` 与 `IOMP`（二者互斥，另一方为 `Null`）；收到两者皆为 `Null` 且 `IndicativeOpeningVolume == 0` 时清除指示价（表示市场已进入 `Open`，《Interface Spec》§4.3.9）。
3. **`Trade Statistics - End of Day (351)`**：在 `RefData (115/135)` 频道发布；注意《Interface Spec》§4.4.1 指出 `351` 可能在确认进入 `Post-Trade` / `Close` 的 `312` 状态消息**之前**到达，业务层直接记录 OHL 与收盘价，不以当前状态是否为 `Post-Trade` 作为前置过滤条件。
4. **Level 3 完整订单簿扩展点（`IOrderBookBuilder`）**：预留 `L3FullBookBuilder` 接口槽位，未来启用 `113/613` 时只需实现 `323/324/325/326` 按 `OrderBookPosition` 移位逻辑及 RFS 快照中 `323` 的 `OrderBookPosition` 不填充按序追加规则（《Interface Spec》§6.4.1、§8.2）。

---

## 8. 配置体系与参数参考表（Configuration Tables & Timeout Parameters）

### 8.1 LMEsource v4 组播地址与网络路由速查表（源自《Connectivity Guide》§2.1、§4.5、§6.4.2）

#### 8.1.1 组播源子网与 RP 地址（DC1 主站点 / DC2 备站点 / 测试环境对照）

| 环境与站点 | Line A 源子网 / 源 IP | Line A 目的网段 | Line B 源子网 / 源 IP | Line B 目的网段 | UDP 端口 | LMEnet RP (A / B) |
|---|---|---|---|---|---|---|
| **生产 DC1（主用）** | `213.86.73.128/29` (`.131`) | `224.0.240.0/24` | `213.86.73.136/29` (`.139`) | `224.0.241.0/24` | `61000` | `193.93.83.224` / `.225` |
| **生产 DC2（灾备）** | `213.86.73.144/29` (`.147`) | `224.0.240.0/24` | `213.86.73.152/29` (`.155`) | `224.0.241.0/24` | `61000` | `193.93.83.224` / `.225` |
| **Market Test B (v4)** | `213.86.73.176/29` (`.178`) | `224.0.230.0/24` | `213.86.73.184/29` (`.186`) | `224.0.231.0/24` | `51000` | `193.93.83.224` / `.225` |

#### 8.1.2 Hong 当前订阅 5 频道（18 地址）+ 已确认订阅灾备频道对照表

| 逻辑频道名 | 类别 | 实时 `Ch-ID` | 生产实时 IP (Line A / B) | 刷新 `Ch-ID` | 生产刷新 IP (Line A / B) | 产品组 | 承载 `MsgType`（Interface Spec 附录 D） |
|---|---|---|---|---|---|---|---|
| `Core_FuturesL1_TopBook` | MarketData (L1) | `111` | `224.0.240.11` / `224.0.241.11` | `611` | `224.0.240.12` / `224.0.241.12` | `C1` | `321, 327, 341*, 320, 311, 312` (*`611` 不含 `327, 341`) |
| `Core_FuturesL2_AggBook` | MarketData (L2) | `112` | `224.0.240.13` / `224.0.241.13` | `612` | `224.0.240.14` / `224.0.241.14` | `C2` | `322, 327, 341*, 320, 311, 312` (*`612` 不含 `327, 341`) |
| `Core_Futures_RefData` | RefData | `115` | `224.0.240.19` / `224.0.241.19` | `615` | `224.0.240.20` / `224.0.241.20` | `C1,C2,C3` | `300, 301, 302, 305, 351` |
| `Growth_Futures_RefData` | RefData | `135` | `224.0.240.43` / `224.0.241.43` | `635` | `224.0.240.44` / `224.0.241.44` | `G1,G2,G3` | `300, 301, 302, 305, 351` |
| `Core_Futures_TradeReplay` | TradeReplay | — | —（无实时流） | `614` | `224.0.240.18` / `224.0.241.18` | `C1,C2,C3` | `341`（全天电子期货成交重放） |
| `DR_Signal` *(已确认订阅)* | DrControl | `81` | `224.0.240.1` / `224.0.241.1` | — | —（无刷新流） | 全套餐通用 | `105`（常态仅发 Heartbeat，站点切换发 `105`） |

### 8.2 超时、阈值与容量参数设计表

| 参数名 | 默认值 | 建议调优范围 | 作用与取值依据 |
|---|---|---|---|
| `heartbeat_interval_ms` | `2000 ms` | 协议固定参考值 | LMEsource 无行情时实时与刷新空闲期的标准心跳间隔为 **2 秒**（《Interface Spec》§2.2.2、附录 C）。 |
| `gap_arbitration_wait_ms` | `50 ms` | `10 ms – 200 ms` | 小缺口等待另一条冗余线或同线乱序包到达的时间窗口（《Developer Guide》§6.2.2.1 Approach 1）。50ms 足以覆盖跨交换机/WAN 抖动，同时不拖延 RFS 切换。 |
| `rfs_reorder_wait_ms` | `10 ms` | `5 ms – 30 ms` | RFS 刷新流自身的 A/B 双线乱序等待窗口；超时未补齐则放弃当前轮快照等下一轮（《Interface Spec》§6.4.4）。 |
| `max_small_gap_msgs` | `128` 条 | `32 – 1000` 条 | 实时缺口大小分界阈值：小于等于该值先等 `gap_arbitration_wait_ms`；超过该值视为大缺口，立即转入 RFS 刷新（《Developer Guide》§6.3.2）。 |
| `line_silence_warn_ms` | `6000 ms` | `4500 ms – 10000 ms` | 单条线路（Line A 或 Line B）连续无任何数据包与心跳包的告警阈值（取 3 倍心跳周期，精准识别“单线断流、冗余失效”隐患）。 |
| `channel_blackout_ms` | `10000 ms` | `6000 ms – 15000 ms` | 单频道 A+B 双线同时无任何包与心跳的断流阈值，触发该频道 `MarkChannelStale` 与 P1 告警（《Developer Guide》§6.2.3）。 |
| `intraday_restart_blackout_ms` | `30000 ms` | `20000 ms – 60000 ms` | 全部频道双线同时断流的全局静默阈值；流量重现时按 LMEsource 日内重启处理，清空全部缓存并强制走 RFS 重建（《Developer Guide》§8.6）。 |
| `rfs_snapshot_interval_expected_ms` | `45000 ms` | 协议指示值 | LMEsource RFS 标准快照周期约 **45 秒**（《Interface Spec》§2.1.3、附录 C）。 |
| `rfs_cycle_timeout_ms` | `600000 ms` | `500000 ms – 900000 ms` | 单轮已锚定 RFS 快照周期最大允许耗时（从轮次锚点起算而非同步启动起算；2026-12-09 实测 `705` 刷新轮次精确 `480s`、`IOR_RefData` `700` 约 `150s`，取 `600s` 以覆盖一整轮已锚定周期并留有余量；未锚定前同样限制边界搜寻耗时），超时触发 P1 告警并重置监听。 |
| `seq_reset_dedup_window_ms` | `5000 ms` | `1000 ms – 10000 ms` | 同一频道 Line A 与 Line B 重复 `Sequence Reset (100)` 消息的去重保护窗口。 |
| `realtime_spool_capacity_msgs` | `262144` 条/频道 | `65536 – 524288` | 单频道在 `REFRESHING` 期间（最长 ~90s）可缓存的实时消息上限，预分配环形池防止内存溢出。 |

---

## 9. 可观测性设计（Observability: Metrics, Logging & Alerting）

### 9.1 核心监控指标体系（Metrics）

所有指标由各层线程以无锁原子变量（`std::atomic<uint64_t>`，`memory_order_relaxed`）原地更新，由 `AsyncIoCtrlThread` 每秒采样输出至 Prometheus / JSON 状态端点：

1. **硬件与接收层指标（Reception Metrics）**：
   - `exanic_rx_frames_total` / `exanic_rx_bytes_total`：网卡总收帧与总字节数；
   - `exanic_rx_err_{swovfl, hwovfl, corrupt, truncated}_total`：`exanic_receive_frame` 负返回值分类计数（**`swovfl > 0` 表示软件消费慢于网卡 DMA，为最高优性能告警**）；
   - `rx_endpoint_packets_total{channel, ch_id, stream_role, line}`：每组播地址收包计数；
   - `rx_line_last_seen_age_ms{channel, stream_role, line}`：每条物理订阅流距最后一次收包（含心跳）的毫秒数（直观反映 Line B 是否断流）；
   - `rx_unsubscribed_filtered_total`：网口收到但不在配置频道表内的组播/广播包过滤数。
2. **缺失修补与双线仲裁指标（Arbitration & Recovery Metrics）**：
   - `arb_channel_state{channel}`：当前状态机枚举值（`NORMAL=0, GAP_WAIT=1, REFRESHING=2, WAIT_REF_DEP=3, HALTED_DR=4`）；
   - `arb_line_first_arrival_total{channel, line}`：`Line A` 与 `Line B` 谁先到达推进 `nextSeqNum` 的胜出计数（正常双线各自约占 30%–70%；若某线长期为 0 且收包数为 0 则说明该线中断，若收包数正常但胜出率为 0 可测算两线固定延迟差）；
   - `arb_dup_packets_skipped_total{channel}` / `arb_dup_msgs_skipped_total{channel}`：整包重复与跨包部分重复过滤数；
   - `arb_gaps_detected_total{channel}` / `arb_gaps_healed_by_line_total{channel}`：检测到的缺口总数与被冗余线成功在 `GAP_WAIT` 内无损补齐的次数；
   - `arb_gaps_escalated_rfs_total{channel}`：冗余线未能补齐、升级触发 RFS 快照修补的次数；
   - `rfs_sync_{started, succeeded, aborted_gap, timeout}_total{channel}`及 `rfs_sync_duration_ms{channel}`：RFS 快照同步次数、因 RFS 丢包重来次数及单次同步耗时；
   - `arb_spool_occupancy_msgs{channel}` / `arb_spool_high_watermark{channel}`：实时缓存队列当前深度与历史水位；
   - `dr_signal_status`：当前站点灾备状态（`0=Normal, 1=DR_In_Progress, 2=DR_Completed`）。
3. **行情业务层指标（Business Metrics）**：
   - `biz_msg_processed_total{channel, msg_type}`：各 `MsgType` 已处理消息计数；
   - `biz_instruments_registered{product_group}`：已加载 `301/302` 可交易工具总数；
   - `biz_l2_invariant_violations_total{channel}`：L2 15 档订单簿不变量校验失败触发自动自愈次数（目标恒为 `0`）；
   - `biz_trade_dedup_dropped_total`：`341` 跨 `111/112/614` 幂等过滤的重复成交条数；
   - `biz_e2e_internal_latency_ns{p50, p99, p999}`：`now_hw_expanded_ns - rx_hw_ns` 进程内三层处理总延迟分位数。

### 9.2 结构化日志与分级告警规则

- **日志完全异步化**：系统运行日志（状态机变迁、缺口明细 `[begin_seq, end_seq]`、RFS `LastSeqNum` 追平摘要、`Sequence Reset 100`、`DR 105`）与业务行情落地日志分别经独立无锁队列交由 `AsyncIoCtrlThread` 批量落盘，严禁热路径同步 `fprintf + fflush`。
- **关键告警分级**：
  - **P0（紧急阻断）**：`exanic_rx_err_swovfl > 0`（DMA 溢出丢帧）；`DRStatus == 1`（交易所主站点故障切换中）；全频道 `CHANNEL_BLACKOUT` 持续 > 10s；RFS 连续 2 轮超时未能恢复。
  - **P1（重要降级）**：任一启用端点的 `rx_line_last_seen_age_ms > 6000ms`（**单线断流告警**，如 Line B 中断导致双线冗余退化为单线裸奔）；单频道升级触发 RFS 修补（该频道进入约 45–90s `Stale` 窗口）；L2 订单簿不变量校验异常。
  - **P2（提示关注）**：`Sequence Reset (100)` 到达；单线落后延迟超过 `20ms`；收到未注册处理器的 `MsgType`。

---

## 10. 容错与降级策略（Fault Tolerance & Graceful Degradation）

| 故障 / 异常场景 | 系统自动容错与降级行为 | 对下游业务的影响范围 |
|---|---|---|
| **单条线路断流（如 Line B 全断或部分频道无 B 线）** | 另一条存活线路（Line A）全速推进 `nextSeqNum`；监控在 6 秒内发出 P1 单线静默告警提示网络排查，但不阻塞、不中断实时行情输出。 | **零中断**；但失去双线微秒级补包保护，若存活单线也发生丢包将直接升级走 RFS（约 45s 恢复）。 |
| **L1 频道（`111`）未启用或收不到刷新流（`611`）** | 针对配置关闭或网络收不到 `611` 的场景提供专属降级策略：因 `321 Top Of Book` 每条自带完整买卖一档价量（《Interface Spec》§4.3.1），当 `111` 发生超时缺口且无 `611` 可用时，下发 `MarkChannelStale` 后允许跳过缺口推进 `nextSeqNum`，各合约在收到下一条实时 `321` 时自动覆盖自愈最优价（但缺口期遗漏的 `311/312` 状态需等后续事件，生产配置已确认开启 `611`）。 | 短暂 `Stale` 后随新 `321` 逐合约自愈；不会出现价格档位错位。 |
| **L2 频道（`112`）刷新流（`612`）单线断或双线不可达** | 因 `322` 为严格增量消息（《Interface Spec》§7.3），**严禁像 L1 那样跳过缺口强行应用后续 `322` 增量**！若 `612` 仅一条线存活（如仅 B 线），靠存活线完成快照重建；若 `612` 双线均不可达，保持该频道订单簿为 `Stale` 状态并持续重试等待 `612` 恢复（或直至市场发生 `327 Order Book Clear` 清簿重发挂单），并发出 P0 告警。 | 严格阻止错误/交叉的 15 档假订单簿流入下游策略，保障交易风控安全。 |
| **RFS 快照接收中途丢包** | RFS 消息先暂存于 `rfs_snapshot_buffer`，发现序列号断档立即整轮丢弃，不污染业务层现有数据，自动等待约 45 秒后的下一轮快照（《Interface Spec》§6.4.4）。 | 恢复窗口延长约 45 秒，绝不产生半成品残缺订单簿。 |
| **极端断流导致 `realtime_spool` 满** | 若 RFS 长时间未收齐导致某频道 `realtime_spool` 触及容量上限（`262,144` 条），采用“保新弃旧”策略：丢弃 `spool` 中最旧消息，将当前目标重置为等待**最新一轮** `LastSeqNum` 覆盖新近区间的 RFS 快照，杜绝内存耗尽（OOM）崩溃。 | 进程内存恒定有界，待 RFS 连通后自动恢复至最新快照时刻。 |
| **ExaNIC 接收返回负错误码（硬件/软件溢出或坏帧）** | `exanic_receive_frame` 返回 `< 0` 时：对 `CORRUPT`/`ABORTED`/`TRUNCATED` 计入硬件坏帧指标并跳过（由另一条线或缺口检测兜底）；对 `SWOVFL`/`HWOVFL` 计入溢出指标告警，下一正常帧到达时缺失修补层必然通过 `SeqNum` 发现缺口并自动走冗余线或 RFS 恢复。 | 网卡层异常不会穿透为脏数据，全部收敛于序列号校验闭环。 |

---

## 11. ExaNIC 接收复用边界（ExaNIC Reception Reuse Boundary）

本设计对现有参考代码 `user/files/main_parse.cpp` 执行严格的职责切分，仅在第一层（接收层）底层网卡驱动适配处复用其 ExaNIC 收帧与硬件时间戳接口，其余逻辑全部依据 LME 官方规范全新设计。具体复用边界如下：

### 11.1 明确复用的范围（Reused Scope）

仅限 ExaNIC X10 网卡设备生命周期、DMA 收帧与硬件时钟转换 API 调用方式：

1. **网卡句柄与 RX 缓冲区获取/释放**：
   - `exanic_acquire_handle(device_name)` 与 `exanic_release_handle(exanic)`；
   - `exanic_acquire_rx_buffer(exanic, rx_port, 0)` 与 `exanic_release_rx_buffer(exanic_rx)`（设备名与端口号提取为配置文件项，默认值可兼容 `exanic2` / `port 0`）。
2. **非阻塞收帧循环**：
   - `exanic_receive_frame(exanic_rx, buf, sizeof(buf), &timestamp)` 读取二层以太网帧与 32 位硬件时钟周期计数 `exanic_cycles32_t`。
3. **硬件时间戳展开与转换**：
   - `exanic_expand_timestamp(exanic, timestamp)` 展开为 64 位周期值 `exanic_cycles_t`；
   - `exanic_cycles_to_timespec(exanic, timestamp_64, &ts)` 转换为标准纳秒精度时间戳。

### 11.2 明确不复用的范围（Excluded Scope — 全部按 LME 官方规范重新设计）

除上述 3 项 ExaNIC 硬件收帧与时间戳原语外，`main_parse.cpp` 中的其余内容均不在本设计参考范围内，包括但不限于：

1. **组播地址匹配与分发方式**：不采用固定目的 IP 字符串判断，改为完全由配置文件驱动的 `(dst_ip, dst_port)` 哈希路由表与 IGMP 组播组管理；
2. **二/三/四层与 XDP 帧内偏移计算**：不采用固定字节偏移，改为标准 Ethernet（含 VLAN 识别）/ IPv4（动态 `IHL` 与 `tot_len`）/ UDP（精确 `uh_ulen`）协议头剥离与《Interface Spec》§3.2/§3.3 的 `PacketHeader` + `MsgHeader` 严格边界校验；
3. **序列号与缺口处理**：全部按《Developer Guide》§6.2 与《Interface Spec》§6.1/§6.2 重新设计双线等价仲裁、心跳零推进与尾包探测、`realtime_spool` 乱序缓存；
4. **刷新服务（RFS）同步**：全部按《Developer Guide》§6.3.2 与《Interface Spec》§6.4 重新设计快照周期边界识别、`Refresh Complete (203)` 的 `LastSeqNum` 对齐裁剪与 `RefData` 优先门控；
5. **业务消息解析、Null 值与价格转换**：全部按《Interface Spec》第 3、4、7 章重新设计小端解码、全类型二进制补码 `Null` 判定、6 位隐含小数定点处理以及 L1/L2 订单簿状态机；
6. **线程、队列、定时器与日志落地**：全部采用第 4 章设计的四线程无锁 SPSC 流水线、`CLOCK_MONOTONIC` 无锁定时检测与异步落盘机制，不引入 `libevent` 定时器或同步文件刷盘。

---

## 12. 测试与验证方案（Testing & Verification Plan）

### 12.1 单元测试与协议合规性测试（Unit Tests — 脱离硬件可独立运行）

通过依赖注入将接收层的 `ExaNicRxEngine` 替换为内存帧回放源 `MockPacketInjector`，逐层执行确定性断言：

1. **二进制解码与订单簿标准算例回归**：
   - 覆盖全部整数类型 `Null` 值边界、`0` 与负差价价格精度、BST 跨日时间戳、分片消息 `RemainingRecords == RecordCount` 重组；
   - 逐条编码《Interface Spec》§7.4–§7.9 的 **Level 2 聚合订单簿 6 个官方示例（Examples 1–6）**，断言每次 `322` 应用后的全部 15 档价格、聚合量、显式/隐含订单数与隐式移位/淘汰结果与规范表格 100% 一致；
   - 验证 `312` 覆盖同时间戳 `311` 及当日屏蔽父合约后续 `311` 的状态机规则（《Interface Spec》§4.2.3、§6.4.3.1）。
2. **双线仲裁与异常注入矩阵测试**：
   - **异构装包去重测试**：构造 Line A（每包 2 条消息）与 Line B（每包 3 条消息且随机乱序延迟 0–5ms）并发注入，验证输出至业务层的 `SequencedEvent` 严格单调递增、零重复、零遗漏；
   - **心跳尾包丢包测试**：复现《Developer Guide》§6.2.3 表（消息 `101, 102` 正常，`103` 双线丢弃，收到 `SeqNum=103, MsgCount=0` 心跳包），验证立即识别缺口 `[103, 103]` 并在超时后触发 RFS；
   - **RFS 快照 3 类起点与中途丢包测试**：分别从空闲 Heartbeat、`Refresh Complete (203)`、半截业务消息切入 RFS 流，验证均能精确提取下一轮完整快照；在 RFS 第 1 轮中途丢弃 1 包，验证第 1 轮被干净丢弃并在第 2 轮成功恢复，且 `realtime_spool` 中 `<= LastSeqNum` 消息被裁剪、`> LastSeqNum` 消息无缝衔接；
   - **实时流 `Sequence Reset (100)` 全市场重置与双线重复 `100` 去重测试**（《Interface Spec》§3.4.2；《Developer Guide》§6.3.2.3.1、§8.4.1.1 第 4 步、§8.7）：验证任一实时频道（含 `NORMAL` 态与刷新中途）收到有效 `100` 时触发全市场重置、清空全部工具字典与订单簿、订阅全部已订阅实时频道对应的 refresh 频道并按两阶段依赖重建；验证多频道并发 `100` 幂等合并与双线同特征 `100` 去重；验证刷新流上收到 `100` 仅清空该轮 `rfs_snapshot_buffer` 而不触发全市场重置；
   - **跨频道依赖门控测试**：让 `L2 (612)` 快照先于 `RefData (615)` 完成，验证 `L2` 严格等待 `RefData` 提交后才向业务层释放快照与实时数据；
   - **站点切换测试（`DR Signal 105`）**（《Developer Guide》§8.8；《Interface Spec》§3.4.3）：注入 `DRStatus=1` 验证全市场缓存清空，随后注入多次 `DRStatus=2`（源 IP 从 DC1 变为 DC2）验证仅触发一次全量两阶段 RFS 重建；测试断言：客户端切换准备动作（含清缓存、订阅 refresh、重建镜像）须快于 5 分钟完成（< 5 分钟）。

### 12.2 PCAP 抓包回放与性能压测（Replay & Stress Benchmark）

1. 使用 `exanic-capture` 录制真实交易日 `00:25–01:15`（覆盖维护窗口末尾、`00:30` Start of Day 高速突发、`00:45` Pre-Open、`01:00` Uncrossing 峰值）及盘中时段的原始以太网 PCAP 文件；
2. 以 1x / 5x / 10x 倍速回放，验证：热路径 `malloc` 次数为 `0`、`RxToArbQueue` 与 `ArbToBizQueue` 无溢出、P99 进程内处理延迟及连续运行 24 小时内存零增长；
3. 随机按 0.1% 比例在回放流中人工剔除单线包（验证双线仲裁 100% 吸收）及双线同序列包（验证自动 RFS 恢复后与无损基准运行的最终订单簿快照完全一致）。

### 12.3 LME 测试环境联调（Market Test B Readiness Test & Emergency Drills）

依据《Developer Guide》§8 与《Connectivity Guide》§6.4.2，仅需切换测试配置文件（`224.0.230.0/24`、`224.0.231.0/24`，UDP `51000`）接入 **Market Test B**：

1. 执行 **Late Connection（盘中迟启动）** 自测：在 `10:00` 盘中启动接收服务、杀进程重启，核对 `RefData -> L1/L2/TradeReplay` 追平后的 15 档订单簿与当日累计成交笔数；
2. 核实 `00:30` Start-of-Day 实盘包中 `Sequence Reset (100)` 所在包及紧随其后的第一条业务消息在交换机线上的真实 `SeqNum` 取值；
3. 参与 LME 定期组织的 **Emergency Drills（应急演练）**，实测主备站点切换（DC1 $\rightarrow$ DC2 `DR Signal 105`）与日内重启恢复全流程。

---

## 13. 风险分析与待确认事项（Risks & Open Items）

### 13.1 主要技术风险与应对措施

| 风险项 | 风险描述 | 缓解与应对设计 |
|---|---|---|
| **一期未接 RTS 导致的双线同丢恢复窗口（~45s）** | 若 A、B 双线因上游公共链路瞬断同时丢失同一条消息，在无 RTS 的情况下只能等待下一轮 RFS 快照（最长约 45–90s），期间该频道处于 `Stale` 状态。 | 1. 确保物理与网络路由上 A、B 两线真正分集独立，最大化双线互补率；<br>2. 下发 `MarkChannelStale` 严防策略基于过期簿交易；<br>3. 缺失修补层已预留 `IRetransmissionClient` 扩展位，二期接入 TCP RTS 后可将小缺口恢复缩短至毫秒级。 |
| **交换机 IGMP 超时剔除组播流** | ExaNIC 旁路内核收包，若无内核接口响应交换机 IGMP Query，交换机数分钟后会停止向该端口转发组播流。 | 接收层内置挂载零拷贝 BPF 过滤器的内核 IGMP 保活控制套接字，并默认启用 `always_joined_soft_gate` 常驻加组模式，配合 6 秒单线静默告警实时监测。 |
| **盘中重启遗漏 `341` 实时成交** | `611`（L1 Refresh）与 `612`（L2 Refresh）快照中均不包含 `341 Market Data Trade`（《Interface Spec》附录 D 注释）。 | 架构已将 `Core_Futures_TradeReplay (614)` 纳入协同编排：盘中冷启动或 L1/L2 发生过 RFS 恢复后自动联动采集一轮 `614` 全天成交重放，并在业务层按 `MatchID` 复合键幂等去重。 |
| **`Sequence Reset (100)` 首包序列号双文档表述细微差异** | 《Interface Spec》§2.2.1 写“Sequence Reset 携带序列号 1”，而 §3.4.2 与《Developer Guide》§8.4.1.1 写“忽略自身序列号并将 `nextSeqNum` 设为 `NewSeqNo(1)`，且重置后首包序列号应为 1”。 | 1. 实时流收到 `100` 后统一按《Interface Spec》§3.4.2 与《Developer Guide》§8.4.1.1 第 4 步执行全市场重置，并订阅全部已订阅实时频道对应的 refresh 频道执行两阶段 RFS 同步，由 `Refresh Complete (203)` 的 `LastSeqNum` 权威锚定实时流序列号；<br>2. 对无 RFS 的控制频道支持兼容首条后续消息为 `1` 或 `2`，并在第 12.3 节实盘抓包中专项核验确认。 |

### 13.2 待 Hong 确认事项清单（Open Questions for Hong）

以下事项当前在设计中均已采用最稳妥、可配置切换的默认方案，投产前请 Hong 确认：

1. **接收端运维启动方式确认**：
   - **现状与默认假设**：本文默认按**必须支持盘中任意时刻启动与重启**设计（强依赖 RFS 刷新频道 `615/635/612/611/614`）。请确认生产运维是“仅在每日 `00:30` 开盘前启动且盘中不重启”，还是确实存在盘中发布/故障重启需求？
2. **Line B 组播线路实际可用性确认**：
   - **背景**：2026-11-25 实测曾发现 Line A 有 30 个频道而 Line B 仅有 4 个频道（Line B 基本中断，冗余失效）。请确认当前环境（生产 / 测试交换机及 PIM RP B `193.93.83.225` 路由）中 Line B 是否已修复可用？
3. **`Core_FuturesL2_AggBook` 刷新频道（`Ch-ID 612`）是否双线全开**：
   - **背景**：现有 18 地址列表中，`612` 仅启用了 Line B（`224.0.241.14`），Line A（`224.0.240.14`）处于注释状态。由于 `322` 是增量消息，若环境里 Line B 不可用，仅开 `.241.14` 会导致盘中启动/恢复永远拿不到基准订单簿。**强烈建议将 `224.0.240.14` 一并设为 `enabled: true`**，请确认是否同意开启。
4. **`Core_FuturesL1_TopBook`（`Ch-ID 111 / 611`）的 B 线（已确认：开启）**：
   - **确认结论**：Hong 已确认开启 L1 B 线（`224.0.241.11` 实时流与 `224.0.241.12` 刷新流）。§3.3 配置示例中对应项 `enabled: true` 保持开启（注：L1 B 线配置确认开启不等于第 2 项 Line B 整体网络连通性已验证，第 2 项仍保持待确认）。
   - **仍待确认**：`611` 刷新流 A 线（`224.0.240.12`，原代码注释状态）是否开启——Hong 只确认了 B 线 `.241.11/.12`，未确认 `.240.12`。配置示例中该项 `enabled: true` 仅为设计推荐，仍标“待确认”。
5. **灾备信号专用频道 `DR_Signal`（`Ch-ID 81`：`224.0.240.1` / `224.0.241.1`）（已确认：订阅）**：
   - **确认结论**：Hong 已确认订阅灾备信号专用频道 `DR_Signal`（`Ch-ID 81`）双线组播地址（`224.0.240.1` / `224.0.241.1`），该频道是在原有 18 个地址之外新增确认的 2 个地址，作为自动感知 LME 主备数据中心切换（`DR Signal 105`）的唯一官方通道（依据《Connectivity Guide》§4.5；《Developer Guide》§8.8；《Interface Spec》§3.4.3）。§3.3 配置示例中 `enabled: true` 保持开启。
6. **生产服务器 ExaNIC 设备名与内核 IGMP 接口信息**：
   - 请确认目标生产主机上的 ExaNIC 逻辑设备名与端口号（是否为 `exanic2` / `port 0`），以及对应物理网口在 Linux 内核中的网口名/本地 IP（用于配置文件中的 `igmp_interface_ip` 发送组播加组报文）。
