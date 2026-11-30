# SD 卡状态与设备测试

接口契约见 `ARCHITECTURE.md` §7.10。实现：`libs/storage/sd_card.*`、`http_api/http_api_storage.c`。

`GET /storage/info` 每次现场计算 `status`，不缓存。net_app 不做热插拔轮询；启动时按 `g_config.storage.attr` 挂一次，之后只在 PUT `attr` 或格式化后再挂。

设备节点：`/dev/mmcblk0p1`（优先）或整盘 `/dev/mmcblk0`。挂载点：`/userdata/parkia/record`。

## 1. `status` 含义

| `status` | 枚举 | 判定 |
| --- | --- | --- |
| （空数组 `[]`） | — | `/dev/mmcblk0` 与 `/dev/mmcblk0p1` 都不存在（没插卡） |
| `0` | `NET_STORAGE_STATUS_NORMAL` | 已挂到 `/userdata/parkia/record`。配置 `attr=1` 的故意只读也是 0 |
| `1` | `NET_STORAGE_STATUS_UNFORMATTED` | 有块设备，但没挂上，且没有格式化失败标记 |
| `2` | `NET_STORAGE_STATUS_ERROR` | `/var/run/sdcard.format.error` 存在；或已挂上且配置可写（`attr=0`），却是内核 `ro` / 写探测失败 |

**未格式化**在本产品里不是“全新空白盘”的统称，而是：卡还在，但不能当 FAT 录像盘用。例如没分区、不是 vfat、分区表损坏。需要网页格式化成 FAT。拔卡不是 1。

## 2. 设备上模拟

root shell。先确认卡在、卷是可写（`attr=0`）：

```bash
ls -l /dev/mmcblk0*
grep parkia/record /proc/mounts
ls /var/run/sdcard.format.error 2>/dev/null
curl -s http://127.0.0.1/storage/info
```

不要拔卡。拔卡得到 `data: []`，不是 1 也不是 2。

### 2.1 未格式化（`status = 1`）

擦掉 FAT，让 `mount -t vfat` 失败。会清掉卡上录像。

```bash
sync
umount /userdata/parkia/record || umount -l /userdata/parkia/record
DEV=/dev/mmcblk0p1; [ -b "$DEV" ] || DEV=/dev/mmcblk0
dd if=/dev/zero of="$DEV" bs=1M count=1
sync
```

查：`curl -s http://127.0.0.1/storage/info` → `status` 为 **1**。

若仍是 0：确认 `/proc/mounts` 里已没有 `parkia/record`，再重启 net_app（启动时会再挂一次，擦过 FAT 后应失败并保持 1）。

恢复：网页格式化，或：

```bash
mkfs.vfat -F 32 -n PARKIA /dev/mmcblk0p1
# 重启 net_app，或 PUT /storage/info/0 改一次 attr
```

### 2.2 错误（`status = 2`）

卡仍挂着，变成意外只读。配置必须是 `attr=0`；故意设成 `attr=1` 是正常状态 0。

```bash
blockdev --setro /dev/mmcblk0
mount -o remount,ro /userdata/parkia/record
```

查：`curl -s http://127.0.0.1/storage/info` → `status` 为 **2**。  
`grep parkia/record /proc/mounts` 选项里应有 `ro`。

`blockdev --setro` 与 `remount,ro` 都是运行时，重启 net_app 后可能被重新挂成可写。需要持续 2 时不要重启，或改走格式化失败标记：

```bash
echo 1 > /var/run/sdcard.format.error
```

`/var/run` 是 tmpfs，重启也会消失。

恢复：

```bash
rm -f /var/run/sdcard.format.error
blockdev --setrw /dev/mmcblk0
mount -o remount,rw /userdata/parkia/record
```

## 3. 对照

| 操作 | 块设备 | 已挂载 | format.error | GET |
| --- | --- | --- | --- | --- |
| 拔卡 | 无 | — | — | `[]` |
| 擦 FAT / 非 FAT / 无分区 | 有 | 否 | 无 | `status=1` |
| `blockdev --setro` + `remount,ro` 且 `attr=0` | 有 | 是 | 无 | `status=2` |
| `echo 1 > /var/run/sdcard.format.error` | 有 | 任意 | 有 | `status=2` |
| `attr=1` 故意只读 | 有 | 是（ro） | 无 | `status=0` |
