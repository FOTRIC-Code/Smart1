# net_app_mcp

`net_app_mcp` 是设备侧独立 C++17 进程，把 `net_app` 的 loopback JSON HTTP API 暴露为 MCP，覆盖现有读取、配置和控制接口。它不加载 UVC SDK，不读取 `net_app` 私有状态，也不修改发现服务。`net_app` 未启动时，MCP 仍监听并报告后端状态。

当前范围是 M0–M4 代码能力：双协议最小 Streamable HTTP JSON 响应、66 个工具、1 个状态资源、健康检查、单 worker 有界队列和 RTP 报警游标查询。保留原有工具，并包装 `net_app` 第 7 节全部 JSON GET/PUT/POST API，以及接受设备本地 `file_path` 的固件 multipart 上传。没有 SSE、Session、prompts 或资源订阅。新增写接口和升级尚未做真实设备验收。

## 运行

默认地址为 `http://<device-ip>:12000/mcp`，默认监听 `0.0.0.0:12000`，默认后端为 `http://127.0.0.1`。设备烧录后无需配置文件即可接入。

| 环境变量 | 默认值 | 说明 |
| --- | --- | --- |
| `NET_APP_MCP_HOST` | `0.0.0.0` | MCP 监听地址 |
| `NET_APP_MCP_PORT` | `12000` | MCP 端口，1–65535 |
| `NET_APP_MCP_RTP_PORT` | `8001` | `net_app` 报警 RTP 端口，1–65535 |
| `NET_APP_MCP_TOKEN` | 空 | 可选 Bearer Token；默认为空，不额外增加 MCP 鉴权门槛 |
| `NET_APP_MCP_BASE_URL` | `http://127.0.0.1` | 仅允许无路径的 HTTP loopback URL，路径段由工具注册表提供 |
| `NET_APP_MCP_ALLOWED_HOSTS` | 空 | 额外 Host/Origin 白名单；私有 IPv4 且端口匹配时自动接受 |

直接运行即可使用局域网 IP：

```sh
./net_app_mcp
```

需要 Bearer Token 时：

```sh
NET_APP_MCP_TOKEN='replace-with-secret' ./net_app_mcp
```

Token 只从环境读取，不写入日志或响应。MCP 不增加第二套权限规则，默认无 Token 与 `net_app` 接入方式一致；读取、配置、重启、复位、格式化等操作是否允许及其业务校验由 `net_app` 和网络层决定，MCP 不因操作危险而从列表隐藏。Host 默认接受监听端口的 loopback 和 RFC1918/链路本地 IPv4，公网 IP、任意域名和 `null` Origin 仍拒绝；DNS 名称可通过 `NET_APP_MCP_ALLOWED_HOSTS` 显式加入。

## 协议

### Modern `2026-07-28`

每个 POST 必须携带：

- `MCP-Protocol-Version: 2026-07-28`
- `Mcp-Method`，与 JSON body 的 `method` 完全一致
- `params._meta.io.modelcontextprotocol/protocolVersion: 2026-07-28`
- `params._meta.io.modelcontextprotocol/clientCapabilities`，JSON object
- `tools/call` 的 `Mcp-Name` 等于 `params.name`；`resources/read` 的 `Mcp-Name` 等于 `params.uri`

支持 `server/discover`、`tools/list`、`tools/call`、`resources/list/read`。discover 返回 `supportedVersions:["2026-07-28","2025-11-25"]` 和 `capabilities`，不以顶层 `protocolVersion/serverInfo` 代替。所有成功 result 含 `resultType:"complete"` 和 `_meta["io.modelcontextprotocol/serverInfo"]`；discover/list/read 另含 `ttlMs:5000` 和 `cacheScope:"private"`。

不支持版本返回 HTTP 400 与 `-32022`，且 `error.data.supported` 列出两个支持版本；头部不一致返回 HTTP 400 与 `-32020`。未知方法返回 HTTP 404 与 `-32601`，资源不存在返回 `-32602`。

### Legacy `2025-11-25`

支持 `initialize`、`notifications/initialized`、`ping`、`tools/list/call`、`resources/list/read`。`initialize` 要求字符串 `params.protocolVersion` 和 object `params.capabilities`；对客户端提出的版本进行协商，响应服务端支持的 `2025-11-25`，capabilities 缺失仍返回 `-32602`。initialized 通知返回 HTTP 202 空响应，ping 返回 `result:{}`。tools/call 和 resources/read 允许可选 `_meta`。legacy 不添加 `resultType`、TTL 或 `cacheScope`，不发送 `Mcp-Session-Id`。资源不存在返回 `-32002`。

两种协议都只提供普通 JSON 响应，不建立 Session，不提供 SSE。GET/DELETE 返回 405，其他路径返回 404，认证失败返回 401 和 `WWW-Authenticate: Bearer realm="net_app_mcp"`，Host/Origin 拒绝返回 403。

### 工具结果

成功后端调用的 `structuredContent` 为 `{"data":...}`，其中 `data` 保留 `net_app` 原始数据。`content` 是同一结构的 JSON 文本。后端 HTTP 200 但包络 `code != 0` 时，结果为：

```json
{
  "structuredContent": {
    "error": {
      "kind": "NET_APP_BACKEND_ERROR",
      "message": "原始 message",
      "httpStatus": 200,
      "code": -4,
      "data": null
    }
  },
  "isError": true
}
```

参数类型、必填字段和额外字段在校验失败时也返回 Tool `isError:true`，不会访问后端。modern 额外带 `resultType`，legacy 不带。

写工具使用固定参数 `value`，直接作为 net_app JSON 请求体，不再包一层 `data`。普通写工具的 `value` 为 object；批量 networks/webhooks 为 array。重启、复位、热像校正也要求显式 `value:{}`；格式化使用 `value:{"disk_number":0}`。固件升级例外，使用设备本地 `file_path` 由生产 libcurl 进行 multipart 上传。路径参数使用 `id`、`type`、`stream_id` 或 `channel_id`，存储查询使用六个可选整数 query 参数。

读工具标注 `readOnlyHint=true`、`destructiveHint=false`；写工具标注 `readOnlyHint=false`、`destructiveHint=true`，并用 `idempotentHint` 区分非幂等动作。只使用 MCP 标准注解；这些提示不构成服务端权限检查。

`net_app_status` 与 `net_app://status` 返回 `state`、`last_success`、`last_error`、`device_info`、`uvc_ready` 和 `alarm_stream`。`last_success` 是 Unix 秒或 null。健康状态为 DOWN 时，普通后端工具直接返回 `NET_APP_UNAVAILABLE` 且不调用 client，状态工具和状态资源仍正常返回。`device_info` 成功只代表后端探测成功，因此 `uvc_ready` 固定为 `UNKNOWN`，不能据此声称实时热像已就绪。

### 报警事件

`net_app_alarm_events` 接受可选整数 `after_event_id`（默认 0）和 `limit`（默认 50，最大 100），返回：

```json
{
  "events": [],
  "next_cursor": 0,
  "oldest_cursor": 0,
  "dropped": 0,
  "stream": {
    "state": "LISTENING",
    "last_error": null,
    "reconnects": 0,
    "received": 0,
    "last_event_time": null
  }
}
```

后台通过 `TCP <net_app>:<rtp_port>` 发送 `GET /session?role=alarm`，解析入侵、高温和温度检测三类帧。事件缓冲最多 256 条，溢出丢弃最旧记录并增加 `dropped`；服务端断开后按 250 ms 到 5 s 退避重连。该工具只做游标查询，本版没有 MCP 实时通知或 SSE。

## 构建

需要仓库原有 `app/shared` 中的 cJSON、mongoose、log 和 time_util。所有 C/C++ 源文件均显式列入 `CMakeLists.txt`。

主机无 libcurl-dev 时：

```sh
cmake -S app/net_app_mcp -B app/net_app_mcp/build/host \
  -DNET_APP_MCP_WITH_CURL=OFF -DBUILD_TESTING=ON
cmake --build app/net_app_mcp/build/host --parallel
ctest --test-dir app/net_app_mcp/build/host --output-on-failure
```

OFF 构建使用有总超时的 socket HTTP client，因此 Python HTTP 集成测试仍调用真实后端路径。Windows MinGW 使用 `platform/time_util_compat.c` 适配 shared 的 POSIX 时间接口；Linux 和生产构建直接编译 shared `time_util.c`。

Buildroot 生产配置：

```sh
cmake -S app/net_app_mcp -B <build-dir> \
  -DAPP_SHARED_ROOT=<sdk>/app/shared \
  -DNET_APP_MCP_WITH_CURL=ON -DBUILD_TESTING=OFF
cmake --build <build-dir> --parallel
cmake --install <build-dir>
```

正式 Buildroot 包位于 `buildroot/package/net_app_mcp/`，依赖 `libcurl`，安装目标为 `/usr/bin/net_app_mcp`。包登记、板级 defconfig、独立 init、增量构建和 OTA 清单已同步接入；首次构建与实机结果仍以实际验收为准。

## 测试

- `tests/test_protocol.cpp`：无 gtest 的编号断言，覆盖 discover 双版本与 namespaced serverInfo/clientCapabilities、HTTP400 和 `error.data.supported`、legacy 协商及可选 `_meta`、66 工具清单与严格 Schema、GET/PUT/POST method/path/body、固件升级 upload 调用、storage query、写注解、DOWN 零调用与 READY 业务调用、Token/挑战头、Host/Origin 端口、资源错误、长度比较和健康线程 join。
- `tests/test_async_executor.cpp`：编号断言覆盖 worker 正常完成、容量满拒绝、停止拒绝和重复停止。
- `tests/test_alarm_parser.cpp`：构造三类报警、分片输入、截断、非法 marker、未知类型、非法 message 长度和缓冲淘汰/游标。
- `tests/http_integration.py`：Python stdlib 启动 fake HTTP `net_app` 和 RTP 报警服务，验证 modern/legacy、GET/PUT/POST 路径和 body、66 工具清单、业务错误、资源、401、405、慢工具并发，以及 RTP 断线后重连并收到第二条报警。

主机测试不需要 UVC、真实设备或 libcurl。Linux CTest 4/4 已通过；官方 MCP Inspector 的 modern/legacy 工具列表、状态调用和资源读取已通过。本次全量扩展的 ARM libcurl 生产构建、真实设备写操作和升级仍需重新验收；UVC、RTP 和 OTA 也未完成实机验收。

详细边界见 `docs/ARCHITECTURE.md`，工具支持情况见 `docs/INTERFACE_MATRIX.md`。
