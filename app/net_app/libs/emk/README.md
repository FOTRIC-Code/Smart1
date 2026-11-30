# emk

面向嵌入式与单片机的轻量流媒体转发与预录库（C11 独立实现，MIT 许可证）。输入支持 **RTSP 拉流** 或 **H.264 / H.265 Annex-B 视频帧/码流**；输出保留三路核心协议：**RTSP 播放**、**WebRTC 播放（ICE-lite）**、**GB28181 设备端上行**；内置 **流请求/无人观看回调** 与 **提前视频录制（预录默认最长 1 分钟，时长可调）**。

## 目录结构与 VS 解决方案

工程精简为 3 个项目（`emk` 核心共享库、`emk_demo` 测试与演示项目、`mbedtls` 第三方库）：

- `include/emk/`：公共头文件 `emk.h` 与网络移植层 `emk_net.h`
- `src/`：协议栈、流管理与预录核心源码（RTSP、WebRTC、GB28181、MP4/Annex-B 录制、RTP/PS、加密与系统移植）
- `docs/`：[架构说明](docs/architecture.md)、[视频格式对比](docs/video-formats.md) 与 [可选硬件 OSD 插件及设备能力核查](docs/osd.md)
- `tests/`：一体化演示与测试项目 `emk_demo`（包含 **网页状态/视频流/预录控制台** 与 **自动化接口测试套件**）

## 编译与自测

Windows（Visual Studio 2019 + CMake）：

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build -G "Visual Studio 16 2019" -A x64
cmake --build build --config Release --target emk_demo
build\Release\emk_demo.exe --self-test
```

一次 CMake 只编一个库，两份要分开配置。

基础款 `libemk.so`：转发、播放和录像，不含字符叠加。

```sh
cmake -S . -B build-base -DCMAKE_BUILD_TYPE=Release
cmake --build build-base -j
# 产物：build-base/libemk.so
./build-base/emk_demo --self-test
```

升级款 `libemk_osd.so`：包含基础款的全部能力，另加硬件字符叠加。运行时再 `dlopen` 设备上的 `librockchip_mpp.so` 和 `librga.so`，不把厂商库打进这个 so。设备节点和分辨率限制见 [docs/osd.md](docs/osd.md)。

```sh
cmake -S . -B build-osd -DCMAKE_BUILD_TYPE=Release -DEMK_WITH_OSD=ON
cmake --build build-osd -j
# 产物：build-osd/libemk_osd.so
./build-osd/emk_demo --self-test
./build-osd/emk_osd_test
```

上面两个目录用的是编译机自己的编译器。编出来的 `libemk.so` 是宿主机架构（如 x86-64），拷到 RK3506 上 `dlopen` 会失败。设备库要单独开一个目录，用固件 SDK 的 Buildroot 工具链交叉编译。

RK3506B 是 32 位 ARM、EABI5、hard-float，用户态 `time_t` 和文件偏移都是 64 位。工具链文件在固件至少完整编过一次之后才有：

`SmartOne/buildroot/output/rockchip_rk3506_board/host/share/buildroot/toolchainfile.cmake`

它会带上设备 rootfs 的 sysroot，以及 `-D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64`。不要改用发行版的 `arm-linux-gnueabihf-gcc`，glibc 版本不一致时，设备上会报 `GLIBC_x.xx not found`。

基础款：

```sh
cmake -S . -B build-rk3506 \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/SmartOne/buildroot/output/rockchip_rk3506_board/host/share/buildroot/toolchainfile.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DEMK_BUILD_DEMO=OFF
cmake --build build-rk3506 -j
# 产物：build-rk3506/libemk.so
```

升级款换成 `-DEMK_WITH_OSD=ON`，产物是 `build-rk3506/libemk_osd.so`。`emk_demo` 是在编译机上跑的自测，交叉编译时关掉。WebRTC 用的 mbedtls 裁剪在 `src/emk_mbedtls_config.h`，两条命令都会带上。

编完确认是设备能加载的库：

```sh
file build-rk3506/libemk.so
# ELF 32-bit LSB shared object, ARM, EABI5
```

已发布的 armhf 预编译在对应版本的 Release 附件里，文件名是 `libemk.so` 和 `libemk_osd.so`。

RTOS / 单片机（lwIP 或自定义网络栈，按需裁剪）：

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel \
  -DEMK_NET=LWIP -DEMK_MAX_POLL=16 -DEMK_MAX_TIMER=16 \
  -DEMK_USE_MBEDTLS=OFF -DEMK_WITH_WEBRTC=OFF -DEMK_WITH_RECORD=ON
```

在调用 `emk_server_create` 前，可通过 `emk_sys_set` 注入单片机时钟、随机数与内存分配器；无 BSD/lwIP 套接字时编译加 `-DEMK_NET=NONE` 并调用 `emk_net_set`。

## 核心新增能力

### 1. 视频流请求回调 & 流未观看回调

通过 `emk_server_set_stream_callbacks(srv, on_request, on_no_viewer, user)` 注册：

- **视频流请求回调 (`emk_stream_request_fn`)**：当客户端通过 RTSP (`DESCRIBE`/`SETUP`)、WebRTC (`emk_webrtc_answer`) 或 GB28181 (`INVITE`) 请求播放某路流时同步触发。可在回调内直接按需调用 `emk_stream_create`、`emk_pull_rtsp` 或唤醒硬件编码器送入 IDR 帧；返回 `0` 放行，返回负值拒绝播放（如鉴权拦截）。
- **流未观看回调 (`emk_stream_no_viewer_fn`)**：当某路流持续 `no_viewer_delay_ms`（默认 `15000ms`，可通过配置或 `emk_server_set_no_viewer_delay` 调整，`0` 表示最后一个观众断开即刻触发）没有任何外部观看端时触发。可在回调内安全调用 `emk_pull_stop`、`emk_stream_close` 或让编码器休眠。内部旁路 `emk_stream_tap` 不计入观看端人数。

### 2. 提前视频录制（预录 + 续录，时长可调）

- **环形预录缓冲**：每路流自动在内存中按关键帧对齐维护最近一段时间的视频帧，**默认最长保留 1 分钟（`cfg.prerecord_ms = 60000`）之前的视频**，可通过 `emk_config`、`emk_server_set_record_defaults` 或 `emk_stream_set_prerecord` 动态调大/调小（设为 `0` 关闭）。
- **录制输出**：支持 `EMK_RECORD_MP4`（标准 MP4，样本在 `mdat`，`moov` 在关文件时写到末尾；H.264 为 `avc1`，H.265 为 `hvc1`）与 `EMK_RECORD_ANNEXB` 裸流。文件录像边录边写 `mdat`，结束时回写长度并追加 `moov`。无文件回调不能 seek，关文件时一次写出完整 MP4。同一 `emk_stream` 可连续启动多个同时活动的录制任务，各任务独立输出和完成；`emk_record_stop` 会停止该流的全部任务，`emk_record_status` 的 `active_tasks` 返回活动任务数。
- **灵活时长控制**：`pre_ms` 指定往前追溯多久之前的视频（`-1` 使用默认最长预录时长），`duration_ms` 指定触发后继续录制多久（`-1` 使用可调的默认录制时长 `cfg.record_duration_ms`，`0` 立即将预录历史导出成片，也可随时调用 `emk_record_stop` 提前结束）。
- **并发与封面**：同一路流可同时启动多个独立录制任务；`emk_record_set_mp4_cover()` 使用同目录临时文件安全改写 `moov/udta/meta/ilst/covr`。`moov` 在文件末尾，前面的 `mdat` 逐字节保留。
- **精确录像时长**：每帧按真实时间戳间隔累计 90 kHz tick，写入 `stts`，并同样写入 `mvhd`、`tkhd`、`mdhd`。没有 `moof`，播放器只读这一处时长，Android 与 iOS 显示同一段长度。
- **多网卡与弱网**：`emk_webrtc_answer_for_ip()` 可按每次请求指定 ICE host candidate；WebRTC peer 缓存最近 128 个 SRTP 包并响应 Generic NACK 重传。
- **JPEG 封面**：录像结束后可调用 `emk_record_set_mp4_cover(file_path, jpeg_data, jpeg_size)`。该 API 处理 EMK 生成的 MP4，使用同目录临时文件重写并 `rename` 替换，在 `moov` 下加入 `udta/meta/ilst/covr`；`moov` 之前的字节逐字节保留，任何失败都不会改动原文件。

## 演示与测试项目（`emk_demo`）

启动服务（默认监听 HTTP `8080`、RTSP `8554`）：

```bat
build\Release\emk_demo.exe
```

浏览器打开 `http://localhost:8080/`：

1. **状态与视频流页**：实时查看流状态、观看人数、预录缓存秒数、回调触发计数与日志；支持 **模拟视频帧输入（H.264 / H.265 热像、彩条、雷达）** 与 **视频流输入（RTSP 拉流 / Annex-B 裸流）** 在线切换与 WebRTC 实时播放；可直接测试输入新流名按需建流、无人观看自动休眠、修改预录/续录时长、一键导出预录 `.mp4` 并在网页内直接回放与下载。
2. **接口测试与调试页**：支持一键运行全部 **13 个模块（410 项校验）** 自动化测试，以及单接口交互调用调试。
