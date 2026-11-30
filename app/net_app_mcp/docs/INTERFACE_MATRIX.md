# 接口支持矩阵

当前注册 66 个 MCP 工具：保留原有 11 个，并覆盖 `net_app/docs/ARCHITECTURE.md` 第 7 节的全部 JSON GET/PUT/POST API，以及二进制固件上传。主机 fake 已验证协议、Schema 和代表性 method/path/body；这不表示新增写操作已经通过真实设备验收。

MCP 不额外增加鉴权或第二套安全规则，默认无 Token 与 `net_app` 一致。权限、参数业务校验和危险操作行为由 `net_app` 与网络层决定；重启、复位、格式化等不会从工具列表隐藏。

## System

| MCP Tool | net_app HTTP | 参数 |
| --- | --- | --- |
| `net_app_status` | 健康线程的 `GET system/device_info` 快照 | 无；不代表 UVC ready |
| `net_app_device_info` | `GET system/device_info` | 无 |
| `net_app_set_device_info` | `PUT system/device_info` | 必填 object `value`，仅 `name` 有意义 |
| `net_app_restart` | `PUT system/device_restart` | 必填 `value:{}`；admin、非幂等 |
| `net_app_reset` | `PUT system/device_reset` | 必填 `value:{}`；admin、非幂等 |
| `net_app_upgrade_device` | `POST system/device_upgrade` | 必填设备本地 `file_path`；multipart 上传，admin、非幂等、最大 128 MiB |
| `net_app_get_time` | `GET system/time` | 无 |
| `net_app_set_time` | `PUT system/time` | 必填 object `value` |
| `net_app_get_ntp_server` | `GET system/ntp_server` | 无 |
| `net_app_set_ntp_server` | `PUT system/ntp_server` | 必填 object `value` |
| `net_app_get_networks` | `GET system/networks` | 无 |
| `net_app_set_networks` | `PUT system/networks` | 必填 array `value` |
| `net_app_get_network` | `GET system/networks/{id}` | 必填整数 `id` |
| `net_app_set_network` | `PUT system/networks/{id}` | `id` + object `value` |
| `net_app_get_port` | `GET system/port` | 无 |
| `net_app_set_port` | `PUT system/port` | 必填 object `value` |
| `net_app_get_ftp` | `GET system/ftp` | 无 |
| `net_app_set_ftp` | `PUT system/ftp` | 必填 object `value` |
| `net_app_test_ftp` | `POST system/ftp/test` | 必填 object `value`；非幂等 |
| `net_app_get_webhook` | `GET system/webhook` | 无 |
| `net_app_set_webhook` | `PUT system/webhook` | 必填 object `value` |
| `net_app_get_webhooks` | `GET system/webhooks` | 无 |
| `net_app_set_webhooks` | `PUT system/webhooks` | 必填 array `value` |
| `net_app_get_system_status` | `GET system/status` | 无 |

## Streaming 与 Image

| MCP Tool | net_app HTTP | 参数 |
| --- | --- | --- |
| `net_app_get_streaming_channels` | `GET streaming/channels` | 无 |
| `net_app_get_streaming_channel` | `GET streaming/channels/{stream_id}` | 必填整数 `stream_id` |
| `net_app_get_streaming_channel_status` | `GET streaming/channels/{stream_id}/status` | 必填整数 `stream_id` |
| `net_app_get_image_params` | `GET image/channels/{channel_id}/image_params` | 必填整数 `channel_id` |
| `net_app_set_image_params` | `PUT image/channels/{channel_id}/image_params` | `channel_id` + object `value` |
| `net_app_get_image_flip` | `GET image/channels/{channel_id}/image_flip` | 必填整数 `channel_id` |
| `net_app_set_image_flip` | `PUT image/channels/{channel_id}/image_flip` | `channel_id` + object `value` |

## Thermal

| MCP Tool | net_app HTTP | 参数 |
| --- | --- | --- |
| `net_app_get_thermal_lens_info` | `GET thermal/lens_info` | 无 |
| `net_app_calibrate_thermal` | `PUT thermal/thermal_calibrate` | 必填 `value:{}`；非幂等 |
| `net_app_get_thermal_shutter_mode` | `GET thermal/thermal_shutter_mode` | 无 |
| `net_app_set_thermal_shutter_mode` | `PUT thermal/thermal_shutter_mode` | 必填 object `value` |
| `net_app_get_thermal_shutter_time` | `GET thermal/thermal_shutter_time` | 无 |
| `net_app_set_thermal_shutter_time` | `PUT thermal/thermal_shutter_time` | 必填 object `value` |
| `net_app_get_thermal_range` | `GET thermal/thermal_range` | 无 |
| `net_app_set_thermal_range` | `PUT thermal/thermal_range` | 必填 object `value` |
| `net_app_get_thermal_params` | `GET thermal/thermal_params` | 无 |
| `net_app_set_thermal_params` | `PUT thermal/thermal_params` | 必填 object `value` |
| `net_app_get_thermal_color_dist` | `GET thermal/color_dist` | 无 |
| `net_app_set_thermal_color_dist` | `PUT thermal/color_dist` | 必填 object `value` |
| `net_app_get_thermal_gain` | `GET thermal/gain` | 无 |
| `net_app_set_thermal_gain` | `PUT thermal/gain` | 必填 object `value` |
| `net_app_get_thermal_preset_palettes` | `GET thermal/preset_palettes` | 无 |
| `net_app_get_thermal_palette` | `GET thermal/palette` | 无 |
| `net_app_set_thermal_palette` | `PUT thermal/palette` | 必填 object `value` |
| `net_app_get_thermal_unit` | `GET thermal/thermal_unit` | 无 |
| `net_app_set_thermal_unit` | `PUT thermal/thermal_unit` | 必填 object `value` |

## Parkia 报警、联动与布防

| MCP Tool | net_app HTTP | 参数 |
| --- | --- | --- |
| `net_app_get_intrusion_alarm` | `GET thermal/intrusion/alarm` | 无 |
| `net_app_set_intrusion_alarm` | `PUT thermal/intrusion/alarm` | 必填 object `value` |
| `net_app_get_high_temp_alarm` | `GET thermal/high_temp/alarm` | 无 |
| `net_app_set_high_temp_alarm` | `PUT thermal/high_temp/alarm` | 必填 object `value` |
| `net_app_get_temp_detect_alarm` | `GET thermal/temp_detect/alarm` | 无 |
| `net_app_set_temp_detect_alarm` | `PUT thermal/temp_detect/alarm` | 必填 object `value` |
| `net_app_get_alarm_trigger` | `GET alarm/triggers/{type}` | 必填整数 `type`，2–4 |
| `net_app_set_alarm_trigger` | `PUT alarm/triggers/{type}` | `type` + object `value` |
| `net_app_get_alarm_schedule` | `GET alarm/schedule/{type}` | 必填整数 `type`，2–4 |
| `net_app_set_alarm_schedule` | `PUT alarm/schedule/{type}` | `type` + object `value` |

## Storage 与 RTP 游标

| MCP Tool | net_app 来源 | 参数 |
| --- | --- | --- |
| `net_app_get_storage_info` | `GET storage/info` | 无 |
| `net_app_set_storage_info` | `PUT storage/info/{id}` | 整数 `id`（0–255）+ object `value` |
| `net_app_search_alarm_data` | `GET storage/alarm_datas` | 可选 `alarm_type/channel_id/start_timestamp_us/stop_timestamp_us/page_no/page_size` |
| `net_app_format_storage` | `POST storage/format` | 必填 object `value`，含 `disk_number`；admin、非幂等 |
| `net_app_get_format_progress` | `GET storage/format` | 无 |
| `net_app_alarm_events` | RTP `role=alarm` 有界缓冲 | 可选 `after_event_id`、`limit`(1–100)；无实时推送 |

存储查询 query 顺序固定为 `alarm_type`、`channel_id`、起止微秒时间戳、`page_no`、`page_size`；`page_size=0` 保留 net_app 的只查 total 语义。时间戳接受不超过 JSON 安全整数的非负整数。

## Schema 与结果约定

- 所有工具均为 `additionalProperties=false`。写工具的 `value` 必填，并直接作为 net_app JSON body，不使用 Base64 或额外 `data` 包装。
- 读工具标 `readOnlyHint=true`、`destructiveHint=false`；写工具标 `readOnlyHint=false`、`destructiveHint=true`。只使用 MCP 标准注解。
- 重启、复位、格式化在描述中标记 admin；FTP 测试、校正、重启、复位、格式化标 `idempotentHint=false`。
- `net_app` HTTP 200 但包络 `code!=0` 时仍返回 Tool `isError=true`，保留原始 `code/message/data`。
- 健康状态 DOWN 时普通后端工具快速返回 `NET_APP_UNAVAILABLE`，不调用 client；`net_app_status`、状态资源和 RTP 游标仍可用。

## 待补与未支持

| 类别 | 状态 |
| --- | --- |
| `media/webrtc` | 非 JSON raw SDP，且不属于第 7 节标准 JSON API，当前不包装 |
| `thermal/data`、`thermal/capture`、marker、DPC、thermal resolution/LUT/overlay | `net_app` 未支持，不注册 |
| 用户管理、视频 channels/overlay、声像 | `net_app` 未支持，不注册 |
| SSE、Session、prompts、Resource subscribe、MCP 实时报警通知 | 未实现；RTP 游标查询保留 |
| 多设备、跨 App、统一 HLAPI | 不在设计范围内 |
| `discovery_app` | 不修改，使用固定端口和 `/mcp` |

## 验证边界

Linux GCC 13.3 主机 CTest 4/4 通过：66 工具 modern/legacy 清单、严格 Schema、GET time、PUT thermal_params、POST ftp/test、storage query、restart method/path/body 和注解、upgrade 本地路径与 upload 调用、JSON 业务错误、worker、RTP parser，以及真实 socket PUT/POST 集成。既有只读能力曾有 SmartOne 验证基线；新增写工具、真实设备升级、权限一致性、UVC、真实报警、长期运行和 OTA 尚未验收。
