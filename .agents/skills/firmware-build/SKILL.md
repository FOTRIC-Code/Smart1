---
name: firmware-build
description: 用 ./build.sh 编译、重打包、签名并产出 Parkia.Cube 固件。在被要求编译 SDK、增量或全量构建应用、打整包镜像或小包升级、清理后重建、发布固件、切换启动介质，或排查 Buildroot、内核、U-Boot 构建失败时使用。
compatibility: 适用于本仓库的 ./build.sh。命令、产物名和包列表都按本仓库写死。需要 bash、Buildroot 工具链、pnpm、node、openssl、pigz。
---

# 固件构建

`./build.sh` 是本仓库唯一的固件构建入口。**不要**直接 `make -C buildroot`、`make kernel` 或调用 `device/rockchip/common/scripts/build.sh` 来代替它 —— 那样会跳过 app 重编、签名和打包步骤。

## 任务清单

```text
任务进度：
- [ ] 1. 判断该用哪个模式（增量 / --rebuild / clean + --rebuild / publish）
- [ ] 2. 确认版本号 -v 和启动介质 --boot-medium
- [ ] 3. 执行构建
- [ ] 4. 核对 dist/ 产物
```

## 模式选择

| 场景 | 命令 |
| --- | --- |
| 只改了 `app/*` 或 `app/www` | `./build.sh`（默认增量） |
| 改了 kernel / u-boot / buildroot 配置 / 新增源文件目录 | `./build.sh --rebuild` |
| 构建树状态可疑、要复现全新构建 | `./build.sh clean && ./build.sh --rebuild` |
| 出正式固件（全量 + 签名 + sha256） | `./build.sh publish -v <版本> -k <私钥>` |

**关键前提**：增量模式要求已存在构建树，否则报 `no existing build tree; run ./build.sh --rebuild first`。新检出的仓库必须先 `--rebuild` 一次。

## 常用命令

```sh
./build.sh                                  # 日常开发：重编五 app + www，重打包
./build.sh --rebuild -v 1.0.0.1             # 全量构建，保留已有产物
./build.sh clean                            # 清理 dist/ output/ buildroot/output/ www/output
./build.sh publish -v 1.0.0.1 -k keys/ota_private.pem
./build.sh --boot-medium SD_CARD            # 默认 SPI_NAND
./build.sh --rebuild-third-party            # 强制重编 net_app 第三方库（zlm）
./build.sh fetch-sdk                        # 重新下载/校验 SmartOne-SDK 底包
./build.sh kernel | uboot | rootfs | menuconfig | shell | help
```

增量会 `dirclean` 并重编 `emk`、`main_app`、`net_app`、`fab_app`、`discovery_app`、`net_app_mcp`，同时构建 www，再重打 rootfs 和 `update.img`。

环境变量等价形式：`VERSION` / `PRIVATE_KEY` / `RK_BOOT_MEDIUM` / `SMARTONE_SDK_URL`。

`-k` 支持空值（CI 传 `-k %private_key_path%` 展开为空时跳过签名，不报错）。

## 产物（都在 `dist/`）

| 文件 | 说明 |
| --- | --- |
| `parkia_cube_fw_V<ver>.img` | 整包，来自 `output/firmware/update.img` |
| `parkia_cube_tiny_fw_V<ver>.bin` | 小包升级：net_app、main_app、discovery_app、fab_app、net_app_mcp、`libIRtekUVCSDK.so`、`www/`、`data.json`，以及可选的 `sign`。EMK 以 `libemk.a` 和 `libmbedtls.a` 链在 net_app 里。不再生成过渡包 |
| `sha256_V<ver>.txt` | 仅 `publish` 生成 |
| `parkia-cube-opt_V<ver>.tar.gz` | 仅 `pack-opt` |

打小包时用临时目录，打完即删，不保留暂存。私有库是 `libIRtekUVCSDK.so`，每次都从 `app/net_app/libs/irtek/lib/` 复制，不用 `target/usr/lib/net_app` 里已经装过的文件。这个库打包和进程启动都不加载，`dlopen` 时才打开。`/userdata/parkia/app/lib` 会挂到 `/usr/lib/net_app`，只看这个挂载点；没有该文件时，用 `/userdata/parkia/backup/lib` 里的同名文件。源文件缺失时 `parkia_die` 直接退出。`app/net_app/libs/emk/` 是完整 EMK 工程，由 Buildroot 包 `emk` 单独编成 `libemk.a` 和 `libmbedtls.a`，net_app 只链接这两个静态库，不单独打包。net_app 每次安装把当前的 `libIRtekUVCSDK.so` 写进 rootfs，盖掉 target 里的旧文件，并删掉残留的 `libemk.so`。

`net_app_mcp` 首次加入设备时必须先用整包建立包含新 `S14_Upgrade` 和 `S60net_app_mcp` 的基线。旧安装器不会识别第五进程，旧 rootfs 也没有新 init；后续 tiny OTA 才能通过 slot 安装并重启 bind 更新它。

## 增量模式做了什么

顺序固定（`build.sh` 里 `parkia_main` 的 `incremental` 分支）：

1. `parkia_build_www` — `make -C app/www build`（安装依赖并构建网页）
2. `parkia_rebuild_app_packages` — `emk` 和五个 app 先 `-dirclean` 再 `-rebuild`
3. `parkia_repack_firmware` — 重新生成 `rootfs.img` 和 `update.img`
4. `parkia_sign_net_app` — 有 `-k` 时对 `net_app` 签名
5. `parkia_collect_full` — 把 `update.img` 拷到 `dist/`
6. `parkia_pack_tiny` — 打小包升级包

## 硬性约束

- **Buildroot 本地包用 stamp 记录进度**：普通 `make` 感知不到 `app/*` 源码改动。手动操作 Buildroot 时必须自己 `make <pkg>-dirclean <pkg>-rebuild`。
- **`rsync -au` 只增加不删除**：源文件删掉后若不 `dirclean`，旧文件会留在 `build/<pkg>-<ver>/` 里继续参与编译。2026-09-24 `discovery_app` 因此混编了两版 `network_manager.h`，结构体偏移错位、设备搜不到。所以不能为了省时间去掉 `dirclean`。
- **新增 `app/net_app/*.c|*.cpp` 必须加进 `NET_APP_SOURCES`**（`app/net_app/CMakeLists.txt`），否则静默不编译。
- 首次构建若 `buildroot/dl` 为空，会从 `docs/dl.tar.gz` 播种下载缓存；无该包则在线下载（很慢）。
- 新检出没有 `device/rockchip/.chip` 符号链接时，SDK 会退化成交互式选择菜单。持续集成没有终端时会卡住，而且退出码仍为 0。`build.sh` 已用 `parkia_ensure_chip_link` 预先建好，不要绕过。
- 编译机依赖：`pnpm` 或 `npm`（也可来自 `/opt/nodejs/current/bin`、nvm）、签名用的 `openssl`、`pack-opt` 用的 `pigz`。缺依赖时的报错见 [排错对照表](references/troubleshooting.md)。

## 排错

先看 [references/troubleshooting.md](references/troubleshooting.md) 的报错对照表。原则：

- 偶发/状态可疑 → 先 `./build.sh clean` 再来一次，而不是逐包手工修
- app 行为是旧的 → 九成是 `dirclean` 没生效或产物没重新收集，确认 `buildroot/output/*/build/<pkg>-*/` 时间戳
- 只在持续集成里卡住、本地正常 → 优先看 `.chip` 链接、有没有终端、凭据有没有传进去

## 参考

- 统一入口脚本：[`build.sh`](../../../build.sh)（顶部注释含全量模式说明）
- 宿主依赖：[`docs/build-host-deps.md`](../../../docs/build-host-deps.md)
- Windows/WSL 环境：[`docs/windows-wsl-setup.md`](../../../docs/windows-wsl-setup.md)
- 架构与端口：[`docs/architecture.md`](../../../docs/architecture.md)
