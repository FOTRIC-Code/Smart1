# ZLMediaKit legacy 备用实现

本目录只用于 EMK 无法满足需求时回退到 ZLMediaKit。当前构建、rootfs 安装和
tiny OTA 均不得引用这里的文件。

- 上游：<https://github.com/ZLMediaKit/ZLMediaKit>
- 许可：MIT，见 `LICENSE`
- `libmk_api.so`：RK3506 armhf 预编译 ZLMediaKit C API
- `include/`：与预编译库匹配的公开头文件
- `src/`：原 net_app ZLM 调用、编码及 `dlopen` 封装

## 回退检查点

回退不是切换一个宏，需要作为一次完整的视频后端变更执行并重新验证：

1. 在 `app/net_app/CMakeLists.txt` 中用 `src/zlm_*.c` 和
   `src/h264_encoder.c` 替换 EMK 源文件，并加入 `include/`、`src/` 头文件路径。
2. 安装 `libmk_api.so` 到 `/usr/lib/net_app`，通过 `zlm_dl.c` 在
   `app_lib_bind()` 后加载，并从 net_app 的链接里拿掉 EMK 静态库。
3. 将 `video_process`、WebRTC 信令和录像调用切回 `zlm_server` /
   `zlm_encode`。
4. 同步修改 `build.sh` 的 tiny OTA 私有库集合，以及
   `app_lib_bind.c` 里加载时从备份补库的文件名。
5. 更新 `app/net_app/docs/ARCHITECTURE.md` 的视频时序、端口与后端说明。
6. 通过 `./build.sh` 后，上板验证 RTSP `/video/101`、WebRTC、预录、
   MP4 封面、NACK 和 OTA 回滚。
