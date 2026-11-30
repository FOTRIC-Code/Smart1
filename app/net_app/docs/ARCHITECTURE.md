# net_app 架构说明（Parkia.Cube / RK3506）

模块边界沿用既有产品线的 `net_app` 设计。平台相关部分（Wi-Fi、Buildroot、App 镜像升级）为 Rockchip 专用实现。

产品级总览见：[docs/architecture.md](../../docs/architecture.md)。  
HTTP API 契约见下文第 7 节。

---

## 架构图

`main.c` 只负责按顺序拉起各模块。模块之间不互相调用，运行时数据经 `net_common` 的 `g_config`、`g_system_status`、`g_dev_info` 交换。`http_api` 是唯一把配置写回 `/etc/cfg` 的入口。

```mermaid
flowchart TB
  subgraph boot [启动]
    main[main.c]
  end

  main --> wireless[wireless]
  main --> http[http_api]
  main --> db[db_context]
  main --> proc[main_process]
  main --> thermal[thermal]
  main --> video[video_process]
  main --> rtp[rtp]
  main --> alarm[alarm]

  http --> cfg[config_manager]
  cfg --> disk["/etc/cfg"]
  http --> common[net_common]
  wireless --> common
  proc --> common
  thermal --> common
  video --> common
  alarm --> common
  rtp --> common
  db --> sqlite[(sqlite)]
  proc --> db
```

实时画面和报警是两条分开的路径。抓拍和温度检测合成的 MP4 不叠 OSD。

```mermaid
flowchart LR
  uvc[UVC 热像] --> bridge[thermal_uvc_bridge]
  bridge --> bgr[BGR 预览帧]
  bridge --> temps[全局温度]
  bgr --> cap[video_process 采集线程]
  temps --> osd[osd_text 字模]
  osd --> rga[rga_convert 叠图]
  cap --> rga
  rga --> i420[I420]
  i420 --> enc[emk_encode / minih264]
  enc --> emk[EMK 单线程适配层]
  emk --> play[RTSP / WebRTC]

  temps --> mon[alarm_monitor]
  bgr --> mon
  mon --> worker[alarm_worker]
  worker --> ftp[FTP JPEG]
  worker --> hook[Webhook]
  worker --> rec[MP4 录像]
  worker --> store[sqlite 报警记录]
  mon --> push[RTP :8001]
```

| 模块 | 只做 |
| --- | --- |
| `http_api` | HTTP、鉴权、DTO、配置落盘 |
| `wireless` | 维持当前 AP 或 STA |
| `main_process` | NTP、重启、报警联动和落库 |
| `thermal` | UVC 开流、SDK 上色、测温 |
| `video_process` | RGA 转 I420、OSD 小图、软编、EMK、静帧合成 |
| `alarm` | 入侵、高温、温度检测判定 |
| `rtp` | 报警二进制帧 |
| `libs` | 日志、存储、FTP、NTP、LED、sqlite 连接等，不含业务 |

---

## 1. 目录布局

```text
net_app/
├── main.c                 # 按顺序拉起和停止各模块
├── CMakeLists.txt         # 源文件、编译选项、SDK 路径 (-DNET_APP_SDK_DIR)
├── net_common/            # g_config、g_system_status、g_dev_info、枚举、db_context
│   ├── net_common.h/c
│   ├── net_enums.h
│   └── db_context.h/c     # 数据库上下文（随 net_common 对各模块公开）
├── main_process/          # NTP、延迟重启、任务桩
├── http_api/
│   ├── http_api.c/h       # mongoose 监听 + 路由分发
│   ├── http_api_common.*  # {code,message,data} 响应包络
│   ├── http_dto.*         # 线上 DTO 辅助
│   ├── http_auth*.*       # HTTP Basic 鉴权
│   ├── http_api_system.c  # 设备/时间/NTP/网络/端口/升级 + recover_dhcp
│   ├── http_api_alarm.c   # 入侵/高温/温度检测/联动触发
│   ├── http_api_thermal.c # 热像挡片/量程/参数/单位/镜头/校正 + 图像翻转/参数
│   ├── http_api_storage.c # 存储卷 / 报警记录分页 / 格式化
│   ├── http_api_streaming.c
│   ├── http_api_transfer.c # FTP / Webhook
│   └── config/            # /etc/cfg JSON 持久化
├── video_process/         # 采集、叠图、编码、静帧合成
│   ├── video_process.*    # UVC BGR → RGA I420，拉起编码
│   ├── osd_text.*         # 温度文字和箭头，产出 RGBA 小图
│   ├── rga_convert.*      # RGA2 缩放、颜色转换、叠图
│   ├── image_convert.*    # 翻转坐标、JPEG
│   ├── stills_mp4.*       # 温度检测照片合成 MP4
│   └── emk/               # 软编 + EMK 单线程适配
│       ├── emk_adapter.*
│       ├── emk_encode.*
│       └── h264_encoder.*
├── thermal/               # IRtek UVC 源、测温与 JPEG 抓拍
├── alarm/                 # 报警判定与历史
├── rtp/                   # TCP 报警帧服务
├── wireless/              # STA/AP 关联、DHCP、连通性恢复
└── libs/                  # 只服务 net_app：led、ftp、ntp、rtc、http、binary、unit
    ├── sqlite/            # 唯一 sqlite3 连接（仅 net_common/db_context 调用）
    ├── storage/           # SD 卡挂载 / 卸载 / 格式化（sd_card_*）
    ├── minih264/, irtek/
    └── emk/               # 完整 EMK 源码。独立编成 libemk.a，net_app 只链接静态库
```

多个 app 共用、与本产品业务无关的库在 `app/shared/libs/`：`json`、`log`、`mongoose`、`file`、`platform`、`time`、`network`、`upgrade`。

兄弟进程：

| 应用 | 职责 |
| --- | --- |
| `prebuilts/apps/fab_app/` | 产测 HTTP `:8088`（device_info/upgrade/hsi/seal + sensor/*） |
| `prebuilts/apps/discovery_app/` | 局域网 UDP 发现 `239.255.255.250:9712`；调用 `PUT discovery/recover_dhcp` |
| `app/www/` | SPA → `/var/www`，由 net_app 托管 |

---

## 2. 硬性规则

1. **`g_config` 是运行时唯一真相（SSOT）。** 业务模块（`wireless`、`alarm`、`video_process`、`thermal`、`main_process`、`rtp`）只读 `g_config` / `g_system_status` / `g_dev_info`，**禁止**调用 `config_get_*`。`g_dev_info` 不落盘、不进 `g_config`：`main_process` 写入（启动、`NET_TASK_HTTP_REBIND`、每 10 秒发现 IP 变化）。地址优先取 `wlan0` 的 IPv4，`wlan0` 没有地址时才用 `usb0`；两边都没有时保留上一次的值。Webhook、sqlite `info` 和 RTP `alarm_info.dev_info` 只读它；RTP `alarmer` 另读 `g_config.hsi_info` 的序列号和名称。
2. **配置持久化边界。** 仅 `http_api_*.c` 与 `config/config_manager.c` 可调用 `config_get_*` / `config_set_*`。
3. **三种形态：** `*_cfg`（落盘 JSON）、`*_dto`（HTTP 线上）、`net_common.h` 中的运行时结构（保存后同步）。
4. **Handler 命名：** `handle_<域>_<资源>_<方法>()`。
5. **HTTP 包络：** `{ "code", "message", "data" }`；HTTP 状态码通常为 200。
6. **`net_enums.h` 是线上契约** — 只可追加，禁止改号。
7. **库与业务分开。** 与本产品业务无关的代码放库：多个 app 共用的在 `app/shared/libs/`，只服务 net_app 的在 `app/net_app/libs/`。报警条件、配网策略、何时录像留在业务模块。
8. **生命周期命名。** 拉起工作线程的用 `xxx_start` / `xxx_stop`，`stop` 里停线程并 join。只做一次性初始化的用 `xxx_init` / `xxx_uninit`。前缀是模块名，例如 `http_api_start`。按请求临时起的短线程不算 `xxx_start`。
9. **进程边界上的文件描述符默认隔离。** 本进程打开、且不打算交给子进程的套接字和管道，创建时就带 `CLOEXEC`（`SOCK_CLOEXEC`、`accept4(..., SOCK_CLOEXEC)`、`pipe2(..., O_CLOEXEC)`），不要先创建再补 `fcntl`。外部命令只走 `app/shared/libs/platform/command.c` 的 `net_run_command` / `net_read_command_output`：`fork` 之后、`exec` 之前关掉全部 `fd >= 3`，子进程只留 0/1/2。这样监听口（RTP `8001`、EMK RTSP `554` 等）的引用只留在本进程；本进程退出或被强杀后内核立刻释放端口，`udhcpc` 等后台进程接不住。

```mermaid
sequenceDiagram
    participant N as net_app
    participant K as 内核
    participant S as command.c 子进程
    participant U as udhcpc
    N->>K: 创建监听套接字并设置 CLOEXEC
    N->>S: fork
    S->>S: 关闭 fd >= 3
    S->>U: exec 后启动
    Note over U: 拿不到 8001
    N->>K: 退出或被强杀，关闭自己的 fd
    K->>K: 引用归零，释放 8001
```

---

## 3. 启动与 poll

实线往右是调用，虚线往左是返回。main 要等虚线回来，才发下一支箭头。

`config_init` 失败时，无线和 HTTP 都不会启动。

```mermaid
sequenceDiagram
    participant M as main
    participant C as config
    M->>C: config_init
    C-->>M: 失败
```

HTTP 要监听成功，后面的模块才启动。下面是第二次才成功；失败会睡 1 秒再试，最多 10 次。`wireless_start` 返回后，无线线程自己还在跑。

```mermaid
sequenceDiagram
    participant M as main
    participant W as wireless
    participant H as http
    M->>W: wireless_start
    W-->>M: 返回 0
    M->>H: http_api_start
    H-->>M: 失败
    M->>H: http_api_start
    H-->>M: 返回 0
    M->>M: 启动后续模块
```

10 次都失败时，main 先停掉已经拉起的无线和存储，然后退出。

```mermaid
sequenceDiagram
    participant M as main
    participant H as http
    participant W as wireless
    participant C as config
    M->>H: http_api_start
    H-->>M: 第 10 次仍失败
    M->>W: wireless_stop
    W-->>M: 线程已结束
    M->>C: 卸 SD 并 config_uninit
    C-->>M: 返回
```

退出时也是一支来回停一个模块。SD 卡在 `main_process` 之前卸掉。停 HTTP 时，main 停在 `join` 上，虚线回来之后才停无线。

```mermaid
sequenceDiagram
    participant M as main
    participant A as alarm
    participant S as sd
    participant P as proc
    participant V as video
    participant T as thermal
    participant R as rtp
    participant H as http
    participant W as wifi
    M->>A: stop
    A-->>M: joined
    M->>S: sd_card_uninit
    S-->>M: 返回
    M->>P: stop
    P-->>M: joined
    M->>V: stop
    V-->>M: joined
    M->>T: stop
    T-->>M: joined
    M->>R: stop
    R-->>M: joined
    M->>H: stop
    H-->>M: joined
    M->>W: stop
    W-->>M: joined
```

默认端口（另见产品级 `docs/architecture.md`）：HTTP 信令 `80`，RTSP `554`，
RTP `8001`；所有 WebRTC 会话共用 UDP `8555`，与旧 ZLMediaKit RTC 端口一致。
旧 ZLMediaKit HTTP `8080` 不保留，WebRTC SDP 仍走 net_app 的同源 HTTP `80`。

### LED

工作灯节点是 `/sys/class/leds/work-led`。`wireless` 在状态变化时调用 `net_led_set_state`，日志名是 `LED state: <name>`。亮为 `brightness=1`。

| 状态 | 日志名 | 灯效 | 何时进入 |
| --- | --- | --- | --- |
| 等待配网 | `wait_provision` | 慢闪：亮 1s / 灭 1s | `net_led_start` 的初始状态，第一轮链路检查之前 |
| 配网中 | `provisioning` | 快闪：亮 200ms / 灭 200ms | 灯效已实现。`wireless` 当前不会切到这个状态 |
| 在线 | `online` | 常亮 | AP：`hostapd` 在跑且 `wlan0` 有 IPv4。STA：未确认故障，或故障后连续 2 轮验收通过 |
| 离线 | `offline` | 连闪 2 下（各亮 150ms，间隔 150ms），停 2s，再重复 | AP：`hostapd` 不在或 `wlan0` 没有 IPv4。STA：连续 3 轮探测失败并确认故障 |
| 配网失败 | `failed` | 连闪 3 下（各亮 150ms，间隔 150ms），停 2s，再重复 | 灯效已实现。`wireless` 当前不会切到这个状态 |

在线期间灯线程每 100ms 重写 `brightness=1`，避免亮度被清成 0 后停在灭灯。

### STA 看门狗

`watch_sta` 将网关不可达纳入恢复判定。正常在线沿用约 10 秒的检查间隔，故障确认/恢复/验收期间缩短为 1 秒，探测耗时计入实际周期。每轮检查 `wlan0` 的 WPA 状态、有效 IPv4（排除 `169.254.0.0/16` 链路本地地址）和默认路由。配置要求网关时，通过 `wlan0` 对默认网关发 ARP 探测。`gateway_count == 0`，或静态配置且网关为空，视为明确无网关的局域网，只检查关联和 IPv4。DHCP 仍要求租约装上默认路由并收到 ARP 应答，不要求该网关等于配置里的字符串。静态模式的默认路由必须是已保存的网关。

1. **确认故障。** WPA/控制接口/网关 ARP 失败时连续 3 轮（约 2 秒）确认故障并将 LED 切换到 `offline`；若 WPA 已 `COMPLETED` 但缺有效 IPv4 或默认路由（含仅剩 `169.254.*`），无论是否曾上线，第 1 轮即直接确认并立即触发地址恢复。单轮失败只记录并进入 1 秒快速复检。将 WPA 未完成或控制接口不可用、IPv4 或预期默认路由缺失、网关 ARP 无应答分别记录。
2. **按原因恢复并链式补地址。** WPA 未完成或网关 ARP 无应答时执行 `wpa_cli -i wlan0 disconnect` / `reconnect`；重连或重新初始化完成后若 WPA 已 `COMPLETED` 但仍缺有效 IPv4 或默认路由，当场链式执行 DHCP/静态地址修复，不再等待下一轮周期或退避。DHCP 模式优先向 `wlan0` 已有的唯一 `udhcpc` 发 `SIGUSR1` 续租，否则启动 `udhcpc -b -T 1 -A 2`（不将 `169.254.*` 传给 `-r`，等待非链路本地地址）；静态模式重新应用已保存的地址和路由。如果无法访问 WPA 控制接口，复查控制接口，持续失败则按退避策略重新初始化 STA 服务。
3. **验收后再上线。** 恢复期间连续 2 轮（约 2 秒）确认 WPA 为 `COMPLETED`、IPv4 有效，且在需要网关时默认路由存在并收到 ARP 应答，才记录 `recovery successful`、清零计数并将 LED 恢复为 `online`。
4. **恢复失败时退避，跨层推进立即清退避。** 一次只运行一个恢复动作。退避期间每 1 秒继续探测：若满足验收条件直接上线；若链路已从 L2/控制面失败（`ctrl`/`wpa`/`arp`）推进到仅缺地址/路由（`ipv4`/`route`，即 WPA 已 `COMPLETED`），立即清除上一阶段的退避并马上拉起 DHCP/静态修复，不再空等旧退避到期。到期仍失败时，先重试轻量恢复，多次无效后再重新初始化 `wlan0` 和 STA 服务。日志记录 BSSID、IPv4、网关、失败原因、动作和验收结果。

故障 LED 使用 `offline`。轻量恢复连续 3 次仍未验收后，下一次动作重新初始化 `wlan0` 和 STA 服务。控制接口复查仍失败时，下一次动作直接重新初始化。动作之间退避从 10 秒起加倍，最长 60 秒。重连和重新初始化后每 250ms 轮询、最多等待 15 秒确认 WPA `COMPLETED`，不主动清掉仍有效的 IPv4 和路由。DHCP 修复优先向已有的唯一 `udhcpc` 发续租，没有客户端时才启动一个。

```mermaid
sequenceDiagram
    participant W as watch_sta
    participant L as wireless_link
    participant U as udhcpc
    W->>L: 检查 WPA、有效 IPv4、默认路由和网关 ARP
    L-->>W: 健康或失败原因
    alt 故障确认（wpa/ctrl/arp 连败 3 轮，或已关联缺地址首轮即触发）
        W->>W: 切 1 秒快检，LED offline
        alt 上阶段为 wpa/ctrl/arp 退避，当前已推进到仅缺地址/路由
            W->>W: 立即清除旧退避，马上执行地址修复
        end
        alt WPA 未完成，或网关 ARP 无应答
            W->>L: 重连 STA，每 250ms 轮询等待 WPA COMPLETED
        else WPA 控制接口不可用
            W->>L: 复查控制接口，持续失败时重新初始化 STA 服务
        end
        opt 已关联，但缺少非 169.254.* IPv4 或默认路由（含重连后链式补齐）
            alt DHCP 模式
                L->>U: SIGUSR1 续租或启动 udhcpc -b -T 1 -A 2（跳过 169.254.*）
            else 静态模式
                L->>L: 重新应用已保存的地址和路由
            end
        end
        W->>L: 每 1 秒重新探测并验证恢复结果
        alt 连续 2 轮健康
            W->>W: 清零计数，LED online，恢复 10 秒巡检
        else 仍未健康
            W->>W: 保持故障状态，1 秒快检并按 10s~60s 退避重试
        end
    end
```

**视频管线：**

1. **`video_process`** — 始终处理原始帧：UVC → BGR → RGA I420，并在同一块 DMA 缓冲上叠 OSD。RGA 失败则这一帧不编码。
2. **`video_process/emk/emk_encode`** — 持续软编 I420 → H.264。为了保留报警前 10 秒画面，即使无人观看也不能停止编码。
3. **`video_process/emk/emk_adapter`** — 唯一调用 EMK API 的线程；采集、HTTP 和报警线程只向它提交帧或同步命令。EMK 提供 RTSP/WebRTC、观看人数、GOP 缓存、NACK 重传和并发预录任务。

```text
UVC 回调 → raw 队列（仅保留最新）
       ↓
video_process（始终运行）→ RGA BGR→I420
       ↓
emk_encode（持续）→ H.264 → emk_adapter → RTSP/WebRTC
```

EMK API 只在 adapter 线程调用。其它线程提交数据或命令，录像和 SDP
请求要等 adapter 返回受理结果；采集帧只保留最新，不反压 UVC。

```mermaid
sequenceDiagram
    participant C as capture
    participant E as emk_encode
    participant A as emk_adapter/poll
    participant H as HTTP
    participant W as alarm_worker
    C->>E: 最新 I420
    E->>A: 最新 H.264 AU（非阻塞）
    A->>A: emk_stream_push + emk_server_poll
    H->>A: WebRTC offer + 本次 candidate IP
    A-->>H: SDP answer / 失败
    W->>A: 入侵从锁定背景起录，高温预录 10s
    A-->>W: 已受理 / 失败
```

### 外设接入：热插拔与就绪门禁（硬性）

USB / 串口 / 模组等外设在内核枚举成功后，**厂商控制面往往尚未就绪**：`login`、列描述符可能成功，但立刻开流或发厂商命令会在第三方 SDK / 驱动内直接崩溃（无业务错误码可回收）。

后续在 `net_app` 接入**任意**外设（热像 UVC、可见光、传感器、串口模组等）必须遵守下列规范。参考实现：`thermal/thermal_uvc_bridge.cpp`。

| # | 规则 | 说明 |
| --- | --- | --- |
| 1 | **先探测就绪，再开流/重操作** | Hotplug arrive 或 enumerate 成功后，不得立刻 `start_stream` / 连续厂商写。先做至少一项能证明控制面可用的探测（如 `get_lens_info` / `get_*_params` / 设备特有 GET）。 |
| 2 | **有限重试 + 退避，失败则 defer** | 探测失败时短睡重试（当前热像：快速失败最多 8 次 × 250ms）。一次探测里某个 GET 堵了 1 秒以上就不再发同一次里的后续 GET，连续 2 次触发慢超时则提前放弃本轮探测，不再顶满 8 次。仍失败则关闭半开会话，用单调时钟空出 3 秒再允许下一次 login（`stop()` 清理 SDK 时一并清除该静默窗口）。`video_process` 拿不到 native size 时仍每 1 秒调用 `thermal_provider_start`，落在这 3 秒里的调用直接返回。**禁止**在半就绪句柄上硬开流。 |
| 3 | **描述符可读 ≠ 可开流** | 帧列表 / 接口描述符来自 USB 描述符缓存，控制 GET 全失败时仍可能列到 format；不得以此作为开流条件。 |
| 4 | **拔出先停会话，插入再走完整 open** | remove → `close_session`（停流 + logout）；arrive → 完整 `login → 就绪门禁 → 应用本地 SSOT 配置 → 开流`。禁止复用拔出前的 HANDLE。同一端口重新枚举时 path 不变、usbfs 设备号会变，拔出和插入都要按顺序留下，不能互相覆盖。 |
| 5 | **生命周期串行化与异步打开** | 仅工作线程与 `stop()` 在生命周期锁内执行 `open/close/hotplug`；`thermal_provider_start` 首次初始化 SDK 与工作线程后仅异步投递 open 请求，不阻塞 `main()` 或 `video_process` 采集线程。收到退出信号或 `stop()` 时，就绪探测、250ms 等待和批量配置下发须在当前单次 USB 调用自然返回后中止，再干净 `uvc_logout`。 |
| 6 | **路径/ID 按二进制处理** | IRtek 等 SDK 的 `path` 常为 bus/port 二进制 id（非 C 字符串）。日志用 hex（如 `01:01:02`），比较用 `memcmp` / 定长，禁止 `%s`。 |
| 7 | **SDK 停流要 cancel 再 free** | 自研或维护的 USB 采集库：停流须先 `libusb_cancel_transfer`（或等价），等完成后再 `free_transfer`；帧回调拷贝前检查缓冲容量；bulk 在 `MaxPayload==0` 时拒绝启动。预编译 `.so` 改源码后必须重新编译并随固件部署。 |

USB 回调只入队就返回。login、探测和开流发生在 thermal 工作线程上，所以回调画完第一支箭头就结束了。

```mermaid
sequenceDiagram
    participant U as USB回调
    participant W as thermal
    U->>W: 插入事件入队
    W-->>U: 已入队
```

工作线程先按 bus/port 路径 login，路径登录失败再用 VID/PID。login 成功还不代表能开流：GET 失败就睡 250ms 再问，最多 8 次。同一次里若某个 GET 堵了 1 秒以上，不再接着发后面的 GET。下面是第二次 GET 才成功，然后才开流。

```mermaid
sequenceDiagram
    participant W as thermal
    participant D as 模组
    W->>D: 按路径 login
    D-->>W: 成功
    W->>D: GET 镜头参数
    D-->>W: 失败
    W->>D: GET 镜头参数
    D-->>W: 成功
    W->>D: 开流
    D-->>W: 已开流
```

8 次都失败就 logout，然后用单调时钟空出 3 秒。`thermal_provider_start` 首次调用会同步完成 `dlopen`/`uvc_sdk_init` 并拉起工作线程，之后（含所有后续调用）只向工作线程投递异步 open 请求并立即返回 0，不把 UVC login/探测阻塞在 `main()` 或 `video_process` 采集线程上。video 要再问尺寸，失败才知道没开流，满 1 秒再请求一次；落在这 3 秒里的请求在工作线程里直接忽略，不再 login。

```mermaid
sequenceDiagram
    participant W as thermal
    participant D as 模组
    participant V as video
    W->>D: uvc_logout
    D-->>W: 已退出
    W->>W: 单调时钟空出 3 秒
    V->>W: get_native_size
    W-->>V: 失败
    V->>W: thermal_provider_start（异步请求）
    W-->>V: 返回 0（仍在等待，不登录）
    V->>W: thermal_provider_start（异步请求）
    W->>D: 按路径 login
```

收到 `SIGTERM` 或 `thermal_provider_stop` 时，不能用 `SIGKILL` 拦腰打断在途的 EP0 控制传输，也不能继续跑完 8 轮重试或成批写入。`g_system_status.exit_flag` / `_stopping` 置位后，正在睡眠的等待立即被单调时钟条件变量唤醒；若当前有一笔 SDK 控制调用在途，则等它自然返回后直接跳过后续 GET/SET，执行 `uvc_logout` 并退出工作线程。

```mermaid
sequenceDiagram
    participant M as main
    participant V as video
    participant T as thermal主接口
    participant W as thermal工作线程
    participant D as 模组
    M->>M: 收到 SIGTERM，置 exit_flag=1
    M->>V: video_process_stop
    V-->>M: joined（跳过剩余 USB 写入）
    M->>T: thermal_provider_stop
    T->>W: 置 _stopping 并广播条件变量
    D-->>W: 当前在途单次控制调用自然返回
    W->>D: uvc_logout（不再发起后续探测/开流）
    D-->>W: 已退出
    W-->>T: joined
    T-->>M: 返回
```

开流之后，模组把帧送进 thermal。thermal 在这一帧上把 `g_config` 写回模组。video 再来取最新一帧。上色在 IRtek UVC SDK 内完成：取 BGR 时调用 `uvc_get_thermal_image_from_frame`。调色板、色彩分布和温宽写在同一个 UVC 句柄上。温宽配置是开尔文，下发前按这一帧 LUT 换成 AD。

```mermaid
sequenceDiagram
    participant D as 模组
    participant W as thermal
    participant V as video
    D->>W: 帧回调
    W->>D: 写入 g_config
    D-->>W: 写完
    V->>W: 拷贝最新一帧
    W-->>V: BGR
```

拔出也是先入队。工作线程取消帧回调并 logout 之后，旧句柄作废。video 再问尺寸会失败，回到上面的 1 秒重试；下次插入重新 login。

```mermaid
sequenceDiagram
    participant U as USB回调
    participant W as thermal
    participant D as 模组
    participant V as video
    U->>W: 拔出事件入队
    W-->>U: 已入队
    W->>D: 取消帧回调
    D-->>W: 已停流
    W->>D: uvc_logout
    D-->>W: 已退出
    V->>W: get_native_size
    W-->>V: 失败
```

同一条 USB 口重新枚举时，内核设备号会变（例如 `001/007` 变成 `001/008`），IRtek 的 path 仍是 bus/port。拔出和插入往往在工作线程取走事件之前就都到了。队列要把两件都留下：先 logout 旧节点，再对插入做完整 open。只留下插入、又因 path 相同当成当前会话，旧 fd 会一直指着已经删除的 usbfs 节点。`_streaming` 仍为真，预览还是最后一帧，video 不会重试，WebRTC 就停在已连接、没有 RTP。

帧回调停了也要自己拆会话，不依赖热插拔事件。工作线程用单调时钟每 500ms 看一次。开流之后连续 3 秒没有任何帧回调（快门帧也算回调），就 logout，再按当前设备列表走完整 open。重开后仍然没有回调时，下一次等待加长，最长 30 秒。真正收到一帧回调后，等待回到 3 秒。

```mermaid
sequenceDiagram
    participant W as thermal
    participant D as 模组
    W->>W: 3 秒没有帧回调
    W->>D: uvc_logout
    D-->>W: 已退出
    W->>D: 按列表 login
    D-->>W: 成功
    W->>D: 开流
    D-->>W: 已开流
```

日志约定（便于区分「未就绪 defer」与「SDK 内崩」）：

- 就绪重试：`device controls not ready (attempt i/n)`
- 放弃开流：`deferring stream start`
- 即将开流：`starting stream …`
- 开流成功：`streaming started …`
- 帧回调中断后重开：`no UVC callbacks for … ms, reopening session`

若出现「已打印帧/格式列表，却没有 `starting stream` / `streaming started`」且进程消失，优先按本节门禁缺失或 SDK 停流/缓冲问题排查。

---

## 4. HTTP 路由（`http_api_routes.h`）

| 路径 | Handler 文件 |
| --- | --- |
| `system/device_info`、`device_restart`、`device_reset`、`device_upgrade` | `http_api_system.c` |
| `system/time`、`ntp_server`、`networks`、`status`、`port` | `http_api_system.c` |
| `discovery/recover_dhcp` | `http_api_system.c` |
| `thermal/*/alarm`、`alarm/triggers`、`alarm/schedule` | `http_api_alarm.c` |
| `thermal/lens_info`、`thermal/thermal_*`、`image/channels/{id}/*` | `http_api_thermal.c` |
| `streaming/channels`、`media/webrtc` | `http_api_streaming.c` / portal |

静态 SPA 根目录为 `NET_WEB_ROOT`（`/var/www`）。

---

## 5. 库（`libs/`）

`app/shared/libs/` 给多个 app 共用：

| 库 | 职责 |
| --- | --- |
| `mongoose` | 嵌入式 HTTP |
| `json`（cJSON + json_bind） | 配置 / DTO 绑定 |
| `file` / `platform` / `log` | 文件系统、清场后的 shell 命令、日志 |
| `time` / `network` | 时间与网络状态 |
| `upgrade` | App 槽位 OTA 合并（各 app、IRtek 私有库、`www`）。EMK 在 net_app 里 |

`app/net_app/libs/` 只服务 net_app：

| 库 | 职责 |
| --- | --- |
| `binary` | 小端 / 大端二进制写出 |
| `ftp` | FTP / 显式 FTPS 登录与内存上传 |
| `sqlite` | 唯一 sqlite3 连接；业务走 `net_common` 的 `db_context` |
| `minih264` | 软件 H.264 |
| `irtek` | UVC 热像 SDK（`.so` + 头文件） |
| `emk` | 完整 EMK 源码。Buildroot 的 `emk` 包编出 `libemk.a` 和 `libmbedtls.a`，net_app 只链接这两个静态库 |

SDK 路径：由 Buildroot（`net_app.mk`）传入 `-DNET_APP_SDK_DIR=<sdk>`；禁止在 CMake 中写死绝对路径或相对检出路径。

---

## 6. 编译选项

| 选项 | 默认（交叉编译） | 作用 |
| --- | --- | --- |
| `NET_APP_ENABLE_THERMAL_UVC` | ON | 真实 IRtek 桥接；关闭则用 `thermal_uvc_stub.c` |

`app/net_app/libs/emk` 是完整的 EMK 工程，含源码、说明书、测试和 OSD 插件。
固件不把这棵树编进 net_app，单独用 Buildroot 包 `emk` 编基础版静态库，
不改 EMK 自己的 `CMakeLists.txt`。编译选项沿用既有产品线的外部库入口：
`EMK_BUILD_SHARED=OFF`、`EMK_BUILD_DEMO=OFF`、`EMK_WITH_OSD=OFF`、
`EMK_WITH_RTSP=ON`、`EMK_WITH_WEBRTC=ON`、`EMK_REQUIRE_WEBRTC=ON`、
`EMK_WITH_GB28181=OFF`、`EMK_NET=BSD`。`EMK_WITH_RECORD=ON`，因为本机要录像。
WebRTC 使用该目录里按 `emk_mbedtls_config.h` 裁剪的 mbedtls。
staging 里是 `libemk.a` 和 `libmbedtls.a`，net_app 按这个顺序静态链接，
并带 `--gc-sections`。rootfs 和 tiny OTA 都不带这两个库，启动时也不 `dlopen`。

IRtek 仍是预编译 `libIRtekUVCSDK.so`。构建安装到 `/usr/lib/net_app`，tiny OTA
安装到 `/userdata/parkia/app/lib`。小包带上 `libIRtekUVCSDK.so`，不生成过渡包。
这个库只随包放到活动目录，启动时不 `dlopen`。net_app 对 IRtek 不含
`DT_NEEDED`。main_app 和 `S55main_app` 均不参与私有库加载。`app_lib_bind()`
在活动库目录里已有文件时，把 `/userdata/parkia/app/lib` 绑定到
`/usr/lib/net_app`。绑定之后这两条路径是同一目录，出厂文件被盖住，不能再当作
另一份库来打开。绑定本身不 `dlopen`。升级器不检查包里的私有库齐不齐。包里有
`libIRtekUVCSDK.so` 时，先备份当前 app，再清空活动 `lib/`，只安装这个库。
包里的 `libemk.so` 不参与安装，也不算升级组件。安装失败则从 backup 恢复整个
app。`irtek_uvc_dl` 在真正要使用时才 `dlopen`：`/usr/lib/net_app` 里已有该文件
就打开它。没有时从 `/userdata/parkia/backup/lib` 复制到这个挂载点再打开；
备份里也没有则这次加载失败。
`1.0.0.1` 设备上的升级器仍会检查 `libIRtekUVCSDK.so`、`libIRtekFileSDK.so` 和
`libmk_api.so`。那台设备要先刷整包，之后的小包才走这里的新升级器。

挂载点里已经有这个库时，使用时直接打开。

```mermaid
sequenceDiagram
    participant L as irtek_uvc_dl
    participant A as /usr/lib/net_app
    Note over A: 已绑定 app/lib
    L->>A: dlopen 前检查这个 .so
    A-->>L: 文件存在
    L->>A: dlopen
    A-->>L: 句柄
```

挂载点里没有时，从升级前的备份补上再打开。

```mermaid
sequenceDiagram
    participant L as irtek_uvc_dl
    participant A as /usr/lib/net_app
    participant B as backup/lib
    Note over A: 已绑定 app/lib
    L->>A: dlopen 前检查这个 .so
    A-->>L: 不存在
    L->>B: 读取同名 .so
    B-->>L: 有文件
    L->>A: 复制到挂载点
    A-->>L: 已写入
    L->>A: dlopen
    A-->>L: 句柄
```
直播管线依赖 buildroot 的 `rockchip-rga`（`librga`）。RK3506 RGA 无 MMU，走 CMA dma-heap。  
`app/net_app/libs/legacy` 保留完整 ZLMediaKit 预编译库、公开头文件和旧调用实现，
仅用于 EMK 无法满足需求时人工回退，不参与当前构建、安装或 OTA。

生产构建仅通过仓库根目录 `./build.sh`。新增 `.c`/`.cpp` 必须列入 `CMakeLists.txt` 的 `NET_APP_SOURCES`。

---

## 7. HTTP API 契约

本文档以厂商 SDK 的 customer API 为上游基线，记录 `net_app` 实际支持的接口能力。未支持的能力已明确标注。

### 通用约定

- **响应包络**：所有 HTTP 接口响应为 JSON 包络 `{ "code": 0, "message": "OK", "data": {} }`。`code == 0` 为成功。
- **鉴权**：非开放路由需 HTTP Basic 认证。当前工厂管理员凭据为 `admin/admin`。
- **枚举**：所有枚举字段及枚举路径参数均使用 JSON number / 十进制数字，不使用字符串名称。

### 7.1 设备管理

| HTTP 接口 | 方法 | 接口名称 | 支持状态 | 说明 |
| --- | --- | --- | --- | --- |
| `system/device_info` | `GET/PUT` | 获取设备信息 / 设置设备信息 | ✅ 支持 | PUT 仅可修改 `name` |
| `system/device_restart` | `PUT` | 设备重启 | ✅ 支持 | |
| `system/device_reset` | `PUT` | 设备重置 | ✅ 支持 | 不自动重启 |
| `system/device_upgrade` | `POST` | 设备升级 | ✅ 支持 | multipart/form-data 上传 |
| `system/time` | `GET/PUT` | 获取设备时间 / 设置设备时间 | ✅ 支持 | |
| `system/ntp_server` | `GET/PUT` | 获取 NTP 服务 / 设置 NTP 服务 | ✅ 支持 | |
| `system/networks` | `GET/PUT` | 获取网络参数列表 / 批量设置 | ✅ 支持 | PUT 为 Parkia 扩展 |
| `system/networks/{id}` | `GET/PUT` | 获取网络参数 / 设置网络参数 | ✅ 支持 | 仅 STA 模式允许 PUT |
| `system/port` | `GET/PUT` | 获取设备服务端口 / 设置设备服务端口 | ✅ 支持 | |
| `system/ftp` | `GET/PUT` | 获取 FTP 配置 / 设置 FTP 配置 | ✅ 支持 | 报警快照为 JPEG；GET 不返回密码，PUT 空密码表示保留 |
| `system/ftp/test` | `POST` | FTP 测试 | ✅ 支持 | 使用请求体配置测试，不落盘 |
| `system/webhook` | `GET/PUT` | 获取最近设置的 Webhook / 设置单个 Webhook | ✅ 支持 | GET 返回 id 最大的地址，尚无设置时 `url` 为空。PUT：已在列表中则不变；有空位则写入空位；已满则替换 id 最小的那条，并由 alarm_transfer 向被替换地址 POST `webhook.removed` |
| `system/webhooks` | `GET/PUT` | 获取 Webhook 地址列表 / 按单条规则逐个设置 | ✅ 支持 | 最多 3 个，支持 HTTP/HTTPS。PUT 按数组顺序对每条调用单条设置；空数组不改现有列表 |

*注：设备发现 UDP 进程提供 `PUT discovery/recover_dhcp`（本机回环调用）。产测进程 `fab_app`（:8088）提供产测专属的 `device_info`、`hsi`、`seal`、`sensor/sn` 等接口。*

### 7.2 报警联动

| HTTP 接口 | 方法 | 接口名称 | 支持状态 | 说明 |
| --- | --- | --- | --- | --- |
| `alarm/triggers/{type}` | `GET/PUT` | 获取报警联动 / 设置报警联动 | ✅ 支持 | 每种报警独立配置 FTP/Webhook/录像触发 |
| `alarm/schedule/{type}` | `GET/PUT` | 获取布防时间段 / 设置布防时间段 | ✅ 支持 | `type` 仅支持 2/3/4；JSON 为 `{days:[{weekday, periods:[{start_time,end_time}]}]}` |

`type` 为报警枚举值：`2` 入侵、`3` 高温、`4` 温度检测。路径参数和响应/请求体中的 `type` 均使用该数字枚举，不接受字符串名称。  
FTP 与 Webhook 的目标参数为设备全局配置；这里只控制对应报警类型是否触发各项联动。

布防时间规则：`weekday` 使用 `net_enum_weekday`（Monday=1 … Sunday=7）且唯一；`days` 不必写满 7 天，未出现的星期视为当天撤防；每天最多 8 个时段；`periods` 为空也表示当天撤防；时间格式 `HH:mm:ss`，允许 `24:00:00` 仅作为结束时间，且必须满足 `start < end`（不支持跨天单时段）。

### 7.3 用户管理

| HTTP 接口 | 方法 | 接口名称 | 支持状态 |
| --- | --- | --- | --- |
| `security/users` | `GET/PUT` | 获取用户列表 / 添加或修改用户 | ❌ 未支持 |
| `security/users/{id}` | `GET/DELETE` | 获取用户信息 / 删除用户 | ❌ 未支持 |

### 7.4 视频流

| HTTP 接口 | 方法 | 接口名称 | 支持状态 |
| --- | --- | --- | --- |
| `streaming/channels` | `GET` | 获取视频流列表 | ✅ 支持 |
| `streaming/channels/{stream_id}` | `GET` | 获取视频流参数 | ✅ 支持 |
| `streaming/channels/{stream_id}/status` | `GET` | 获取视频流状态 | ✅ 支持 |

### 7.5 显示设置

| HTTP 接口 | 方法 | 接口名称 | 支持状态 |
| --- | --- | --- | --- |
| `video/channels` | `GET` | 获取通道列表 | ❌ 未支持 |
| `video/channels/{channel_id}` | `GET/PUT` | 获取通道信息 / 设置通道信息 | ❌ 未支持 |
| `video/channels/{channel_id}/overlay` | `GET/PUT` | 获取字符叠加 / 设置字符叠加 | ❌ 未支持 |
| `image/channels/{channel_id}/image_params` | `GET/PUT` | 获取图像参数 / 设置图像参数 | ✅ 支持 |
| `image/channels/{channel_id}/image_flip` | `GET/PUT` | 获取图像翻转模式 / 设置图像翻转模式 | ✅ 支持 |

*注：图像通道固定为 `101`。翻转/镜像由 net_app 在渲染出口软件实现（UVC 硬件无此能力）；`image_flip` 额外携带 Parkia 扩展字段 `rotation`（顺时针角度 0/90/180/270，flip 之后再旋转），流媒体与抓拍同一生效点。*

### 7.6 热像设置

| HTTP 接口 | 方法 | 接口名称 | 支持状态 |
| --- | --- | --- | --- |
| `thermal/lens_info` | `GET` | 获取热像镜头信息 | ✅ 支持 |
| `thermal/thermal_calibrate` | `PUT` | 执行热像校正 | ✅ 支持 |
| `thermal/thermal_shutter_mode` | `GET/PUT` | 获取热像校正模式 / 设置热像校正模式 | ✅ 支持 |
| `thermal/thermal_shutter_time` | `GET/PUT` | 获取热像自动校正时间 / 设置挡片自动校正时间 | ✅ 支持 |
| `thermal/thermal_resolution` | `GET` | 获取热像分辨率 | ❌ 未支持 |
| `thermal/thermal_range` | `GET/PUT` | 获取热像测温量程 / 设置热像测温量程 | ✅ 支持 |
| `thermal/thermal_lut` | `GET` | 获取热像 LUT 表 | ❌ 未支持 |
| `thermal/thermal_params` | `GET/PUT` | 获取热像测温参数 / 设置热像测温参数 | ✅ 支持 |
| `thermal/color_dist` | `GET/PUT` | 获取热像色彩分布类型 / 设置热像色彩分布类型 | ✅ 支持 |
| `thermal/gain` | `GET/PUT` | 获取温宽模式 / 设置温宽模式 | ✅ 支持 |
| `thermal/preset_palettes` | `GET` | 获取热像调色板列表 | ✅ 支持 |
| `thermal/palette` | `GET/PUT` | 获取热像调色板 / 设置热像调色板 | ✅ 支持 |
| `thermal/thermal_overlay` | `GET/PUT` | 获取热像叠加 / 设置热像叠加 | ❌ 未支持 |
| `thermal/thermal_unit` | `GET/PUT` | 获取热像单位 / 设置热像单位 | ✅ 支持 |
| `thermal/capture/{mode}` | `GET` | 获取热像抓拍文件 | ❌ 未支持 |
| `thermal/marker` | `GET/PUT` | 获取热像测温标识列表 / 设置热像测温标识列表 | ❌ 未支持 |
| `thermal/temp/alarm` | `GET/PUT` | 获取热像测温报警列表 / 设置热像测温报警列表 | ❌ 未支持 |
| `thermal/temp/alarm/interval` | `GET/PUT` | 获取热像测温报警时间间隔 / 设置热像测温报警时间间隔 | ❌ 未支持 |
| `thermal/dpc` | `PUT` | 设置热像坏点 | ❌ 未支持 |
| `thermal/data/{type}` | `GET` | 获取热像实时数据 | ❌ 未支持 |

*注：热像设置为 net_app 配置 SSOT 实现——写操作落盘 `/etc/cfg/thermal/config.json` 后立即返回成功。取预览时把配置下发到 UVC 句柄，设备上线时以配置为准同步。`thermal_params` 的 `refl_temp`/`atm_temp` 线上单位为开尔文（K）；温度由帧内 LUT 换算。`lens_info` 与 `thermal_calibrate` 需要设备在线，离线返回失败。`color_dist`/`palette`/`gain` 由 IRtek UVC SDK 作用到预览。预置调色板列表和色带从已登录的 UVC 句柄读取，设备离线时为空。温宽 `min`/`max`/`span` 线上单位跟随 `thermal_unit`，配置里按开尔文保存，下发 `uvc_set_thermal_gain` 前按当前帧 LUT 换成 AD。自动温宽的实时窗口由 SDK 按 AD 返回，再换回开尔文。*

### 7.7 Parkia 智能报警扩展

本设备不使用上游的 `thermal/temp/alarm` 端点，而是提供 3 类独立智能报警接口。  
入侵与高温报警各配置 `record_duration_sec`，**无 `marker` 字段**；三类报警各有 `region` 多边形（最多 1 个）。未设置可用区域（空数组或少于 3 个点）时该规则不生效。温度检测的录像为每分钟照片合成。

| HTTP 接口 | 方法 | 接口名称 | 支持状态 |
| --- | --- | --- | --- |
| `thermal/intrusion/alarm` | `GET/PUT` | 获取/设置入侵报警 | ✅ 支持 |
| `thermal/high_temp/alarm` | `GET/PUT` | 获取/设置高温报警 | ✅ 支持 |
| `thermal/temp_detect/alarm` | `GET/PUT` | 获取/设置温度检测 | ✅ 支持 |

### 7.8 RTP 报警推送服务

SDK 通过连接设备 RTP TCP 端口（默认 8001）接收实时报警帧。

| 协议流程 | 说明 |
| --- | --- |
| `GET /session?role=alarm\r\n\r\n` | 建立报警监听会话 |

报警类型枚举（`NET_PARKIA_ALARM_TYPE_FIRST/LAST` = 2–4；值 `1` 保留给上游 `thermal/temp/alarm`，本设备不实现、不发出）：

- `2`: `NET_ALARM_INTRUSION` 入侵
- `3`: `NET_ALARM_HIGH_TEMP` 高温
- `4`: `NET_ALARM_TEMP_DETECT` 温度检测

#### 7.8.1 帧格式

所有整数和 `float32` 除 TCP 外层长度外均为小端：

```text
[8 字节 TCP 头][8 字节 RTP 头][16 字节帧头][报警 body]
TCP:   0x24, 3 字节保留, BE32 payload_size
Frame: LE16 msg_type=2, LE16 保留, LE32 body_len, LE64 timestamp_us
Body:  LE32 type, alarmer(322), LE32 alarm_info_length, alarm_info, LE32 alarm_id
```

一字节对齐。`alarmer` 紧排：`serial_no[64]`、`device_name[128]`、`LE16 link_port`（HTTP 口）、`device_ip[128]`。`alarm_info_length` 只计其后的 `alarm_info`。`alarm_info` 以 `LE64 timestamp_us` 和 `dev_info`（`ip[64]`、`LE16 port_no`、`LE32 channel_id`，70 字节）开头。**不发 `video_path`**。

- 入侵：`LE32 motion_level, LE32 message_len, message`
- 高温：`float32 temperature, float32 threshold, LE32 message_len, message`
- 温度检测：`float32 temperature, float32 baseline, float32 slope, LE32 message_len, message`

`message` 为 UTF-8 编码，线上不含结尾 `\0`。`alarm_id` 超出 `UINT32` 时本帧不发。

服务端握手仅返回 `HTTP 200` 头和 `Content-Length: 0`，随后直接发送二进制帧。

#### 7.8.2 联动行为

- 每次报警按对应类型的 trigger 配置决定是否上传 FTP 快照、发送 Webhook 及录制 MP4。
- FTP 快照交给 `libs/ftp/ftp_client` 的 `ftp_upload_buffer()` 上传；不依赖视频推流线程，也不写共享临时文件。高温和温度检测用触发当时的预览 JPEG。入侵用本段录像窗口里运动分数最高的那张，窗口结束才上传。
- 无有效热像帧时本次 FTP 联动立即失败，但不阻塞其他报警联动。
- 录像路径在落库拿到 `id` 后写入事件的 `video_path`（`/userdata/parkia/record/{YYYYMMDD}/{intrusion|high_temp|temp_detect}/{id}/record.mp4`），供 worker 与 sqlite `record_path`；**不**随 RTP / Webhook / sqlite `info` 下发。
- `/userdata/parkia/record` 必须由 SD 卡（`/dev/mmcblk0p1`）挂载提供：net_app 启动后由 `libs/storage` 负责挂载、改属性、格式化和就绪标志 `.record_ready`。业务只通过 `net_record_dir_ready()` 判断该标志。无卡、挂载失败、只读、已有格式化请求，或（关闭循环覆盖时）剩余空间不足 16MB 时不规划 `video_path`，即不录像、不向该路径写文件。开启循环覆盖时先删最早一天的文件再规划。已经规划、正在写的文件会写完；格式化排在这些写操作后面。
- 高温和温度检测先写 `snapshot.jpg`（触发当时的预览），再写 `record.mp4`。入侵的 `snapshot.jpg` 等到录像窗口结束，写这一段里运动分数最高的一帧。MP4 关闭后把 JPEG 写入 `moov/udta/meta/ilst/covr`；`moov` 在文件末尾，前面的 `mdat` 在安全改写时保持不变。
- 入侵/高温报警经 EMK 并发录像任务录制标准 MP4：总时长为 `record_duration_sec` 秒（允许 30/60），录满自动结束；并发报警各自生成文件。入侵的第一帧是锁定的运动背景，回溯不超过 10 秒，其余补足总长。高温的前 10 秒来自关键帧对齐预录缓存，其余为触发后的实时画面。EMK 按每帧真实间隔累计 90 kHz tick，写入 `stts`，并同样写入 `mvhd`、`tkhd`、`mdhd`。文件是 `ftyp` + `mdat` + 末尾 `moov`，没有 `moof`。再安全改写 `moov` 写入封面，前面的 `mdat` 保持不变。
- 温度检测每分钟采样区域内最高温并留存照片（`alarm/photo_album`，每轮 10 张）；无可用 region 时不采样。报警时由 `video_process/stills_mp4.c` 把本轮照片按时间序合成为 MP4（每张 1 秒，全关键帧），合成结束后写入封面。
- Webhook JSON 与 RTP 报警体的字段说明见 `ALARM.md` 第 6 节。sqlite `info` / `GET storage/alarm_datas` 的 `alarm_info` 只是内层对象；`alarm_id` 在记录外层。

检测算法、冷却门控与线程模型见 `ALARM.md`。

### 7.9 存储

SD 卡卷（`/dev/mmcblk0p1` → `/userdata/parkia/record`）。无卡、未识别到块设备时 `GET /storage/info` 返回 `data: []`（不再报 offline）。可写字段 `name` / `attr` / `recycling` 落盘；容量、空闲、`status` 只在 GET 上报。`status` 只发 `0/1/2`：`0` 正常（已挂载）、`1` 未格式化（有块设备但 `mount -t vfat` 失败）、`2` 错误（意外只读 / 读写失败 / 格式化失败）。`attr` 只发 `0` 可读写、`1` 只读。硬盘操作全走 `libs/storage`（`sd_card_init` / `sd_card_mount_ro` / `sd_card_mount_rw` / `sd_card_format`）。`config_init` 结束后按 `g_config.storage.attr` 挂一次；PUT 改 `attr` 或格式化后再挂，不做热插拔轮询。设备上模拟 `status=1/2` 的命令见 `STORAGE.md`。

`recycling=true` 时，规划路径或写入报警文件若 `sd_card_enough_space()` 为假（剩余不足 16MB）会按天回收：删除挂载点下最早的 `YYYYMMDD` 目录，直到腾出空间后重试写入。若最早一天就是当天，则按报警 `id` 从旧到新删事件目录，正在写入的那条不删。删掉的路径会从 sqlite `alarm` 表里按 path 前缀一并清掉。关闭循环覆盖且空间不足时不再规划新文件。

`POST /storage/format` 只把格式化请求入队并立刻返回。入队后 `net_record_dir_ready()` 为假，新报警不再打开卡上的文件。请求之前已经规划的写卡先做完：规划时占一个计数，延迟写的 `data.json` 接着占着同一个计数，写完才放开。计数归零后才 `sync` 并普通 `umount`。已经打开的 MP4 会让 `umount` 一直得到 “device busy”，等到录像自己关文件再成功，然后 `mkfs.vfat`，按原读写属性挂回并清空 sqlite `alarm` 表。懒卸载不算卸载成功。两段等待各自上限 75 秒。超时则本次记为失败，并恢复写卡。

```mermaid
sequenceDiagram
    participant Web
    participant Format as format_thread
    participant Rec as 已受理的写卡
    participant SD as sd_card

    Web->>Format: POST /storage/format
    Format-->>Web: 已入队，progress=0
    Note over Rec: 已规划的写入先做完
    Rec-->>Format: 写卡计数归零
    Note over SD: 打开着的 MP4 让普通 umount 等到文件关闭
    Format->>SD: umount 成功后 mkfs.vfat
    SD-->>Format: 重新挂载，写回 .record_ready
    Format-->>Web: progress=100
```

| HTTP 接口 | 方法 | 接口名称 | 支持状态 | 说明 |
| --- | --- | --- | --- | --- |
| `storage/info` | `GET` | 获取存储卷列表 | ✅ 支持 | `data` 为数组。`status`/`attr` 发数字；`recycling` 发 JSON bool；容量单位 MB |
| `storage/info/{id}` | `PUT` | 设置存储卷 | ✅ 支持 | 只认 `name`/`attr`/`recycling`。`id` / `disk_number` 从 0 开始。改 `attr` 后更新标记文件并调用 `sd_card_mount_ro` / `sd_card_mount_rw` |
| `storage/alarm_datas` | `GET` | 按报警分页查找 | ✅ 支持 | 六个 query：`alarm_type`/`channel_id`/`start_timestamp_us`/`stop_timestamp_us`/`page_no`/`page_size`。时间戳微秒。`page_size=0` 只返回 `total` |
| `storage/format` | `POST` | 启动格式化 | ✅ 支持 | `{disk_number}`，从 0 开始。`255` 格式化全部可写盘；指定 `attr=1` 只读盘返回 `code: -5`。立刻返回，请求入队。已在写的文件写完后再格式化。成功后清空 sqlite `alarm` 表 |
| `storage/format` | `GET` | 查询格式化进度 | ✅ 支持 | `disk_number`/`progress`/`status`。全盘格式化时 `disk_number` 是当前这块盘 |

`alarm_datas` 每条记录的 `alarm_info` 与 Webhook 内层 `alarm_info`、sqlite `info` 同字段。没有文件的路径发 `""`，不省略字段。无 `DELETE /storage/format`。Cube 只落库并查询类型 `2/3/4`（入侵 / 高温 / 温度检测），不实现声像类型。报警文件不经 HTTP 接口下载，网页按返回路径用设备已有 FTP 服务获取。

### 7.10 配置落盘路径

| 配置 | 路径 |
| --- | --- |
| HSI / 设备信息 | `/etc/cfg/device/hsi/config.json` |
| 时间 | `/etc/cfg/device/time/config.json` |
| NTP | `/etc/cfg/device/ntp/config.json` |
| 网络 | `/etc/cfg/device/network/config.json` |
| 端口配置（net_app） | `/etc/cfg/device/port/config.json` |
| 端口配置（fab_app） | `/etc/cfg/fab/port/config.json` |
| Seal | `/etc/cfg/fab/status/config.json` |
| 入侵报警 | `/etc/cfg/alarm/intrusion.json` |
| 高温报警 | `/etc/cfg/alarm/high_temp.json` |
| 温度检测 | `/etc/cfg/alarm/temp_detect.json` |
| 入侵联动 | `/etc/cfg/alarm/trigger_intrusion.json` |
| 高温联动 | `/etc/cfg/alarm/trigger_high_temp.json` |
| 温度检测联动 | `/etc/cfg/alarm/trigger_temp_detect.json` |
| 入侵布防 | `/etc/cfg/alarm/schedule_intrusion.json` |
| 高温布防 | `/etc/cfg/alarm/schedule_high_temp.json` |
| 温度检测布防 | `/etc/cfg/alarm/schedule_temp_detect.json` |
| FTP | `/etc/cfg/device/ftp/config.json` |
| Webhook | `/etc/cfg/device/webhook/config.json` |
| 存储卷 | `/etc/cfg/device/storage/config.json` |

---

### 附录：支持的模型结构

#### 设备管理模型

##### `device_info`
```json
{
  "name": "IR-Cam-01"
}
```

##### `time_info`
```json
{
  "time_mode": 1,
  "local_time": "2026-05-20T10:09:00+08:00",
  "time_zone": "UTC+08:00"
}
```

##### `ntp_info`
```json
{
  "host_name": "pool.ntp.org",
  "port_no": 123,
  "syn_interval": 1440
}
```

##### `network_info`
```json
{
  "id": 1,
  "name": "eth0",
  "dhcp": true,
  "ip": "192.168.1.177",
  "netmask": "255.255.255.0",
  "dns": ["192.168.1.11", "192.168.1.12"],
  "gateway": ["192.168.1.1"]
}
```

##### `port_info`
```json
{
  "http_port_no": 80,
  "rtsp_port_no": 554,
  "rtp_port_no": 8001
}
```

#### 报警联动模型

##### `alarm_trigger`
```json
{
  "type": 2,
  "trigger_ftp_enabled": true,
  "trigger_webhook_enabled": false,
  "trigger_record_enabled": true
}
```
三个开关均按报警类型独立保存；录像时长由对应智能报警配置的 `record_duration_sec` 指定。

##### `ftp_info`
```json
{
  "use_ssl": false,
  "ip": "192.168.1.10",
  "port_no": 21,
  "user_name": "alarm",
  "pwd": "",
  "enable_annoy": false,
  "path_template": "Parkia/{yyyyMMddHHmmss}.jpg"
}
```

GET 与 FTP 测试响应中的 `pwd` 固定为空；PUT/测试请求的空 `pwd` 表示沿用已保存密码。`path_template` 支持 `{yyyyMMddHHmmss}` / `{yyyyMMddHHmmssfff}` 占位符，时间取报警事件时间戳。

##### `webhook_info`
```json
[
  { "url": "https://example.com/alarm" },
  { "url": "http://192.168.1.20/hook" }
]
```

`GET/PUT system/webhooks` 的 `data` 为数组，最多 3 条。每条 `url` 不能为空、不能重复，且必须以 `http://` 或 `https://` 开头。落盘文件同样是这个数组，每条多一个自增 `id`。接口报文不返回、也不接受这个字段。

`PUT system/webhook` 的 `data` 为单条 `{ "url": "https://..." }`，与列表写入同一份配置。该 URL 已在列表中时不写盘、不通知。3 个位置里还有空位时写入第一个空位。已满 3 条时替换 `id` 最小的那条，其余两条保持不动。每次新增的 `id` 都是当前列表最大 `id` 加 1，用来区分新旧。

`PUT system/webhooks` 不整表覆盖。它按数组顺序，对每一条调用与 `PUT system/webhook` 相同的规则。空数组不改变已有列表。

`GET system/webhook` 返回 `id` 最大的那条，响应里只有 `url`。还没有 webhook 时，`url` 为空。地址已在列表中、本次设置不做改动时，`id` 保持原样。

替换成功后，被换下的那条追加到运行时的 `removed_webhook` 列表（不落盘，最多 3 条）。`main_process` 调用 `alarm_transfer`，按列表逐条 POST；每条发送结束后只从列表里移除这一条。通知失败不回滚、也不让设置接口失败。列表逐条设置时，上一条的移除通知发完才处理下一条。报文为：

```json
{
  "event": "webhook.removed",
  "reason": "replaced",
  "device_id": "<hsi_info.id>",
  "serial_no": "<hsi_info.serial_no>"
}
```

#### Parkia 智能报警模型

##### `intrusion_alarm`
```json
{
  "enabled": true,
  "no_repeat_minutes": 5,
  "sensitivity": 1,
  "record_duration_sec": 30,
  "region": []
}
```
*(注：`sensitivity` 0/1/2 对应运动量阈值 70/50/30；`record_duration_sec` 允许 30/60；`region` 最多 1 个多边形，PUT 必须带该字段；空数组或不足 3 点则本规则不生效)*

##### `high_temp_alarm`
```json
{
  "enabled": true,
  "no_repeat_minutes": 3,
  "alarm_temp": 38.0,
  "record_duration_sec": 30,
  "region": []
}
```
*(注：无 marker 字段；`record_duration_sec` 允许 30/60；`region` 形状同入侵报警，PUT 必须带该字段)*

##### `temp_detect_alarm`
```json
{
  "enabled": true,
  "sensitivity": 1,
  "region": []
}
```
*(注：无 marker 字段；`region` 形状同入侵报警，PUT 必须带该字段)*

高温报警比较区域内热像最高温度；无可用 region 时该规则不生效。温度检测以 10 分钟为一个检测周期：每秒读取区域内最高温度，每分钟取这 60 次读数的中位数作为一个样本并拍照（有效读数少于 20 个时跳过该分钟），周期满 10 个样本后按单调时钟的真实间隔做 Theil-Sen 稳健回归（基线取前 3 个样本的中位数），随后开启新一轮（周期间不重叠）；`sensitivity` 取 `0`（低）、`1`（中）、`2`（高），分别对应斜率阈值 `0.10`、`0.05`、`0.02 °C/min`，斜率绝对值达到阈值即触发，升温与降温均可触发。报警时将最近照片（最多 10 张）按时间顺序合成为 MP4。无可用 region 时温度检测不采样。

#### 视频流模型

##### `stream_info`
```json
{
  "id": 101,
  "bit_rate": 65780,
  "codec_type": "h264",
  "disable_skip": false,
  "enable_rc": false,
  "gop_size": 1,
  "h264_profile": 1,
  "initial_qp": 0,
  "max_frame_rate": 30,
  "maximum_qp": 10,
  "quality_control_type": "MDQ",
  "resolution_width": 240,
  "resolution_height": 320
}
```

##### `stream_status`
```json
{
  "id": 101,
  "connection_count": 5
}
```
