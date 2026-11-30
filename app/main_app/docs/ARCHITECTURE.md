# main_app 架构

入口守护。开机后拉起 `app_bin`（默认 `/usr/bin/net_app`），并负责 BLE 配网。`net_app` 不读配网协议。GATT 字段和报文见 [docs/provisioning/](../../../docs/provisioning/README.md)。

## 启动

```text
log_init
→ ble_config_init          # /etc/cfg/main_app，读 app_bin 与配网状态
→ ble_provision_init
→ ble_button_init
→ 关掉 USB 自动休眠，ble_wifi_ensure_ready   # 拉起 wlan0
→ 已配网：先恢复 AP 或 STA，再 launch_app，不启 BLE
  STA 配置带 scan_ssid=1。手机热点在客户端断开后信标里不带名字，
  广播扫描会一直停在 SCANNING；定向探测才会让手机应答。
→ 未配网：先 launch_app，再 ble_init
→ 主线程约每 10ms：BLE、配网、复位键、看护 app_bin
→ 退出：stop_app → ble_led_deinit
```

`app_bin` 由本进程 `fork` + `execl`，不由 init 脚本拉起。子进程异常退出时退避重启（1s 起、上限 30s）；60s 内超过 5 次则停止重启。稳定运行 60s 后退避回到 1s。

- **停止 `app_bin`（`stop_app`）**：只发送 `SIGTERM` 并按单调时钟等待干净退出（最多 10s），绝不发送 `SIGKILL`；若超时仍未退出，留由 `supervise_app` 后续非阻塞回收，避免强杀打断在途 USB 控制传输。
- **拉起 `app_bin`（`spawn_app`）**：启动前先检查是否仍有同名进程（含尚未退出的旧子进程或外部遗留实例，按进程名精确匹配不误杀 `net_app_mcp`）；如存在则先发送 `SIGKILL` 并短暂等待其退出，再 `fork` + `execl` 拉起新实例。

配网成功后重启 `app_bin`，并在 10s 后停 BLE，把射频留给 Wi-Fi。这 10s 留给手机收 GATT 结果。

## 模块

| 目录 | 只做 |
| --- | --- |
| `main.c` | 启动顺序、拉起和看护 `app_bin` |
| `ble/` | 广播、GATT、BlueZ advertising helper |
| `ble_provision.c` | 首配、重配、复位后的状态推进 |
| `ble_wifi.c` | 准备 `wlan0`，恢复或切换 AP / STA |
| `ble_config.c` | 读 `/etc/cfg/main_app/config.json` 的 `app_bin` 与配网结果 |
| `ble_button.c` | 长按恢复出厂配网 |
| `led/` | 配网等待 / 在线 |
| `libs/` | 本进程自带的 json、file、platform。log 与 time 用 `app/shared/libs/` |

## 首次配网

```mermaid
sequenceDiagram
  participant M as main.c
  participant B as ble
  participant P as ble_provision
  participant W as ble_wifi
  participant A as app_bin
  M->>A: 未配网也先拉起
  M->>B: ble_init
  B->>P: GATT 写入 STA 或 AP
  P->>W: 连接或开热点
  W-->>P: 成功或失败
  P-->>B: Notify 结果
  M->>A: 成功后重启
  Note over M,B: 10s 后停 BLE
```

复位键或 BLE 复位会清配网并重新广播。`app_bin` 继续跑，下次配网成功再重启它。
