# net_app_mcp 架构

## 边界与模块

```text
Agent
  │ MCP Streamable HTTP JSON /mcp
  ▼
mongoose listener → McpService → ToolRegistry → HttpClient → net_app HTTP
       │                  │              │                         │
       │                  │              └→ HealthMonitor ─────────┘
       │                  └→ Token / Host / Origin / version validation
       └→ AsyncExecutor（1 worker，容量 32）→ response queue → main drain
```

- `McpService`：无 mongoose 依赖的 HTTP 与 JSON-RPC 核心，分别实现 modern `2026-07-28` 和 legacy `2025-11-25`。
- `ToolRegistry`：数据驱动的 Tool Schema、参数校验和 GET/PUT/POST 路径来源；写工具的 `value` 直接序列化为 net_app JSON body。路径不含 scheme，client base 默认 `http://127.0.0.1`，避免重复拼接 `http`。
- `HttpClient`：生产使用 libcurl；无 curl 主机构建使用 socket client。两者都有连接和总超时，响应上限 4 MiB。
- `HealthMonitor`：仅一个后台线程，周期调用 `GET system/device_info`，有界退避并缓存状态。
- `AsyncExecutor`：一个 worker、容量 32；仅普通 `tools/call` 入队。`net_app_status`、协议发现、列表和资源读取保持同步快速路径。
- `net_app` 独占 UVC 和业务数据。本进程没有相关链接或直接访问。

## 启动与停止

服务先完成配置 fail-closed 校验并成功监听，再启动健康线程。后端不存在不影响监听。SIGINT/SIGTERM 后停止接收，`AsyncExecutor` 拒绝新任务并 join，主线程最后一次 drain 响应，随后停止健康线程并释放 mongoose 和 HTTP client。慢后端调用不再阻塞 mongoose 事件循环。

```mermaid
sequenceDiagram
    participant Init as init/用户
    participant MCP as net_app_mcp
    participant Mon as mongoose listener
    participant Health as HealthMonitor
    participant Net as net_app
    Init->>MCP: 启动进程
    MCP->>MCP: 校验 HOST/PORT/base URL（TOKEN 可选）
    MCP->>Mon: 监听 0.0.0.0:12000/mcp
    MCP->>Health: start（单线程）
    Health->>Net: GET system/device_info
    Note over MCP,Net: net_app 不存在也不退出 MCP
    Init->>MCP: SIGINT/SIGTERM
    MCP->>Health: stop 并 join
    MCP->>Mon: 释放监听与连接
    MCP-->>Init: 退出
```

## 健康检查与恢复

状态语义：

- `DOWN`：连接、DNS 或超时失败，尚未取得有效 device_info。
- `PROBING`：正在执行探测。
- `READY`：最近一次 device_info 的 HTTP、JSON 包络和 data object 均有效。
- `DEGRADED`：后端可建立 HTTP 交互，但状态码、包络、业务 code 或 device_info 数据无效。

成功每 2 秒探测；失败退避为 250、500、1000、2000、4000、5000 ms，之后保持 5 秒上限。等待按 20 ms 有界切片检查停止标志，join 不依赖平台条件变量行为。状态保留最近成功时间和 device_info；失败错误写入 `last_error`。没有任何可靠公开字段时 `uvc_ready=UNKNOWN`。

```mermaid
sequenceDiagram
    participant Health as HealthMonitor 单线程
    participant Net as net_app
    participant Tool as net_app_status/resource
    loop 周期探测与自动恢复
        Health->>Net: GET system/device_info（连接 250 ms，总计 1200 ms）
        alt 传输失败/超时
            Net--x Health: 无有效响应
            Health->>Health: DOWN + last_error，指数退避至 5 s
        else HTTP/JSON/code/data 无效
            Net-->>Health: 非成功包络
            Health->>Health: DEGRADED + last_error
        else 有效 device_info
            Net-->>Health: code=0 + data object
            Health->>Health: READY + last_success + device_info
        end
    end
    Tool->>Health: snapshot
    Health-->>Tool: 状态快照；uvc_ready=UNKNOWN
```

## Modern 工具调用

每个 POST 先认证和校验 Host/Origin，再校验协议头、body 与 namespaced `_meta`。discover 的 `supportedVersions` 同时列出 modern 和 legacy，serverInfo 位于 `_meta["io.modelcontextprotocol/serverInfo"]`。版本不支持与头部不一致均返回 HTTP 400，前者在 `error.data.supported` 中列出支持版本。

真实工具不把健康缓存当作其他接口的结果；健康状态为 DOWN 时直接返回 `NET_APP_UNAVAILABLE`，不调用 HTTP client，状态工具和资源仍可读取。

```mermaid
sequenceDiagram
    participant Agent
    participant HTTP as mongoose/McpService
    participant Registry as ToolRegistry
    participant Net as net_app
    Agent->>HTTP: POST /mcp tools/call + Version/Method/Name + _meta
    HTTP->>HTTP: Token、Host/Origin、版本与头部一致性校验
    HTTP->>Registry: name + arguments
    Registry->>Registry: 整数/必填/额外字段校验及健康状态检查
    alt Health=DOWN
        Registry-->>HTTP: NET_APP_UNAVAILABLE + isError=true，不调用 Net
    else 可调用后端
        Registry->>Net: GET/PUT/POST 对应路径及原始 JSON value
        alt HTTP 200 且 code=0
            Net-->>Registry: 原始 data
            Registry-->>HTTP: data + isError=false
        else HTTP 200 且 code!=0 或调用失败
            Net-->>Registry: 原始 code/message/data 或传输错误
            Registry-->>HTTP: 结构化 error + isError=true
        end
    end
    HTTP-->>Agent: content + structuredContent + isError + resultType=complete + namespaced serverInfo
```

## Legacy 初始化

```mermaid
sequenceDiagram
    participant Agent
    participant HTTP as McpService
    Agent->>HTTP: initialize(客户端 protocolVersion, capabilities)
    HTTP-->>Agent: 协商为服务端 2025-11-25 + capabilities + serverInfo
    Note over HTTP: capabilities 缺失拒绝；不添加 modern 字段或 Session
    Agent->>HTTP: notifications/initialized
    HTTP-->>Agent: HTTP 202 空响应
    Agent->>HTTP: ping
    HTTP-->>Agent: result={}
```

## 安全与资源上限

- 默认监听 `0.0.0.0:12000`。MCP 不额外增加鉴权或第二套权限规则，默认无 Token 与 net_app 一致；所有读写、重启、复位和格式化操作的服务端权限及业务校验由 net_app/网络层决定。
- 设置 Token 后，Bearer Token 使用不截断长度差的常量时间内容比较；不记录 Token 或 Authorization。401 带 `WWW-Authenticate: Bearer realm="net_app_mcp"`。
- Host 接受监听端口的 loopback 和 RFC1918/链路本地 IPv4；公网 IP、任意域名必须通过 `NET_APP_MCP_ALLOWED_HOSTS` 显式加入。Origin 使用同一白名单规则，`null` 和任意公网 Origin 拒绝。
- MCP 请求体上限 1 MiB，后端响应上限 4 MiB；Tool 参数拒绝额外字段。
- 不创建 Session，不输出 `Mcp-Session-Id`，无 SSE 长连接和订阅队列。
- 健康检查只有一个线程，退避有上限，没有按请求创建线程。

## 有界 worker

- 普通后端 `tools/call` 提交到 1 个 worker、容量 32 的固定队列；快速方法和 `net_app_status` 不排队。
- worker 完成结果放入进程内响应队列；mongoose 主循环每 10 ms drain，按连接 ID 回传。大响应不经过跨线程 socket。
- 队列满时返回 HTTP 503 和 JSON-RPC `-32603`，不调用 `net_app`；连接已断开时结果直接丢弃。
- worker 注册前已包含在启动路径；停止时拒绝新任务、丢弃未开始任务并 join，不按请求创建线程。
- 主机 socket fallback 只支持 Content-Length 或连接关闭响应，不用于替代生产 libcurl。

## RTP 报警

`RtpAlarmClient` 使用同一个 mongoose manager 连接 loopback RTP 端口（默认 8001），主循环调用 `tick()` 处理握手超时和 250 ms 到 5 s 的退避重连。握手成功前先缓存 HTTP 响应头并限制 8 KiB；后续字节交给流式解析器，自动处理跨 TCP 包的分片和连续多帧。

解析器严格校验 TCP/RTP/frame/body 长度、三类报警数值和 96 字节 message 上限。未知报警类型丢弃但保持连接。有效事件写入 256 条有界缓冲，溢出淘汰最旧记录并累计 `dropped`；`net_app_alarm_events` 用单调 cursor 查询，不把通知当可靠传输。

```mermaid
sequenceDiagram
    participant Agent
    participant MCP as net_app_mcp
    participant Alarm as net_app RTP
    Agent->>MCP: tools/call net_app_alarm_events(after, limit)
    MCP-->>Agent: 当前缓冲事件 + next_cursor
    MCP->>Alarm: TCP connect + GET /session?role=alarm
    Alarm-->>MCP: HTTP 200
    Alarm->>MCP: 二进制报警帧（可能分片）
    MCP->>MCP: 解析并 append 有界缓冲
    Alarm--xMCP: 连接断开
    MCP->>MCP: 保留事件，退避重连
    MCP->>Alarm: 重新握手
    Agent->>MCP: 用 next_cursor 继续查询
```

## 已知后续工作

### M2

有界 worker 已实现，主机慢后端测试验证快速状态工具不被阻塞。仍需在真实设备上验证 DTO、UVC、`net_app` 后启动/重启和长期运行。

### M3

RTP 客户端、三类帧解析、有界事件缓冲、游标查询、握手超时和主机断线重连已实现。仍需真实设备报警、长时间断网/恢复和 EventBuffer 溢出验收；MCP 实时通知/SSE 不在当前范围。

### M4/M5

JSON 读写工具已注册并通过 fake 主机的 method/path/body 回归；`system/device_upgrade` 通过设备本地 `file_path` 由生产 libcurl 以 multipart 上传，最大 128 MiB。真实设备写入、升级、权限一致性和危险操作验收尚未完成。`media/webrtc` 是 raw SDP，不纳入 JSON 工具范围。审计、限流、真实设备 DTO/UVC/RTP 和 OTA 验收尚未完成。Buildroot 登记、独立 init、增量构建、ARM 生产构建和 tiny 打包已完成；官方 MCP Inspector 的 modern/legacy 工具列表、状态调用和资源读取已通过。首个第五进程基线仍需整包部署，后续才能通过 tiny OTA 更新本服务。
