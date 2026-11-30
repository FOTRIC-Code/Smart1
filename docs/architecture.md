# Parkia.Cube 架构说明

## 工程定位

| 项 | 说明 |
| --- | --- |
| 工程名 | `SmartOne` |
| 完整固件 | `parkia_cube_fw_V{1.0.0.0}.img` |
| App 镜像 | `parkia_cube_tiny_fw_V{1.0.0.0}.img` |
| 日常升级目标 | 仅 App 镜像 |

本仓库在 Rockchip RK3506 SDK 基础上组织：板级配置、自研应用与文档按 SDK 相对路径存放，构建统一走根目录 `build.sh`。

应用层（`net_app` + `www`）：

| 目录 | 职责 |
| --- | --- |
| `app/main_app/` | 入口守护；读取 `app_bin`，负责 BLE 配网并拉起业务进程 |
| `app/net_app/` | 设备后端（HTTP API、视频、报警、链路看护） |
| `prebuilts/apps/fab_app/` | 产测进程（`:8088`：device_info/upgrade/hsi/seal + sensor/*） |
| `prebuilts/apps/discovery_app/` | 局域网 UDP 组播设备发现（`239.255.255.250:9712`） |
| `app/net_app_mcp/` | 独立 MCP 适配进程，只通过 loopback HTTP/RTP 调用 `net_app` |
| `app/www/` | 静态网页；安装到 `/var/www`，由 `net_app` 托管 |

应用层模块边界沿用既有产品线的 `net_app` 设计；驱动、文件系统、Buildroot 仍按 RK3506。

## 应用分层

入口守护：`app/main_app`（二进制名 `main_app`）。

- Boot 时读取 `/etc/cfg/main_app/config.json` 的 `app_bin`
- 默认启动 `/usr/bin/net_app`
- Developer Kit 可把用户 ELF 部署到 `/usr/bin/<name>`，并把 `app_bin` 更新到该路径

默认业务进程：`app/net_app`（二进制名 `net_app`）。

| 模块 | 职责 |
| --- | --- |
| `main.c` | 只做初始化 / 反初始化编排 |
| `net_common/` | `g_config`、`g_system_status` 运行态快照 |
| `http_api/` | mongoose 启停、鉴权、路由、`handle_*`、DTO |
| `http_api/config/` | `/etc/cfg` JSON 持久化（`config_get/set`） |
| `main_process/` | NTP 同步、延迟重启等后台任务 |
| `wireless/` | 查系统当前是 AP 还是 STA，只维护该模式：不通则重连，仍不通再拿新 IP |
| `led/` | LED 状态映射（当前可 stub） |
| `video_process/` | UVC 热像 BGR 经 RGA 转为 I420，minih264 软编 H.264，经 EMK 输出 RTSP/WebRTC |
| `libs/` | mongoose、cJSON、log、file、shell 封装 |

编码规则细节见 [app/net_app/docs/ARCHITECTURE.md](../app/net_app/docs/ARCHITECTURE.md)（含外设热插拔与就绪门禁）。

### 硬性规则

1. **只有** `http_api_*.c` 与 `config_manager.c` 可调用 `config_get_*` / `config_set_*`。
2. 其它模块读运行态必须用 `g_config` / `g_system_status`。
3. Handler 命名：`handle_<域>_<资源>_<方法>`。
4. HTTP 业务结果一律走 `{code,message,data}` 包络。

## 启动与运行逻辑

```text
main()
  → log_init
  → config_init          # 加载 /etc/cfg，填充 g_config
  → wireless_start       # 后台检查当前链路，不通则按原方式恢复
  → http_api_start(port) # mongoose 监听，默认 80
  → main_process_start
  → rtp_server_start     # 报警/原始数据 RTP，默认 8001
  → loop until exit
  → 退出时逆序 uninit
```

### 默认端口

| 服务 | 端口 | 说明 |
| --- | --- | --- |
| HTTP API | 80 | mongoose 业务 API（`provision.http_port_no` / `port_info.http_port_no`） |
| RTSP | 554 | EMK 视频播放 |
| RTP | 8001 | 报警数据 / 原始数据长连接（**不是** HTTP API） |
| WebRTC 信令 | 80 | 与业务 HTTP 同源的 `POST /media/webrtc` |
| WebRTC 媒体 | UDP 8555 | EMK 多会话共享，兼容旧 ZLMediaKit RTC 端口 |
| net_app MCP | 12000 | `net_app_mcp` 的 Streamable HTTP `/mcp`；默认仅 loopback，配置非 loopback 时必须提供 Token |

### Boot 分支

`main_app` 负责 BLE 配网并拉起 `net_app`。`net_app` 的 `wireless/` 不读配网协议：它查 `hostapd` / `wpa_supplicant` 和 `wlan0` 接口类型判断当前是 AP 还是 STA，只维护该模式。STA 不通则 `wpa_cli` 重连并续租原 IP，仍不通再 DHCP 拿新地址；AP 丢地址时把 `192.168.4.1` 配回去。

`net_app_mcp` 由独立 init 启动，不参与 `main_app` 的业务进程切换。它通过 `system/device_info` 周期探测 `net_app`，后端缺失或重启时不退出，恢复后自动重连。UVC、配置和报警仍由 `net_app` 独占。

## 请求处理逻辑

```text
HTTP 请求
  → mongoose ev_handler
  → http_auth_gate
  → 若 POST system/device_upgrade：multipart 落盘 → handle_system_upgrade
  → 否则 dispatch → 对应 handle_*
  → create_response / create_error
  → HTTP 200 + JSON
```

副作用类接口还会触达：

- Wi-Fi / LED：配网、复位、boot
- `main_process`：NTP、`device_restart`、升级后重启

## 必备能力

- SoftAP + 内嵌 mongoose HTTP
- Wi-Fi STA 扫描 / 连接
- `/etc/cfg` 本地配网与系统配置持久化
- 配网复位（API / 物理键等入口）
- LED 状态映射
- `system/status` 接口；产测 API 由 sibling `fab_app` 提供（`sensor/sn` 替代原 `cpu_serial`）

## 目录布局

```text
SmartOne/
  app/net_app/
    libs/emk/          # 完整 EMK 工程，独立编成静态库后由 net_app 链接
  prebuilts/apps/fab_app/         # factory HTTP (:8088)
  prebuilts/apps/discovery_app/   # LAN UDP discovery (:9712)
  app/net_app_mcp/     # net_app MCP adapter (:12000)
  app/www/
  buildroot/package/net_app/
  buildroot/package/fab_app/
  buildroot/package/discovery_app/
  buildroot/package/net_app_mcp/
  device/rockchip/common/overlays/rootfs/custom/root/
  docs/
  build.sh
```

运行时入口（在 `S14_Upgrade` bind 之后）：
`S55main_app` → `/usr/bin/main_app`，
`main_app` → `app_bin`（默认 `/usr/bin/net_app`），
`S60net_app_mcp` → `/usr/bin/net_app_mcp`，
`S61discovery_app` → `/usr/bin/discovery_app`，
`S62fab_app` → `/usr/bin/fab_app`。
IRtek `LD_PRELOAD` 在默认业务进程脚本中设置。

## 固件裁剪

不要物理删除 SDK 源码树。通过 Buildroot 配置、包安装规则、rootfs overlay、init 或 post-rootfs 过滤，避免无关 demo / 测试 / UI / 媒体样例进入最终固件。

## 对外接口范围

必须保持 [../app/net_app/docs/ARCHITECTURE.md](../app/net_app/docs/ARCHITECTURE.md) 第 7 节中的：配网 API、基础管理 API、产测 API、视频流查询 API。
