# `emk` 系统架构与维护交接文档

本文档面向后续接手维护、扩展或向嵌入式/RTOS 板卡移植 `emk`（Embedded Media Kit）的工程师，完整说明项目的工程组织、设计哲学、核心状态机、协议细节、内存与线程边界，以及常见问题的排查与修改准则。

---

## 1. 项目定位与设计边界

`emk` 是一个独立编写的 **C11 单线程嵌入式流媒体转发与预录库**（MIT 许可证，非 ZLMediaKit 裁剪分支）。它只聚焦嵌入式/工业设备最常用的核心能力：

- **输入（2 种）**：调用方直接送入 H.264 / H.265 Annex-B 访问单元（含连续字节流切帧器），或通过内置 RTSP 客户端从远端摄像机拉流。
- **输出（3 种）**：RTSP 服务端（TCP 交织 / UDP）、WebRTC 播放端（ICE-lite + DTLS-SRTP）、GB28181 设备端上行（SIP 注册/保活/INVITE + MPEG-PS over RTP）。
- **扩展能力（2 种）**：流生命周期回调（视频流请求回调、流无人观看超时回调）与提前视频录制（内存环形预录缓冲 + 标准 MP4 / Annex-B 导出）。

### 核心架构铁律（维护时请勿破坏）
1. **严格单线程事件驱动**：库内部不创建线程、不加互斥锁。所有公开 API 必须在调用 `emk_server_poll` 的同一个线程上执行。硬件编码器若在中断或独立线程产出码流，先在业务层入队，再由 `poll` 线程取出并调用 `emk_stream_push`。
2. **库与信令/业务解耦**：`emk` 库不包含 HTTP 服务器、网页或像素编码器。`emk_config.http_port` 仅为保留字段，库不监听；WebRTC 的 SDP 交换通道（HTTP/WebSocket/MQTT 等）由上层应用自行决定，演示程序 `emk_demo` 才内置 HTTP 控制台。
3. **不编解码像素**：库只处理已编码的 H.264 / H.265 NAL 字节流（扫描参数集、GOP 缓存、RTP/PS/MP4 封包），绝不在库内做软编解码或转码。
4. **静态容量与零隐式运行期膨胀**：流槽位、RTSP 连接槽、WebRTC 对端槽、轮询槽与定时器槽均按上限固定分配；所有动态内存统一经过 `emk_malloc` / `emk_free`，支持单片机一键接管自定义堆。

---

## 2. 仓库目录与工程结构

项目构建体系精简为 **3 个工程目标**（Visual Studio 打开 `build/emk.sln` 时仅显示这 3 个项目）：

```text
emk/
├── CMakeLists.txt           # 构建脚本（仅生成 mbedtls、emk、emk_demo 三个目标）
├── include/emk/             # 对外唯一公开头文件目录
│   ├── emk.h                # 核心 API、配置结构体、流/回调/预录/协议接口
│   └── emk_net.h            # 跨平台网络抽象层接口（BSD / lwIP / 自定义 NONE）
├── src/                     # emk 共享库源码（外部不可见 internal.h）
│   ├── internal.h           # 内部数据结构、模块间函数声明与编译期宏开关
│   ├── server.c             # 默认配置、emk_server 创建/销毁、回调注册、poll 主入口
│   ├── core.c               # 系统时钟/随机数/堆封装、I/O 轮询表、定时器、环形/线性缓冲、Digest 摘要
│   ├── net_bsd.c            # Windows Winsock2 / Linux POSIX / lwIP sockets 统一实现（select 等待）
│   ├── net_none.c           # 无 socket 系统桩实现（配合 emk_net_set 使用）
│   ├── crypto.c             # 内置轻量 MD5、SHA-1、SHA-256、HMAC-SHA1、AES-128、CRC32（不依赖外部库）
│   ├── media.c              # Annex-B 扫描、SPS 宽高/PTL 解析、流与 GOP 管理、回调状态机、RTP 封解包、AU 切分器
│   ├── record.c             # 环形预录缓冲（默认 60s 可调）与标准 MP4 (avc1/hvc1) / Annex-B 录制器
│   ├── ps.c                 # GB28181 专用 MPEG-2 PS 封装器（Pack Header + System Header + PSM + PES）
│   ├── rtsp_server.c        # RTSP 服务端（OPTIONS/DESCRIBE/SETUP/PLAY/PAUSE/TEARDOWN，TCP 交织与 UDP）
│   ├── rtsp_client.c        # RTSP 拉流客户端（Digest 认证、TCP 优先失败退回 UDP、断线自动重连、保活）
│   ├── gb28181.c            # GB28181-2016 设备端（REGISTER 挑战鉴权、Keepalive、Catalog/Info 应答、INVITE 推流）
│   ├── sdp.c                # WebRTC SDP Offer 解析与 ICE-lite Answer 生成（RFC 6184 H.264 / RFC 7798 H.265）
│   ├── stun.c               # STUN Binding 请求校验（MESSAGE-INTEGRITY + FINGERPRINT）与 XOR-MAPPED-ADDRESS 应答
│   ├── dtls.c               # 基于 mbedtls 2.28 的 DTLS-SRTP 封装、P-256 自签证书复用、分片 ClientHello 重组
│   ├── srtp.c               # RFC 3711 SRTP/SRTCP AES128_CM_HMAC_SHA1_80 密钥派生、加解密与防重放窗口
│   └── webrtc.c             # WebRTC 会话生命周期、ICE/DTLS/SRTP 驱动、RTCP PLI/FIR 关键帧请求处理
├── tests/                   # emk_demo 演示与自动化测试项目（与核心库完全解耦）
│   ├── test_main.c          # CLI 入口（默认启动 8080 网页 + 8554 RTSP；--self-test 运行自动化测试）
│   ├── test_sim.h / .c      # 纯 C 动态测试图渲染与标准 H.264 / H.265 (CABAC I_PCM) 实时帧生成器
│   ├── test_http.h / .c     # 非阻塞多客户端 HTTP 服务、流切换控制、回调演示、录像管理与 Range 回放
│   ├── test_page.h          # 响应式单页 Web 控制台（状态监控、WebRTC 播放器、回调/预录控制、接口调试台）
│   └── test_suite.h / .c    # 13 个模块 / 410 项 C 接口与 RFC 标准向量自测套件
├── docs/                    # 项目技术文档
│   ├── architecture.md      # 本架构与维护交接文档
│   └── video-formats.md     # 编码、容器与流媒体协议选型说明
└── .deps/mbedtls-2.28.9/    # 纳管的 DTLS-SRTP 依赖（net_app 构建要求存在）
```

---

## 3. 全局数据流与核心对象模型

### 3.1 总体数据流向图

```mermaid
flowchart LR
  subgraph Input [输入侧]
    push["应用直接送帧\nemk_stream_push"]
    parser["连续裸流切帧\nemk_au_parser_feed"]
    pull["RTSP 拉流客户端\nrtsp_client.c"]
  end

  subgraph Core [emk_stream 流核心]
    nal["NAL 扫描\n提取 VPS/SPS/PPS + 识别 IDR"]
    gop["有界 GOP 缓存\n新观众秒开回放"]
    pre["环形预录缓冲\n默认最长 60s 关键帧对齐"]
    hub["Sink 分发链表\n+ 观看人数与空闲计时"]
  end

  subgraph Output [输出侧与录制]
    rtsp["RTSP 服务端\nRTP over TCP/UDP"]
    rtc["WebRTC 对端\nICE-lite + SRTP"]
    gb["GB28181 设备端\nMPEG-PS over RTP"]
    rec["录制器\nMP4 / Annex-B"]
    tap["应用旁路观察\nemk_stream_tap"]
  end

  parser --> push
  pull --> push
  push --> nal
  nal --> gop
  nal --> pre
  nal --> hub
  hub --> rtsp
  hub --> rtc
  hub --> gb
  hub --> tap
  pre --> rec
  nal --> rec
```

### 3.2 核心对象职责与生命周期

| 核心结构 | 所在文件 | 关键设计说明 |
|---|---|---|
| `emk_server` | `internal.h` / `server.c` | 顶层容器。持有配置副本、固定大小的 `streams[]` 数组、`polls[EMK_MAX_POLL]`、`timers[EMK_MAX_TIMER]`，以及 `rtsp`、`pulls`、`gb`、`webrtc` 四个子模块指针。 |
| `emk_stream` | `internal.h` / `media.c` | 单路媒体流实体。持有流名、32 位递增代数 `gen`（防止流关闭重建后悬挂指针误认）、编码类型、缓存的 `vps/sps/pps`、`emk_gop`、预录器 `rec`、观看端链表 `sinks`，以及 `viewers`（正式观看端数）和 `negotiating`（握手中计数）。 |
| `emk_sink` | `internal.h` | 侵入式观察者节点（通过 `EMK_CONTAINER` 宏反推宿主结构体）。`is_viewer = 1` 代表真实外部协议观看端（RTSP / WebRTC / GB28181），`is_viewer = 0` 代表内部 `emk_tap`（不阻止触发无人观看回调）。 |
| `emk_au_parser` | `media.c` | 独立于 `emk_server` 的状态机，用于把串口、DMA、文件读出的任意碎块 Annex-B 字节流切分成完整的一帧（Access Unit）。 |
| `emk_recorder` | `record.c` | 每路流绑定的共享预录缓存与活动任务链表。历史帧只保存一份；每次启动创建独立任务，各自维护输出、分片序号、时限和完成回调。 |

### 3.3 单次 `emk_server_poll(srv, timeout_ms)` 执行时序

1. **`emk_timers_run`**：执行所有已到期的周期/单次定时器（RTSP 会话超时清扫、RTSP 拉流重连/保活、WebRTC DTLS 握手重传与超时、GB28181 注册重发与心跳）。
2. **`emk_streams_check_idle`**：检查每路流的录制自动停止截止时间，以及是否满足 `no_viewer_delay_ms` 无人观看触发条件。
3. **`emk_timers_wait`**：综合调用方传入的 `timeout_ms`、最近一个定时器到期时间、最近一个无人观看回调到期时间、最近一个录制停止时间，计算出本次 `select` 的精确最小等待毫秒数（绝不忙等空转 CPU，也不会睡过头漏掉定时事件）。
4. **`emk_server_poll_fds`**：调用网络抽象层 `wait()` 等待所有活动 socket 就绪，依次触发各模块 I/O 回调。
5. **尾处理**：再次执行 `emk_timers_run` 与 `emk_streams_check_idle`，确保本轮 I/O 新产生的立即到期任务当场闭环。

---

## 4. 各子模块关键技术实现（交接重点）

### 4.1 媒体解析、RTP 封解包与 AU 切分 (`src/media.c`)
- **参数集提取**：每次 `emk_stream_push` 自动扫描 Annex-B 起始码（兼容 `00 00 01` 与 `00 00 00 01`），缓存 H.264 的 SPS(7)/PPS(8) 或 H.265 的 VPS(32)/SPS(33)/PPS(34)，并自动识别 IDR/IRAP 关键帧（调用方即使传 `keyframe = 0` 也会被正确修正）。若同一流名中途切换编码（H.264 <-> H.265），自动清空旧参数集、GOP 与预录缓冲。
- **SPS 解析**：`emk_hevc_parse_ptl()` 自动剥离 `00 00 03` 防竞争字节提取 HEVC `profile_id / tier_flag / level_id`；`emk_sps_dimensions()` 支持解析 H.264（含 High Profile 缩放矩阵与裁剪框）和 H.265 SPS 的真实像素宽高，供 MP4 录制头使用。
- **RTP 打包 (`emk_rtp_pack_annexb`)**：小于等于 MTU 单包直发；超过 MTU 时 H.264 走 **RFC 6184 FU-A (type 28)**，H.265 走 **RFC 7798 FU (type 49)**，仅在一帧最后一个 NAL 的最后一个分片置 RTP `Marker = 1`。
- **AU 切分器 (`emk_au_parser_feed`)**：支持任意字节边界（含逐字节输入），自动剥离缓冲区末尾不完整的潜在起始码零字节前缀，并在遇到下一帧的参数集/AUD/SEI 或首个切片（H.264 `first_mb_in_slice == 0` / H.265 `first_slice_segment_in_pic_flag == 1`）时切出完整访问单元。

### 4.2 流请求回调与流未观看回调 (`src/media.c` + 各协议模块)
参考 ZLMediaKit 的 `on_stream_not_found` 与 `on_stream_none_reader` 语义，专为嵌入式按需唤醒编码器/按需拉流设计：

```mermaid
stateDiagram-v2
  [*] --> IdleArmed: 创建流 (viewers=0)
  IdleArmed --> Negotiating: 收到播放请求\n触发 on_request() 返回 EMK_OK
  Negotiating --> ActiveViewing: 完成 PLAY / DTLS / INVITE\n挂入 sink (viewers > 0)
  Negotiating --> IdleArmed: 握手超时或中途断开
  ActiveViewing --> IdleArmed: 最后一个观看端断开\n启动 no_viewer_delay_ms 倒计时
  IdleArmed --> Notified: 倒计时到期仍无观众\n触发一次 on_no_viewer()
  Notified --> Negotiating: 新观众请求播放\n再次触发 on_request()
```

- **请求时机与防重入**：
  - RTSP 在会话首次 `DESCRIBE`（或跳过 `DESCRIBE` 直接 `SETUP`）时调用一次 `emk_stream_request(..., EMK_PROTO_RTSP, ...)`，同一 RTSP 连接后续命令不重复触发。
  - WebRTC 在 `emk_webrtc_answer` 入口触发 `EMK_PROTO_WEBRTC`。
  - GB28181 在收到平台 `INVITE` 时触发 `EMK_PROTO_GB28181`。
  - 回调在 `poll` 线程同步执行：若流尚不存在，应用可在回调中当场 `emk_stream_create` 并推入首帧或 `emk_pull_rtsp`；若返回非 `0`（如 `EMK_ERR_AUTH`），协议层直接返回 `403 Forbidden` 拒绝播放。
- **握手期保护（`negotiating` 计数）**：RTSP `DESCRIBE` 到 `PLAY` 之间、WebRTC Answer 返回到 DTLS 握手完成之间，`negotiating > 0`，此时绝不会误触发 `on_no_viewer` 把流关掉。
- **回调内安全删流**：`on_no_viewer` 支持在回调内直接调用 `emk_stream_close(stream)`。各协议连接通过校验 `(stream->used && stream->gen == conn->stream_gen)` 防止 ABA 悬挂引用。

### 4.3 提前视频录制与标准 MP4 封装 (`src/record.c`)
- **环形预录队列**：
  - 默认保留最长 **60 秒（`cfg.prerecord_ms = 60000`）** 的历史视频帧，可通过 `emk_server_set_record_defaults` 或 `emk_stream_set_prerecord` 动态修改。
  - 淘汰策略**严格按关键帧（GOP）边界裁剪**：只有当*下一个关键帧*也早于窗口起点（`newest_ms - max_pre_ms`）时，才把前一个 GOP 整段弹出，保证任意时刻导出的预录片段首帧必是可独立解码的关键帧。
  - 同时受 `prerecord_max_bytes` 内存硬上限保护（64 位主机默认 64 MB，32 位系统默认 4 MB，单片机可按片外 PSRAM 容量手动指定，如 `512 * 1024`）。
- **标准 MP4 (`EMK_RECORD_MP4`)**：
  - 文件布局是 `ftyp` + `mdat` + `moov`。H.264 写 `avc1/avcC`，H.265 写 `hvc1/hvcC`。参数集放进解码器配置，样本是 4 字节长度前缀。
  - 每帧时长是相邻帧的真实间隔，单位是 90 kHz tick，写入 `stts`。`mvhd`、`tkhd`、`mdhd` 使用同一段累计时长。没有 `moof` / `mvex` / `mehd`，播放器不会把文件头时长和分片时长加两次。
  - `emk_record_start_file` 先写 `ftyp` 和长度占位的 `mdat`，样本直接落盘；关闭时 `fseek` 回写 `mdat` 长度，再把 `moov` 追加到末尾。未正常关闭的文件没有索引。
  - `emk_record_start` 的写回调不能 seek。样本先留在任务里，关闭时一次写出完整的 `ftyp` + `mdat` + `moov`。
- **并发录制任务**：
  - 同一流的 `emk_record_start` / `emk_record_start_file` 可连续调用；每个任务独立回放同一份预录历史，之后每个实时帧扇出到全部活动任务。
  - `emk_record_stop` 遍历并完成全部任务。`emk_record_status.recording` 表示至少一个任务活动，`active_tasks` 给出准确任务数；任务活动时写入统计为全部活动任务汇总，无活动任务时为最近完成任务。
- **录像结束后写 JPEG 封面**：
  - `emk_record_set_mp4_cover` 扫描顶层 box，扩展 `moov` 并追加标准 `udta/meta/ilst/covr/data(type=JPEG)` 层级。
  - 改写始终写入原文件同目录的临时文件。`moov` 在文件末尾，扩展它不改动前面的 `mdat`。刷新并关闭成功后才 `rename` 替换；解析、写入或替换失败均删除临时文件并保留原文件。

```mermaid
sequenceDiagram
  participant App as 应用
  participant Rec as 共享预录器
  participant A as 任务 A
  participant B as 任务 B
  App->>Rec: emk_record_start(...)
  Rec->>A: 创建并回放预录帧
  App->>Rec: emk_record_start_file(...)
  Rec->>B: 创建并回放同一份预录帧
  loop 每个实时帧
    App->>Rec: emk_stream_push(frame)
    Rec->>A: 独立封装/写出
    Rec->>B: 独立封装/写出
  end
  App->>Rec: emk_record_stop()
  Rec->>A: 完成并回调
  Rec->>B: 完成并回调
```

### 4.4 RTSP 服务端与拉流客户端 (`src/rtsp_server.c`, `src/rtsp_client.c`)
- **RTSP 服务端拥塞自愈**：TCP 交织模式下，每个客户端拥有独立环形发送缓冲。`outbuf_bytes = 0`（默认）时，PLAY 前按该流 SPS 解析出的宽高估算一帧关键帧（`宽 × 高 / 2`，约 4 bit/像素，再加 RTP 头开销，下限 64KB，不超过单帧上限）。应用把 `outbuf_bytes` 设成非 0 时使用固定大小。若网络卡顿导致缓冲剩余空间放不下一整帧，库会通过 `emk_ring_rollback` **整帧回滚**（绝不发出半截损坏的 RTP 包），将该客户端置为 `wait_idr = 1` 并向流置位 `idr_request`，丢弃后续 P 帧直到下一帧 IDR 到来立即恢复正常画面。
- **RTSP 拉流客户端**：支持 URL 内嵌 `rtsp://user:pass@ip:port/path` 的 RFC 2617 Digest 认证（自动适配带或不带 `qop=auth`）；默认优先尝试 `RTP/AVP/TCP` 交织传输，若对端返回 `461 Unsupported Transport` 自动回退为 UDP 双端口收流；内置 25 秒 `GET_PARAMETER` 保活与 20 秒断流超时 3 秒自动重连。

### 4.5 嵌入式 WebRTC 实现细节 (`src/sdp.c`, `src/stun.c`, `src/dtls.c`, `src/srtp.c`, `src/webrtc.c`)
- **ICE-lite 架构**：设备作为受控端（`a=ice-lite`，DTLS 被动角色 `a=setup:passive`），SDP 中写入单条 UDP `host` 候选地址，省去庞杂的主动 STUN 打洞状态机与 TURN 客户端。
- **多网卡外宣地址**：`emk_webrtc_answer_for_ip()` 可为单次 Answer 覆盖 host candidate；未传时使用服务器 `public_ip`。设备可按 HTTP Host 在 USB、SoftAP、STA 地址之间选择，不修改其他会话。
- **NACK 重传**：每个 WebRTC peer 缓存最近 128 个已经 SRTP 保护的 RTP 包；收到 Generic NACK（RTPFB/FMT=1）时按 PID/BLP 原序列号重发密文包。PLI/FIR 仍通过 `emk_stream_take_idr_request()` 请求编码器生成新关键帧。
- **共享 UDP 端口**：所有 WebRTC peer 共用一个监听 socket；STUN 按本地 ICE ufrag 分流，完成 ICE 后按远端 IP/端口分流 DTLS、SRTP 与 SRTCP。`rtp_port_min == rtp_port_max` 时严格固定单端口，便于兼容既有防火墙规则。
- **容量保护**：WebRTC peer 槽满时返回 `EMK_ERR_FULL`，不回收或踢掉仍在观看的旧会话。
- **H.264 / H.265 标准 SDP 协商**：
  - H.264：自动提取 SPS 的 `profile-level-id` 匹配浏览器 Offer 中 `packetization-mode=1` 的对应 Payload Type，将协商出的真实 PT 写入 RTP 包头。
  - H.265：按 **RFC 7798 §7.2.2** 与 Chromium / ZLMediaKit 规范解析 SPS/VPS，匹配 Offer 中的 `profile-id` 与 `tier-flag`，并回填完整 `a=fmtp:<pt> level-id=...;profile-id=...;tier-flag=...;tx-mode=SRST`。
- **DTLS 分片 `ClientHello` 重组（关键兼容点）**：
  - 现代 Chrome 发送的后量子/扩展 `ClientHello` 往往超过单个 UDP MTU 被拆成 2 片，而 mbedtls 2.28 默认不支持分片 `ClientHello`（会报 `SSL - Processing of the ClientHello handshake message failed`）。
  - `src/dtls.c` 在不侵入修改第三方 mbedtls 源码的前提下，于 `dtls_reassemble()` 中对 `epoch == 0, type == 1` 的分片握手包按首片 `record sequence` 进行重组后再喂入 mbedtls，彻底解决现代浏览器握手失败问题。
  - 握手完成后继续接收 `content_type == 21` 的 DTLS Alert，收到浏览器 `close_notify` 时立即释放对端槽位；进程级复用同一份 P-256 ECDSA 自签名证书，避免每次点播重复消耗 CPU 生成密钥对。

### 4.6 GB28181 设备端 (`src/gb28181.c`, `src/ps.c`)
- 实现单通道 SIP/UDP 注册（自动处理 `401 Unauthorized` Digest 挑战，兼容 `qop="auth"`、`opaque` 与无 `qop` 平台）、周期 `<Notify><CmdType>Keepalive</CmdType>` 心跳，以及 `<CmdType>Catalog / DeviceInfo / DeviceStatus</CmdType>` 自动 XML 应答。
- 收到平台 UDP `INVITE` 后解析目标 IP、端口与 `y=` 十进制 SSRC（若平台请求 TCP 媒体流则按设计边界回 `488 Not Acceptable Here`），回 `200 OK`（带重传保护直至收到 `ACK`），将流每帧封装为 MPEG-PS（H.264 流类型 `0x1B`、H.265 流类型 `0x24`，关键帧带 System Header 与 CRC32 校验正确的 PSM）后切 RTP 发出。

---

## 5. 跨平台与 RTOS / 单片机移植指南

### 5.1 系统接口注入 (`emk_sys_set`)
在无操作系统的裸机或 FreeRTOS / RT-Thread / Zephyr 上，于 `emk_server_create` 之前注入板级钩子：

```c
static int64_t board_now_ms(void) { return (int64_t)xTaskGetTickCount() * portTICK_PERIOD_MS; }

emk_sys sys = {
    .now_ms    = board_now_ms,
    .random    = board_trng_fill, /* 若无硬件真随机数可传 NULL，内部有备用发生器 */
    .mem_alloc = pvPortMalloc,    /* 建议指向外部 PSRAM/SDRAM 堆 */
    .mem_free  = vPortFree
};
emk_sys_set(&sys);
```

### 5.2 网络抽象层 (`EMK_NET`)
协议层源码从不直接调用平台 socket API，全部通过 `emk_net_ops` 函数表转发：
- **`EMK_NET=BSD`（默认）**：用于 Windows（Winsock2）和 Linux，UDP 套接字自动调优 `256 KB` 收发缓冲以防止关键帧突发丢包。
- **`EMK_NET=LWIP`**：用于带 lwIP 协议栈的 RTOS（需在 `lwipopts.h` 开启 `LWIP_COMPAT_SOCKETS 1` 并调大 `MEMP_NUM_NETCONN`）。
- **`EMK_NET=NONE`**：用于 W5500 硬件协议栈、AT 模组或私有网络栈。编译时无任何操作系统网络头文件依赖，启动前实现 `emk_net_ops` 结构体并调用 `emk_net_set(&my_ops)` 即可。

### 5.3 编译裁剪开关与默认资源预算

| CMake 选项 | 默认值 | 关闭效果 |
|---|---|---|
| `EMK_WITH_RTSP` | `ON` | 移除 RTSP 服务端与拉流客户端代码 |
| `EMK_WITH_GB28181` | `ON` | 移除 GB28181 SIP/PS 上行逻辑，接口返回 `EMK_ERR_DISABLED` |
| `EMK_WITH_WEBRTC` | `ON` | 移除 SDP / STUN / DTLS / SRTP / WebRTC 全部代码 |
| `EMK_WITH_RECORD` | `ON` | 移除环形预录与 MP4/Annex-B 录制器代码 |
| `EMK_USE_MBEDTLS` | `ON` | 单片机通常设为 `OFF`，此时不链接 mbedtls，WebRTC 自动不编入核心库 |
| `EMK_BUILD_SHARED` | `ON` | 生成 `libemk.so`；设为 `OFF` 可生成 `libemk.a` |

**`emk_config_init` 默认配置参数参考**：
- 最大流数 `max_streams = 4`，RTSP 客户端 `4`，WebRTC 对端 `2`，RTSP 拉流 `2`
- 单帧缓冲上限 `frame_bytes = 256 KB`，GOP 缓存 `gop_bytes = 256 KB`，单路 RTSP TCP 发送环 `outbuf_bytes = 0`（按所播画面尺寸自动计算，未知尺寸时先用 64KB）
- 无人观看回调延迟 `no_viewer_delay_ms = 15000`（15 秒）
- 默认最长预录窗口 `prerecord_ms = 60000`（60 秒），默认续录时长 `record_duration_ms = 60000`（60 秒）
- **MCU 内存收紧建议**：RAM 紧张的单片机请将 `cfg.prerecord_ms = 0`（或通过 `cfg.prerecord_max_bytes` 限制在片外 RAM 大小内），并将 `frame_bytes` / `gop_bytes` 按实际子码流分辨率收小，运行 `emk_server_poll` 的任务栈建议保留 **>= 16 KB**。

---

## 6. 日常维护、扩展与排错手册

### 6.1 构建与回归自测命令
每次修改 `src/` 或 `include/` 后，**必须**同时跑通命令行自测与网页端验证：

```bat
:: 1. 初始化 VS 2019 x64 编译环境并编译
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat"
msbuild build\emk.sln /p:Configuration=Release /v:minimal

:: 2. 运行全量 13 模块 / 410 项自动化回归测试（要求 0 失败、port_sys 堆分配计数归零无泄漏）
build\Release\emk_demo.exe --self-test

:: 3. 单独调试某个模块（如 callbacks / prerecord / rtsp / dtls / media_rtp）
build\Release\emk_demo.exe --case prerecord

:: 4. 启动网页控制台做真实流与浏览器联调（默认 HTTP 8080, RTSP 8554）
build\Release\emk_demo.exe
```
> **注意**：若重新生成 CMake（`cmake -S . -B build ...`），请注意保持 `CMakeLists.txt` 中单目标 `mbedtls`、`emk`、`emk_demo` 的简洁结构；编译前若后台已有运行中的 `emk_demo.exe`，需先结束进程否则链接器会报 `LNK1104` 文件占用。

### 6.2 如何安全扩展新功能
1. **新增一种输出协议（如自定义私有 TCP 推流）**：
   - 在新模块结构体中内嵌一个 `emk_sink sink;`。
   - 会话握手阶段调用 `emk_stream_request(srv, name, proto, &st)` 触发请求回调并调用 `emk_stream_note_negotiating(st, +1)`。
   - 正式进入发流态时设置 `sink.is_viewer = 1`、`sink.on_frame`、`sink.on_detach`，调用 `emk_stream_add_sink(st, &sink)`，再执行 `emk_stream_note_negotiating(st, -1)`。
   - 务必保存 `st->gen` 并在断开/超时清理时校验流有效性后调用 `emk_stream_del_sink`。
2. **新增公开 API**：
   - 先在 `include/emk/emk.h` 声明，若受裁剪宏控制，务必在对应 `#if !EMK_WITH_XXX` 分支提供返回 `EMK_ERR_DISABLED` 的桩函数，保证裁剪编译不报未解析符号。
   - 在 `tests/test_suite.c` 增加单元测试并在 `case_port_sys` 兼容的内存统计下确认 `emk_server_destroy` 后零泄漏。

### 6.3 常见现场故障速查表

| 现象 | 根因定位方向 | 解决方法 |
|---|---|---|
| **WebRTC 状态显示「连接失败」** | 浏览器无法连通 SDP Answer 中的 UDP 候选 IP/端口 | 局域网跨机访问时启动加 `--public-ip <服务器局域网IP>`，并放行本机 UDP `40000-40200` 入站防火墙。 |
| **WebRTC 选 H.265 提示不支持或无画面** | 客户端操作系统/显卡缺少 HEVC 硬解扩展，Chrome Offer 未携带 `H265/90000` | WebRTC 标准不提供浏览器端 H.265 软解兜底；改用 H.264，或复制页面 RTSP 地址用 VLC / ffplay 播放。 |
| **高码率大关键帧在 WebRTC 下偶发花屏/丢包** | 单帧体积超过 256KB 上限或突发 UDP 包超出系统缓冲 | 调大 `cfg.frame_bytes`（上限 2MB），并缩短编码器 GOP 间隔或开启多 Slice 编码降低单帧突发峰值。 |
| **流未观看回调没有按预期触发** | 仍有未断开的 RTSP/WebRTC 会话，或 `no_viewer_delay_ms = 0` 时该流从未有过观众 | 通过 `emk_stream_viewers(st)` 查看活跃观看端数；若希望流创建后一直没人看也触发通知，确保 `no_viewer_delay_ms > 0`（如默认 `15000`）。 |
| **预录导出的实际秒数短于设定值（如设 60s 只有 15s）** | 触碰了 `prerecord_max_bytes` 内存保护上限，或流刚刚启动尚未攒满 60s | 调用 `emk_record_status` 查看 `buffered_bytes`；若高码率流需要更长预录，通过 `cfg.prerecord_max_bytes` 或 `emk_stream_set_prerecord` 调大字节上限。 |
