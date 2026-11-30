# IRtek UVC SDK (prebuilt, proprietary)

- 提供方：fotric.cn
- 版本：1.0.2.128（RK3506）
- 许可：专有，仅以二进制形式随本 SDK 分发，见同目录 `LICENSE`
- 内容：
  - `lib/libIRtekUVCSDK.so`：红外 UVC 采集、上色和测温参数
  - `include/IRtekUVCSDK/IRtekUVCSDK.h`：对应头文件
- 用途：net_app 红外采集与预览上色。小包带上 `libIRtekUVCSDK.so`，进程不在启动时加载它；`irtek_uvc_dl.*` 在使用时 `dlopen`。`/userdata/parkia/app/lib` 挂到 `/usr/lib/net_app` 后，这个挂载点没有该文件时，从 `/userdata/parkia/backup/lib` 取
