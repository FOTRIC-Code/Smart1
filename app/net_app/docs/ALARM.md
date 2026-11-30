# Parkia.Cube net_app 报警功能实现说明

本文描述 net_app 三类智能报警（入侵 / 高温 / 温度检测）的检测算法、配置、RTP 推送与联动（FTP / Webhook / 录像）的**运行时实现**。HTTP 接口表与配置落盘路径见 `ARCHITECTURE.md` §7.8–§7.10。

---

## 1. 模块边界

| 模块 | 职责 |
| --- | --- |
| `thermal/` | UVC 取帧、全画面最高温、JPEG 快照、BGR 预览帧、最新 raw 拷贝；**不**做报警判定 |
| `alarm/` | 周期检测、最多 10 秒背景里最老一帧的帧差、组装 `alarm_event_t`、温度检测分钟采样与照片相册 |
| `main_process/` | 报警队列消费、规划录像路径、异步 FTP / Webhook；落盘只在子项 `alarm_worker` / `alarm_store` |
| `libs/ftp/` | FTP / FTPS 缓冲上传（libcurl） |
| `rtp/` | 报警会话握手与二进制帧发送 |
| `video_process/` | EMK 事件 MP4 录像（含预录）；照片合成 MP4；把 `snapshot.jpg` 写入 MP4 封面 |
| `http_api/` | 报警 / 联动 / FTP / Webhook 配置读写 |

约定：

- 报警层**不拥有**推流逻辑；流只在 `video_process`。
- 入侵 FTP 上传的就是落盘的那张 `snapshot.jpg`。高温和温度检测的 FTP 仍从最新预览帧现编码。
- 检测线程直接读 `g_config`，不以 `config_get_*` 做每秒判定。
- `g_dev_info` 是 `net_common` 运行时对象（不落盘、不拷进 `alarm_event_t`）。`main_process` 在启动、`NET_TASK_HTTP_REBIND` 以及每 10 秒发现 IP 变化时写入。地址优先取 `wlan0` 的 IPv4，`wlan0` 没有地址时才用 `usb0`。两边都没有地址时保留上一次的值。Webhook、sqlite `info` 和 RTP `alarm_info.dev_info` 只读它。RTP `alarmer` 的序列号/名称来自 `g_config.hsi_info`，`link_port`/IP 来自 `g_dev_info`。`alarm/` 不碰它。

```mermaid
sequenceDiagram
    participant P as main_process
    participant N as 网卡
    P->>N: 读 wlan0 与 usb0 的 IPv4
    alt wlan0 有地址
        N-->>P: wlan0 地址
        P->>P: 写入 g_dev_info.ip
    else wlan0 没有地址且 usb0 有地址
        N-->>P: usb0 地址
        P->>P: 写入 g_dev_info.ip
    else 两边都没有地址
        N-->>P: 无地址
        P->>P: 保留上一次的 g_dev_info.ip
    end
```

关键文件：

- `alarm/alarm_monitor.c`、`alarm/intrusion_motion.c`、`alarm/temp_detect_history.c`、`alarm/photo_album.c`
- `main_process/main_process.c`、`main_process/alarm_worker.c`、`main_process/alarm_store.c`、`main_process/alarm_transfer.c`、`main_process/main_process_tasks.c`
- `thermal/thermal_uvc_bridge.cpp`、`thermal/thermal_data_provider.*`
- `rtp/rtp_server.c`、`rtp/rtp_wire.c`
- `video_process/video_process.c`、`video_process/stills_mp4.c`、`video_process/mp4_cover.c`

---

## 2. 报警类型

| 值 | 宏 | 说明 | 数据源 | 周期 |
| --- | --- | --- | --- | --- |
| `2` | `NET_ALARM_INTRUSION` | 入侵 | 最新 raw 对比最多 10 秒背景里最老的一帧；报警后锁定，本轮结束再重新收集 | 1 s |
| `3` | `NET_ALARM_HIGH_TEMP` | 高温 | 配置区域内最高温 | 1 s |
| `4` | `NET_ALARM_TEMP_DETECT` | 温度检测 | 最高温分钟中位数序列 | 10 min 一轮 |

- 枚举值 `1` 保留给上游的 `thermal/temp/alarm`，本设备**不实现、不发出**；有效范围由 `NET_PARKIA_ALARM_TYPE_FIRST/LAST`（2–4）界定。
- 灵敏度：`0` LOW / `1` MID / `2` HIGH（`net_enum_alarm_sensitivity_t`）。
- HTTP 路径与 body 中的 `type` 使用**整数枚举**，不用字符串。

---

## 3. 事件管线

```text
alarm_monitor 线程 (1 Hz，CLOCK_MONOTONIC)
  下一拍是上一拍 + 1 秒，打分和抓图算在这一秒里
  → 每秒入队 {t_us, 高温区域最高温, motion} 到内存环形队列（容量 60，满则丢最旧）
  → 入侵这一秒有分数时编码一张 JPEG：比全局那一张更强才替换，否则丢掉
  → check_intrusion() / check_high_temp() / sample_temp_detect()
  → 每 60 次循环: check_temp_detect()
  → publish_event() 把队列快照拷进事件，再 main_process_submit_alarm_event()
        └─ alarm_worker_submit()
              ├─ alarm_store_insert()   // sqlite 行 + SD 就绪时 mkdir 分级路径
              ├─ 入队 (容量 16)
              └─ rtp_push_alarm_event() // type, alarmer, alarm_info, alarm_id；不发 video_path

alarm_worker 线程（main_process 子项；alarm/ 不写文件）
  → 高温 / 温度检测：先写 snapshot.jpg（触发当时的预览），再写 record.mp4
  → 入侵：先记下本段录像窗口，不立刻写截图
        同时把锁定的背景原始帧写成同目录 background.jpg（本帧拉成灰度）
        这段 MP4 从这一帧开始，长度仍是 record_duration_sec
        窗口内运动分数更高才换掉内存里那张 JPEG
        窗口结束才把最高的那张写成 snapshot.jpg，FTP 上传同一张
  → 入侵/高温 data.json 与入侵截图同在窗口结束时写
  → 温度检测 data.json 写本轮 10 个分钟中位数
  → trigger_record_enabled && video_path 非空:
        入侵/高温 → main_task_alarm_record()        // EMK 受理即返回，不等关文件
        温度检测      → main_task_temp_detect_compose()
        MP4 关闭后，把已经落盘的 snapshot.jpg 写入封面
        入侵的截图在窗口结束才有，封面等到文件出现再写
  → 高温 / 温度检测：联动线程里 FTP 再 Webhook
  → 入侵：Webhook 在报警发出后发；FTP 等最高分截图落盘
```

```mermaid
sequenceDiagram
    participant M as alarm_monitor
    participant W as alarm_worker
    participant V as video_process
    M->>M: 每秒编码 JPEG，分数更高才替换
    M->>W: 分数过线，发布报警
    W->>W: 窗口从锁定背景那一帧开始，长度仍是录像时长
    W->>W: 写出锁定背景 background.jpg
    W->>V: MP4 从这一帧起录，封面延后到关文件之后
    M->>M: 窗口内 73、93 继续替换
    W->>W: 窗口结束，写出最高分的 snapshot.jpg
    V->>V: 用这张 JPEG 写 MP4 封面
```

入侵在内存里只留一张 JPEG，而且只留本段窗口里的。这一秒的运动分数比它高才换掉，同一分数不换图。窗口外的旧图在报警发出时丢掉。窗口结束才写成 `snapshot.jpg`，FTP 上传的也是这张，不再另抓一帧。

分级路径（SD 就绪）：`/userdata/parkia/record/{YYYYMMDD}/{intrusion|high_temp|temp_detect}/{id}/`

要点：

- `alarm/` 只判定与内存采样，不 `fopen` / sqlite / 拼 record 路径。
- `video_path` 在落库拿到 `id` 后规划，供 worker 录像与 sqlite `record_path`；RTP / Webhook / sqlite `info` **不带**该路径。
- 入侵 / 高温：仅当 `publish_event()` 返回 0（入队成功）才记下单调时钟；队列满或未初始化则丢弃且不进入冷却。剩余冷却按 `time_mono_us()` 的真实经过时间计算，NTP、手动校时、RTC 写入墙上时钟都不会把它缩短或拉长。
- 事件 `timestamp_us`、`data.json`、录像窗口、布防时段仍用墙上时钟 `time_now_us()` / `time_now_sec()`。入侵窗口的起点是锁定背景那一帧，长度仍是 `record_duration_sec`。高温窗口仍是 `[T-10s, T+余下时长]`。
- 温度检测：无冷却；每 10 分钟一轮独立评估。
- 高温和温度检测的 FTP 与 Webhook 在同一个 job 内顺序执行，FTP 失败不阻止 Webhook；两者都不阻塞录像。入侵的 FTP 不走这个 job，在录像窗口结束、最高分 `snapshot.jpg` 落盘时上传同一张图。
- Webhook 超时 5 s，HTTP 2xx 视为成功；FTP 上传超时 15 s，测试登录超时 5 s。

---

## 4. 检测算法

### 4.0 运动量（入侵使用）

`intrusion_motion_sample()` 在报警线程里每秒调用一次：`thermal_copy_latest_raw()` 拷出最新一帧 raw AD，`alarm_map_regions_to_raw()` 把叠加层多边形映到 raw，然后按以下 6 步算出 `0–100` 的 `motion_level`（区域取样与判定都在 `alarm` 内完成）。

上一轮报警结束后才开始存背景。结束的那一秒只采集，不存背景，也不记分。再过一秒，这一帧才存成新背景，记 0 分，后面的数据对着它。最多留 10 秒（`ALARM_RECORD_PRE_ROLL_SEC`），每帧记下 `time_mono_us()`。打分用这里面最老的一帧。存满 10 秒后，最老的大约是 10 秒前。

报警发出后锁定刚才用来打分的那一帧，锁定期间不再往背景里存新帧。这段入侵录像的第一帧就是这张背景：开录时按它的单调时钟时刻往回取，最长 10 秒，后面补足 `record_duration_sec`。背景不够 10 秒时，视频不再往前收到更早的画面。EMK 仍按关键帧对齐，第一帧落在这张背景前后一个 GOP 内。`data.json` 用触发时记下的这段回溯，和视频从同一帧开始。锁定时间是录像时长和 `no_repeat_minutes` 里较长的那个，用单调时钟计。时间一到，丢掉已存的背景，这一秒不记分，并把采样队列里已经记下的 `motion_level` 标成未采样（-1）。高温记在同一条上的 `max` 不动。再过一秒才开始新的背景和对应的分数，这一秒是 0 分。下一条入侵的 `data.json` 不写这些 -1，所以不会带上一条对着旧背景打出来的分数。旧的分数不必留着凑满 30 条。

```mermaid
sequenceDiagram
    participant M as alarm_monitor
    participant I as intrusion_motion
    M->>I: 上一轮结束后每秒 sample()
    Note over I: 按灵敏度 ±2%/±3%/±5% 全局平移对齐 + R=2 邻域包络 + 最大一团打分
    I-->>M: 与最多 10 秒里最老一帧的 motion
    M->>I: 分数过线且冷却结束，hold(本轮结束时刻)
    Note over I: 锁定这一帧。录像第一帧就是它
    M->>I: 本轮结束时刻到了，再 sample()
    I-->>M: 丢掉背景。这一秒只采集，不记分
    M->>M: 队列里已有的 motion_level 改为 -1
    Note over M: 下一条 data.json 不写这些点
    M->>I: 再过一秒 sample()
    I-->>M: 这一帧是新背景，0 分。之后的数据对着它
```

1. **扣全画面整体漂移与挡片识别**：抽样 256 个点算当前帧相对背景的中位数偏移并扣掉（上限 `±40 AD`）。若当前帧相对上一帧整张图统一跳变 `≥ 24 AD` 且各处偏差 `≤ 4 AD`（打挡片校准），把已经存下的每一帧、基准帧和锁住的背景一起平移，本秒不报警。上一帧只用来认出这次跳变。
2. **统一基准姿态锚定 + 固定内缩中心安全框（GMC，按灵敏度联动 `±2% / ±3% / ±5%`）**：按当前灵敏度设定内缩边距与最大全局位移 `(max_dx, max_dy)`——高灵敏度左右/上下各 `±2%`（`320×240` 下 `±6×±5 px`）、中灵敏度各 `±3%`（`±10×±7 px`）、低灵敏度各 `±5%`（`±16×±12 px`）。所有入库的历史背景帧（原始图像不变，保证导出的 `background.jpg` 原汁原味）与当前帧都对齐到同一张统一基准帧 `s_anchor`，记录各自偏移 `(bg_dx, bg_dy)` 与 `(cur_dx, cur_dy)`；无动静时 `s_anchor` 自动校准到 10 秒窗口的中位数静止姿态。比较时**严格只遍历内缩后的中间安全框 `[max_dx, width - max_dx) × [max_dy, height - max_dy)`**，彻底裁掉四周晃进晃出的抖动边缘带，确保每次“下次”与“上次”比较的始终是同一块中间地面（哪怕两帧分别抓在反向极限风偏，如 `-3%` 对 `+3%`）。
3. **空间邻域包络匹配（ViBe / W4，`R = 2`）**：对中间安全框内的基准坐标 `(x0, y0)`，取当前帧 `(x0 + cur_dx, y0 + cur_dy)` 与背景对应点 `(x0 + bg_dx, y0 + bg_dy)` 周围 `5×5` 邻域的最小/最大温度包络 `[bg_min - 15, bg_max + 15]` 比较。落入包络内的亚像素涂抹、轻微杆体扭转和树叶小幅晃动视为背景；超出包络且周围 `3×3` 至少有 2 个像素同样超出的点才记为有效前景。
4. **只认最大的一团**：前景像素八邻域连通（斜向挨着也算一块），分数只用像素最多的那一块。散开的细条各自很小，加在一起也不报警。
5. **报警后锁定**：`check_intrusion()` 发布事件后调用 `intrusion_motion_hold_background()`。锁定期间不更新背景。本轮结束时，结束的那一秒不存背景、不记分；再过一秒才采集新的背景和对应的分数。检测关掉、区域失效或分辨率变化时，背景和这一轮已经记下的运动分数一起作废，下一帧重新开始。
6. **按有效像素数换算 `0–100` 分**（不再除以画框总面积，大框不稀释远距目标；`< 400 px` 极小框保留占比兜底）：

| 常量 | 值 | 直白含义 |
| --- | --- | --- |
| `INTRUSION_DIFF_THRESHOLD` | `16` | 扣除全图温漂后，相对邻域包络变化 `≥ 16 AD` 计入前景 |
| `INTRUSION_SHIFT_PCT_HIGH / MID / LOW` | `2% / 3% / 5%` | 全局防抖随灵敏度联动：左右与上下各 `±2%`（高）、`±3%`（中）、`±5%`（低），在 `320×240` 下分别为 `±6×±5`、`±10×±7`、`±16×±12 px` |
| `INTRUSION_NEIGHBOR_MATCH_RADIUS` | `2 px` | 局部空间邻域包络半径（`5×5` 窗口），吸收亚像素涂抹与轻微扭转 |
| `INTRUSION_MIN_BLOB_PX` | `175 px` | 最大的一团不足 175 像素记 0 分 |
| `INTRUSION_HIGH / MID / LOW_PX` | `250 / 1000 / 3000 px` | 对应 `motion_level` `30 / 50 / 70`。`12000 px` 才到 100 分 |

约束：

- 单调时钟上还没有一帧早于「现在 − 10 秒」，或 `frame_no` 没变、宽高/像素数变了：只把当前帧和它的单调时间存下来（分辨率变了则清空重来），本秒不判定。上一轮结束的那一秒例外：这一秒不存。
- 挡片打开的帧不会写入 thermal 的最新 raw；挡片恢复首帧的全图跳变会平移已存的帧和锁住的背景，不误报。
- 详见 [入侵报警问题分析、距离调研与验证报告](../../../docs/intrusion-alarm-analysis.md)。

### 4.1 入侵 `NET_ALARM_INTRUSION` (2)

配置 `/etc/cfg/alarm/intrusion.json`，HTTP `GET/PUT thermal/intrusion/alarm`：

```json
{
  "enabled": false,
  "no_repeat_minutes": 5,
  "sensitivity": 1,
  "record_duration_sec": 30,
  "region": []
}
```

`region` 为多边形数组，最多 1 个；每个区域最多 10 个顶点（`NET_MAX_MARKER_POINTS`），`x`/`y` 为预览/码流像素（与网页叠加层同一套坐标）。**PUT 必须带 `region` 字段，缺则拒绝（不沿用设备上已有区域）。** 空数组或无可检测多边形（少于 3 个点）时本规则不生效，不采样、不报警。只统计该多边形内的像素变化；区域外的运动不计入、不报警。

`check_intrusion()` 每秒执行：

1. `enabled == false` 或无可用 `region` → 丢掉已保存的历史帧并返回
2. `intrusion_motion_sample()`：无帧或本秒是挡片跳变 → 返回。否则跟当前背景里最老的一帧比，分数只取最大的一团。本轮报警进行中时，背景是锁定的那一帧，不再更新
3. 按 `sensitivity` 选阈值：

| 灵敏度 | 值 | 阈值 |
| --- | --- | --- |
| LOW | 0 | 70 |
| MID | 1 | 50（默认） |
| HIGH | 2 | 30 |

4. `motion < threshold` → 不报
5. 背景仍处于上一轮锁定中，或 `no_repeat_minutes` 冷却未到（`≤0` 无冷却；否则距上次**成功发布**的单调时钟不足 N 分钟）→ 不报。采样、锁定到期与冷却判定共用同一拍入口记下的单调时钟，避免抓拍编码耗时把冷却判断推过上一轮锁定期而误用旧背景分数。用单独标志表示“尚未发布过”，不用 `0` 当哨兵
6. 锁定本轮背景（无可锁定新背景则不报），组装事件（`type=2`、`motion_level`、`record_duration_sec`、`"intrusion alarm"`）→ 发布
7. 仅发布成功才记下单调时钟

灵敏度调的是 `motion_level` 阈值（`30 / 50 / 70`，对应 `250 / 1000 / 3000 px`）。

### 4.2 高温 `NET_ALARM_HIGH_TEMP` (3)

配置 `/etc/cfg/alarm/high_temp.json`，HTTP `GET/PUT thermal/high_temp/alarm`：

```json
{
  "enabled": false,
  "no_repeat_minutes": 3,
  "alarm_temp": 38.0,
  "record_duration_sec": 30,
  "region": []
}
```

`check_high_temp()` 每秒执行。本秒的区域最高温只读一次，同时写入采集队列和报警判定：

1. `alarm_region_max_temp()` — 无可用 `region` 则本规则不生效；有则只取该多边形内最高温（区域外再热也不报）。区域取样只在 `alarm` 内完成。
2. `temp >= alarm_temp` 且冷却就绪 → 发布事件（`type=3`、`temperature`、`threshold = alarm_temp`、`"high temperature alarm"`）
3. 仅发布成功才记下单调时钟

### 4.3 温度检测 `NET_ALARM_TEMP_DETECT` (4)

配置 `/etc/cfg/alarm/temp_detect.json`，HTTP `GET/PUT thermal/temp_detect/alarm`：

```json
{
  "enabled": false,
  "sensitivity": 1,
  "region": []
}
```

公开字段为 `enabled`、`sensitivity`、`region`；**无** marker / no_repeat / record_duration_sec / slope 阈值。

不看运动，看**对应 region 内最高温随时间的变化趋势**（无可用区域时本规则不生效）。三级节奏：

#### 秒级：`sample_temp_detect()`

- 检测线程用 `CLOCK_MONOTONIC` 睡眠 1 秒，再读一次 `alarm_region_max_temp()`，写入当前分钟缓冲（容量 60）。校时不会把这一秒拉长或压短。
- `enabled` 从真变假时清空分钟缓冲、历史窗口和照片相册。

#### 分钟级：`check_temp_detect()`（每 60 次循环）

1. 分钟缓冲有效读数 `< 20` → 本分钟跳过（清空缓冲，记 WARN）
2. 取本分钟读数的**中位数**作为该分钟样本
3. `temp_detect_take_photo()` 拍一张 BGR 预览照片进相册（`photo_album`，容量 10）
4. 样本写入历史窗口（容量 10）
5. 历史未满 10 个 → 返回，等下一分钟

#### 轮级：历史满 10 个样本（约 10 分钟）

1. `photo_album_finish_round()` 封存本轮 10 张照片
2. `temp_detect_history_trend()` 计算 `baseline` 与 `slope`：
   - **Theil–Sen**：斜率取所有样本对 `(T_j − T_i) / Δt_min` 的**中位数**（45 对），约 29% 离群点不影响结果
   - `baseline` = 前 3 个样本温度的中位数
   - 单位 °C/min。Δt 用采集时的单调时钟 `mono_us`；单调时间不增加的点对跳过。写出的 `timestamp_us` 仍是墙上时钟
3. 阈值按 `sensitivity`：

| 灵敏度 | 值 | 阈值 (°C/min) |
| --- | --- | --- |
| LOW | 0 | 0.10 |
| MID | 1 | 0.05（默认） |
| HIGH | 2 | 0.02 |

4. `|slope| ≥ threshold` → 发布事件（`type=4`、`temperature`、`baseline`、`slope`、`"temperature detect alarm"`）；**升温与降温都触发**
5. 无论是否报警，清空历史窗口，下一分钟开始新一轮（**离散轮次，不滑动**）

温度检测**无** `no_repeat` 冷却，靠 10 分钟轮次天然限频。

#### 三类对照

| | 入侵 | 高温 | 温度检测 |
| --- | --- | --- | --- |
| 特征 | 区域内相对最多 10 秒背景里最老一帧的有效像素评分；报警后锁定到本轮结束（无 region 不报） | 区域内最高温（无 region 不报） | 区域内最高温分钟中位数的 Theil–Sen 斜率（无 region 不报） |
| 判定周期 | 1 s | 1 s | 10 min / 轮 |
| 阈值 | `motion_level` 70/50/30（对应 3000/1000/250 px） | `alarm_temp` °C | 0.10/0.05/0.02 °C/min |
| 冷却 | `no_repeat_minutes` | `no_repeat_minutes` | 无 |
| 录像 | EMK 事件录像 | EMK 事件录像 | 10 张照片合成 MP4 |

---

## 5. 配置与校验

| 接口 | 说明 |
| --- | --- |
| `thermal/{intrusion\|high_temp\|temp_detect}/alarm` | GET/PUT；PUT 合并写 |
| `alarm/triggers/{type}` | `type` 为整数 2–4；body 的 `type` 必须与路径一致 |
| `system/ftp`、`system/ftp/test` | 全局 FTP；PUT/测试时空 `pwd` 表示沿用已存密码；GET/测试响应清空 `pwd` |
| `system/webhook` | GET 返回 id 最大的地址，没有则 `url` 为空；PUT 已存在则不变，有空位则写入空位，已满则替换 id 最小的那条 |
| `system/webhooks` | 全局 Webhook 列表，最多 3 个。PUT 按顺序逐条走单条设置，空数组不改现有列表。被替换的地址由 alarm_transfer 收到 `webhook.removed` |

联动配置示例：

```json
{
  "type": 2,
  "trigger_ftp_enabled": true,
  "trigger_webhook_enabled": false,
  "trigger_record_enabled": true
}
```

默认值：三类报警 `enabled=false`；联动 `ftp=false`、`webhook=false`、`record=true`。

落盘：

| 配置 | 路径 |
| --- | --- |
| 三类报警 | `/etc/cfg/alarm/{intrusion,high_temp,temp_detect}.json` |
| 三类联动 | `/etc/cfg/alarm/trigger_{intrusion,high_temp,temp_detect}.json` |
| FTP / Webhook | `/etc/cfg/device/ftp/config.json`、`/etc/cfg/device/webhook/config.json` |

校验：

- `record_duration_sec` 允许 **30 / 60**（DTO 校验）；加载时非 30/60 一律回落到 30。
- `no_repeat_minutes ≥ 0`；`alarm_temp` 必须是有限数；`sensitivity` 落在 0–2。
- `region` 最多 1 个；每个 `points` 最多 10 个顶点。PUT 必须带 `region` 字段，缺则拒绝。少于 3 个点的区域照样落盘，检测时视为未设置，该类型报警不生效。超过上限的数组使整条 PUT 失败。
- 缺少 `trigger_record_enabled` 时默认 `true`。
- 旧布局迁移：扁平 `trigger.json` 扇出到三个 `trigger_*.json`；`record_config.json` 的时长写入入侵/高温配置后删除。

---

## 6. 报警数据

Webhook 和 RTP 发同一份报警。字段顺序对齐 SDK `net_alarm_info`：`type`、`alarmer`、`alarm_info`、`alarm_id`。设备只发类型 2、3、4。不发 `video_path`。`alarm_id` 超出 `UINT32` 时这一次不发。

| 字段 | 来源 |
| --- | --- |
| `type` | 2 入侵，3 高温，4 温度检测 |
| `alarmer.serial_no` / `device_name` | `g_config.hsi_info` |
| `alarmer.link_port` / `device_ip` | `g_dev_info`，`link_port` 是 HTTP 口，默认 80。`device_ip` 优先 `wlan0`，没有 IPv4 时用 `usb0` |
| `alarm_info.dev_info` | `g_dev_info`：`ip`（与 `device_ip` 同一地址）、`port_no`、`channel_id`（101） |
| `alarm_id` | sqlite 记录 id，4 字节无符号整数 |

`alarm_info` 的公共字段顺序：

```text
timestamp_us
dev_info: ip, port_no, channel_id
类型数值
message
```

| type | 类型数值 |
| --- | --- |
| 2 intrusion | `motion_level` |
| 3 high_temp | `temperature`、`threshold` |
| 4 temp_detect | `temperature`、`baseline`、`slope` |

`message` 为 UTF-8，最长 96。Webhook 把 `temperature` / `threshold` / `baseline` 打成 3 位小数，`slope` 打成 6 位小数。

### 6.1 Webhook

`Content-Type: application/json` 的 POST。JSON 不带 `alarm_info_length` 和 `message_length`。sqlite `info` 与 `GET /storage/alarm_datas` 的 `alarm_info` 只存内层对象，不带这层信封。

入侵：

```json
{
  "type": 2,
  "alarmer": {
    "serial_no": "SN1234",
    "device_name": "SmartOne",
    "link_port": 80,
    "device_ip": "192.168.1.10"
  },
  "alarm_info": {
    "timestamp_us": 1710000000000000,
    "dev_info": {
      "ip": "192.168.1.10",
      "port_no": 80,
      "channel_id": 101
    },
    "motion_level": 72,
    "message": "intrusion alarm"
  },
  "alarm_id": 12
}
```

高温：

```json
{
  "type": 3,
  "alarmer": {
    "serial_no": "SN1234",
    "device_name": "SmartOne",
    "link_port": 80,
    "device_ip": "192.168.1.10"
  },
  "alarm_info": {
    "timestamp_us": 1710000000000000,
    "dev_info": {
      "ip": "192.168.1.10",
      "port_no": 80,
      "channel_id": 101
    },
    "temperature": 85.200,
    "threshold": 80.000,
    "message": "high temp alarm"
  },
  "alarm_id": 12
}
```

温度检测：

```json
{
  "type": 4,
  "alarmer": {
    "serial_no": "SN1234",
    "device_name": "SmartOne",
    "link_port": 80,
    "device_ip": "192.168.1.10"
  },
  "alarm_info": {
    "timestamp_us": 1710000000000000,
    "dev_info": {
      "ip": "192.168.1.10",
      "port_no": 80,
      "channel_id": 101
    },
    "temperature": 37.800,
    "baseline": 36.500,
    "slope": 0.012000,
    "message": "temp detect alarm"
  },
  "alarm_id": 12
}
```

### 6.2 RTP

握手：客户端连接 RTP TCP 端口（默认 8001），发送 `GET /session?role=alarm\r\n\r\n`；服务端回 `HTTP/1.1 200 OK` 和 `Content-Length: 0`，之后直接发二进制帧。网页不解析这路数据。

除 TCP 外层长度为大端外，整数和 `float32` 都是小端，一字节对齐，无填充。字符串定长字段不足补 0。`message` 不含结尾 `\0`。

```text
[8-byte TCP][8-byte RTP][16-byte frame][alarm body]
TCP:   0x24 | 3 reserved | BE32 payload_size
RTP:   V=2, PT=96, marker=1, BE16 seq, BE32 timestamp_ms
Frame: LE16 msg_type=2 | LE16 flags=0 | LE32 body_len | LE64 timestamp_us
```

报警 body 与 6.1 的 JSON 同一顺序。JSON 里没有的两个长度只出现在这里：`alarm_info_length` 在 `alarm_info` 前面，`message_length` 在 `message` 前面。

```text
LE32 type
alarmer (322):
  serial_no[64]
  device_name[128]
  LE16 link_port
  device_ip[128]
LE32 alarm_info_length          // 只计下面的 alarm_info
alarm_info:
  LE64 timestamp_us
  dev_info (70): ip[64], LE16 port_no, LE32 channel_id
  类型数值
  LE32 message_length + message
LE32 alarm_id
```

| type | 类型数值 |
| --- | --- |
| 2 | `LE32 motion_level` |
| 3 | `float32 temperature` + `float32 threshold` |
| 4 | `float32 temperature` + `float32 baseline` + `float32 slope` |

`alarm_info_length` = 8 + 70 + 类型数值字节数 + 4 + `message` 字节数。类型 2 的数值是 4 字节，类型 3 是 8 字节，类型 4 是 12 字节。

---

## 7. 联动：FTP / Webhook / 录像

FTP / Webhook 目标为全局配置，**开关按报警类型**独立。

### 7.1 FTP 快照

入侵上传本段录像窗口里运动分数最高的那张 JPEG。高温和温度检测仍是 `thermal_provider_capture_jpeg()` 抓当前预览帧，再 `ftp_upload_buffer()`。

- 无有效热像帧：本次 FTP 立即失败，不影响 Webhook / 录像。
- 路径模板默认 `Parkia/{yyyyMMddHHmmss}.jpg`，另支持 `{yyyyMMddHHmmssfff}`；模板为空时落 `alarm.jpg`。时间取事件时间戳。
- 远端目录不存在时自动创建；`use_ssl` 为显式 FTPS（连接后 `AUTH TLS`）。

### 7.2 Webhook

报警 JSON 见第 6.1 节。开关按类型，地址是全局配置。

历史记录走 `GET /storage/alarm_datas`（sqlite `info` 列即第 6 节的内层 `alarm_info`；`record_path` / `snapshot_path` / `data_path` 在记录外层）。列表只给路径；网页用设备已有 FTP 服务取 `data.json` / `snapshot.jpg` / `record.mp4`，不增加 HTTP 文件接口。SD 卡循环覆盖删目录时按路径前缀清 sqlite 行；格式化 SD 成功后清空整张 `alarm` 表。

采样线程按单调时钟每秒向环形队列推一条（容量 60，约 1 分钟）。`data.json` 按类型只写该报警用的数值，时间窗则跟录像走：

- **入侵**：与 MP4 同一段。起点是锁定背景那一帧，总长 `record_duration_sec`。背景存满 10 秒时，这段就是 `[T-10s, T+(record_duration_sec-10)s]`。背景更短时，起点跟着那一帧，终点仍补足总长。只保留时间戳落在这段里的 1 Hz 点。30 s 录像在这一段都打过分时是 30 条，60 s 是 60 条。触发后的点此时还不存在，所以 `data.json` 在窗口结束时才落盘。`snapshot.jpg` 也在这时写，取窗口内运动分数最高的一帧。不写 `motion_level < 0` 的点：上一轮结束时，对着那一轮背景打出的分数会被标成 -1，下一条只留下重新采集之后的点，第一条是 0。
- **高温**：与 MP4 同一段。触发时刻为 T，总长 `record_duration_sec`，前 10 s 为预录。只保留时间戳落在 `[T-10s, T+(record_duration_sec-10)s]` 的 1 Hz 点。`max` 是高温配置多边形内的最高温，与报警温度同一次读数。触发后的点此时还不存在，所以 `data.json` 在窗口结束时才落盘。`snapshot.jpg` 在开录前写，是触发当时的画面。
- **温度检测**：本轮 10 个分钟中位数（区域内最高温），一点代表一分钟，时间戳是该分钟取中位数的时刻。录像仍是这 10 张照片合成的 MP4，不是预录。`snapshot.jpg` 在开录前写，是触发当时的画面。

- 入侵：`{"type":2,"samples":[{"t_us":1710000000000000,"motion_level":72}]}`
- 高温 / 温度检测：`{"type":3,"samples":[{"t_us":1710000000000000,"max":38.512}]}`

### 7.3 录像

- 仅当该类型 `trigger_record_enabled == true` 且 `/userdata/parkia/record` 就绪（`net_record_dir_ready()`，由 SD 卡挂载后写 `.record_ready`）时规划 `video_path`；否则 `video_path` 为空，不录像。已有格式化请求在排队或执行时该函数也为假，不再规划新路径；已经规划的文件继续写完。规划路径和落盘 snapshot / data.json / MP4 时，空间是否够用只看 `sd_card_enough_space()`（剩余 ≥ 16MB）。开启循环覆盖且空间不足时会删最早一天的记录后重试，不删正在写入的事件目录。
- 路径：`/userdata/parkia/record/{YYYYMMDD}/{intrusion|high_temp|temp_detect}/{id}/record.mp4`。
- **入侵**：`video_process_record_alarm()` → EMK 并发 MP4 任务。总时长 = `record_duration_sec`。第一帧是锁定的背景：开录时按这张帧的单调时钟时刻回溯，最长 10 秒，其余补足总长。背景不够 10 秒时，不再收录更早的画面。EMK 按关键帧对齐，第一帧落在这张背景前后一个 GOP 内。录满自动结束，并发报警各自独立成文件。EMK 按每帧真实间隔累计 90 kHz tick，写入 `stts`，并同样写入 `mvhd`、`tkhd`、`mdhd`。文件是 `ftyp` + `mdat` + 末尾 `moov`，没有 `moof`。随后把同目录已经写好的 `snapshot.jpg` 写入 `moov` 的封面（`udta/meta/ilst/covr`），前面的 `mdat` 保持不变。
- **高温**：同一条录像路径。总时长 = `record_duration_sec`，其中前 **10 s** 为关键帧对齐预录，其余为触发后实时画面。
- **温度检测**：`video_process_compose_stills_mp4()` 把本轮封存的 10 张照片按时间序合成 MP4（每张 1 s，全关键帧）；相册为空则失败。合成结束后用同一方式写入 `snapshot.jpg` 封面。

---

## 8. 设计决策摘要

1. 上游契约以厂商 SDK customer API 为准；本文档写实现范围与 RTP 字节细节。Webhook 与 RTP 报警体都按 `type`、`alarmer`、`alarm_info`、`alarm_id` 排列，`alarm_info` 带 `dev_info`。
2. 公开配置去掉 marker；入侵 / 高温 / 温度检测共用 `region` 多边形（最多 1 个）。无可用区域时该类型报警不生效；温度检测仅额外暴露 `sensitivity`，内部固定 10 分钟轮次 + 分钟中位数 + Theil–Sen。
3. 温度检测对 `|slope|` 判定，升降温都报；不设冷却，靠轮次限频。
4. 联动目标全局、开关分类型；录像由 `trigger_record_enabled` 控制。`video_path` 只作内部规划（worker / sqlite `record_path`），不进 RTP / Webhook / sqlite `info`。
5. FTP 走 thermal provider 直出 JPEG，与推流线程解耦。
6. `alarm` 只做判定与事件发布，不做推流。
