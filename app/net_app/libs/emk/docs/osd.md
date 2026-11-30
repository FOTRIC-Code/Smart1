# `libemk_osd` 硬件解码、OSD 叠加与硬件再编码插件

`libemk` 默认只负责 H.264 / H.265 视频流转发与预录，不触碰像素，也不包含任何编解码依赖。

当需要在设备端对已编码视频流叠加时间、通道号或自定义位图（OSD）再对外分发时，可通过编译期开关单独构建独立库 **`libemk_osd`**。该插件完全使用芯片内置硬件电路完成「硬解 → 2D 硬件叠加 → 硬编」，绝不使用 CPU 软解或软编兜底。

---

## 1. 如何查看设备是否具备对应硬件能力

在目标嵌入式 Linux 设备上启用 `libemk_osd` 前，**以下 4 项条件必须全部成立**；缺少任意一项即视为不具备本插件所需的硬件能力，`emk_osd_probe()` 与 `emk_osd_open()` 会直接返回错误。

### 第 1 项：检查内核设备节点与读写权限

在设备终端执行：

```sh
ls -l /dev/mpp_service /dev/video-dec0 /dev/video-enc0 /dev/rga /dev/dma_heap/
```

**判定标准**：
- `/dev/mpp_service`（MPP 总入口）和 `/dev/rga`（2D 硬件加速）必须存在，且运行程序的用户对其拥有读写权限（`rw`，非 `root` 用户通常需加入 `video` 用户组：`usermod -aG video <用户名>`）。
- `/dev/video-dec0` 与 `/dev/video-enc0` 必须存在。**注意**：在瑞芯微厂商内核中，这两个路径是 MPP 内部登记节点（甚至可能显示为普通属性文件而非 V4L2 字符设备），用 `v4l2-ctl` 打不开属于正常现象，只要节点存在即可。
- `/dev/dma_heap/`（如 `system`、`cma`）或 `/dev/dri/card0` 至少有一处可供分配零拷贝 `dma-buf`。
- 若缺少上述任一节点，说明内核未启用瑞芯微 `mpp_service`（`rkvdec` / `rkvenc`）或 `rga` 驱动，**不可用**。

### 第 2 项：检查系统中的 MPP 硬件编解码动态库

`libemk_osd` 不打包、也不在链接期绑死厂商 `.so`，而是在运行时通过 `dlopen` 按以下顺序查找第一份可用且符号完整的库：
1. `librockchip_mpp.so`
2. `librockchip_mpp.so.1`
3. `librockchip_mpp.so.0`

在设备终端执行：

```sh
ldconfig -p | grep rockchip_mpp
find /lib /usr/lib -name "librockchip_mpp.so*" 2>/dev/null
```

**判定标准**：至少能找到上述三个文件名之一（例如安装了 `librockchip-mpp1` 包），否则**不可用**。

### 第 3 项：检查系统中的 RGA 2D 叠加动态库

运行时通过 `dlopen` 按以下顺序查找第一份可用的 RGA 库：
1. `librga.so`
2. `librga.so.2`
3. `librga.so.2.2.0`

在设备终端执行：

```sh
ldconfig -p | grep librga
find /lib /usr/lib -name "librga.so*" 2>/dev/null
```

**判定标准**：至少能找到上述三个文件名之一（例如安装了 `librga2` 包），且芯片包含支持前景 Alpha 叠加的 RGA2 单元，否则**不可用**。

### 第 4 项：检查输入视频分辨率上限（<= 4096 × 4096）

虽然 RK3588 的 `rkvdec` / `rkvenc` 支持到 8K 硬编解码，但负责 Alpha 图层叠加的 **RGA2 硬件最大输出尺寸为 `4096 × 4096`**（板上 RGA3 虽支持 8128 宽但不具备同等 OSD 叠加能力）。

- 视频流的宽与高均不超过 `4096`（如 1080p、2K、4K `3840×2160`）：**可用**。
- 宽或高超过 `4096`（如 8K 流）：**不可用**，会话会主动拒绝并返回参数错误。

> 编译出 `osd_demo` 后，也可直接运行 `./osd_demo --probe` 一键输出程序化探测结论。

---

## 2. 板上其它硬件电路说明（不要混用）

SoC 上常存在其它多媒体或计算模块，**它们存在不代表 H.264 / H.265 硬件 OSD 可用**，本插件也不会调用它们：

| 模块 / 软件库 | 用途 | `libemk_osd` 是否使用 |
|---|---|---|
| `rkvdec` + `rkvenc` + `RGA2` | H.264 / H.265 硬解、NV12 上叠加 ARGB8888、H.264 / H.265 硬编 | **使用（唯一生产路径）** |
| `av1d` | 独立 AV1 硬件解码器（无对应 AV1 硬编） | 不用 |
| `vdpu` / `vdpu2` | MPEG-2 / MPEG-4 / H.263 / VP8 老格式解码 | 不用 |
| `jpegd` / `jpege` | 独立 JPEG 编解码核（与视频编码器分离） | 不用 |
| `IEP2` | 传统隔行扫描去隔行电路 | 不用 |
| `Mali-G610` (GPU) / `rknpu` (NPU) | 3D 渲染与神经网络推理，非视频编解码器 | 不用 |
| `libv4l-rkmpp` | Chromium 浏览器专用的 V4L2 包装层，底层仍是同一套 MPP | 不用（不作为后备） |
| `FFmpeg` / `GStreamer` | 通用多媒体框架，体积大，且许多固件未装或无瑞芯微插件 | **完全不需要、不依赖** |

---

## 3. 已核对实机示例：FriendlyElec NanoPi R6S (RK3588S)

在 `NanoPi R6S`（Ubuntu 24.04.3 ARM64，内核 `6.1.141`）上的实测结果：

- **设备节点**：`/dev/mpp_service`、`/dev/rga`、`/dev/video-dec0`、`/dev/video-enc0`、`/dev/dma_heap/system` 全部就绪。
- **系统运行库**：已安装 `librockchip-mpp1`（`/lib/aarch64-linux-gnu/librockchip_mpp.so.1`）与 `librga2` `2.2.0`（`/lib/aarch64-linux-gnu/librga.so.2`）。
- **编解码与 2D 规格**：`RKVDEC`（`0x53813f05`）× 2 核、`RKVENC`（`0x50603312`）× 2 核、`RGA2` × 1 核（最大输出 `4096 × 4096`）。
- **并发路数上限**：最多同时开启 **2 路** 硬件 OSD 会话（对应 2 颗硬件编码核）。

---

## 4. 两款独立编译与分开发布指令

工程按需编译并发布为两个不同规格的库：
1. **基础款（`libemk`）**：默认编译，只做视频流的转发、播放与基础录制，不含任何 OSD 代码，体积最小。
2. **OSD 款（`libemk_osd`）**：加 `-DEMK_WITH_OSD=ON` 编译，**完整包含基础库全部转发/播放功能 + 硬件解码/RGA叠加/再编码与 `.ttf` 多语言 OSD 功能**。使用 OSD 款的应用只需链接 `libemk_osd` 这一个库即可。

### 1) 编译与发布「基础款」（`libemk.so`）

```sh
cmake -S . -B build-base -DCMAKE_BUILD_TYPE=Release
cmake --build build-base -j

# 产物：build-base/libemk.so（仅转发与播放，无 OSD 符号）
./build-base/emk_demo --self-test

# 独立打包发布基础款（libemk.so + emk.h + emk_net.h）
cmake --install build-base --prefix ./dist-base
```

### 2) 编译与发布「OSD 款」（`libemk_osd.so` = 基础库 + OSD 功能）

显式传入 `-DEMK_WITH_OSD=ON` 才会把 OSD 能力编入，产出 `build-osd/libemk_osd.so`：

```sh
cmake -S . -B build-osd -DCMAKE_BUILD_TYPE=Release -DEMK_WITH_OSD=ON
cmake --build build-osd -j

# 产物：build-osd/libemk_osd.so（含基础库全部功能 + 硬件 OSD 功能）
./build-osd/emk_demo --self-test
./build-osd/emk_osd_test

# 启动实机演示（默认监听 RTSP 8554 与 WebRTC 控制台 8080）
./build-osd/osd_demo --ttf plugins/osd/examples/sample_multilang.ttf --font-size 28

# 独立打包发布 OSD 款（libemk_osd.so + emk.h + emk_net.h + emk_osd.h + 文档与示例）
cmake --install build-osd --prefix ./dist-osd
```


---

## 5. 多语言支持：直接使用外部 `.ttf` 字体文件

### 5.1 设计原则：不在库内内置字库、无需二次转换

为保证嵌入式库小巧聚焦，`libemk_osd` **不在库内内置任何中文、日文、韩文、俄文等非 ASCII 字库**，同时**也不依赖系统安装 `libfreetype.so`**（未绑定外部字体时仅保留 760 字节基础 ASCII 数字与符号供时间戳兜底）。

当需要显示其它国家语言文字时，**无需对字体做任何离线打包或格式转换**，直接将外部标准的 TrueType 字体文件（`.ttf` 或 `.ttc`）传给 `libemk_osd` 即可：
- 库内集成轻量纯 C11 TrueType 轮廓解析（支持 `cmap` Format 4/12、简单字形二次贝塞尔曲线与复合重音/部首字形）与 4× 超采样非零环绕抗锯齿光栅化器，内部自带 128 槽 LRU 字形缓存，动态时钟刷新几乎零 CPU 开销。
- 随附一个轻量的标准示例字体文件 [`plugins/osd/examples/sample_multilang.ttf`](../plugins/osd/examples/README.md)（Apache-2.0 许可，约 `9 KB`，含中/日/韩/俄/西/德常用监控字形）；实际部署时直接替换为设备或业务自备的任意 `.ttf` / `.ttc` 文件即可。

### 5.2 在 C 代码中直接加载与使用 `.ttf` 文件

支持**从文件路径直接加载**或**从内存 / Flash 缓冲区直接加载**，内部带线程安全引用计数，同一字体对象可绑定给多路视频流会话共享：

```c
#include "emk/emk_osd.h"

/* 1. 直接加载外部标准 .ttf / .ttc 文件（指定像素字高，如 1080p 推荐 28~36）
 *    无文件系统设备可直接调用 emk_osd_font_load_mem(ttf_bytes, ttf_len, 28) */
emk_osd_font *font = emk_osd_font_load_file("/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", 28);
if (!font) {
    /* 字体文件不存在或非合法 TrueType 轮廓字体 */
    return -1;
}

/* 2. 绑定到已打开的硬件 OSD 会话（多路会话可共享同一个 font） */
emk_osd_set_font(osd_sess, font);
emk_osd_set_label_style(osd_sess, 0xFFFFFFFFu, 0xA0101824u, 1);

/* 3. 直接传入任意 UTF-8 多国语言文本，库自动完成抗锯齿光栅化并交由 RGA 硬件叠加 */
emk_osd_set_label(osd_sess, 32, 32, "通道01 前门热像监控 36.5℃ 2026-11-17 12:00:00");
/* 也可直接传入日文 / 韩文 / 俄文 / 西文等（取决于所传 .ttf 文件包含的字符集）：
 * emk_osd_set_label(osd_sess, 32, 32, "カメラ01 赤外線監視 正常");
 * emk_osd_set_label(osd_sess, 32, 32, "채널01 카메라 정상");
 * emk_osd_set_label(osd_sess, 32, 32, "Камера-01 Тепловизор Норма");
 */

/* 4. 释放调用方持有的引用：
 *    只要 osd_sess 仍绑定着该字体，内部引用计数会安全保留数据直至会话关闭或切换新字体；
 *    若需中途解绑恢复纯基础 ASCII 模式，可调用 emk_osd_set_font(osd_sess, NULL)。 */
emk_osd_font_free(font);
```

### 5.3 命令行演示示例 (`osd_demo`)

```sh
# 加载示例 .ttf 或系统任意 .ttf 运行 1080p 多语言硬件 OSD 演示
./build-osd/osd_demo \
  --ttf plugins/osd/examples/sample_multilang.ttf \
  --font-size 28 \
  --label "通道01 前门热像监控 正常"
```


