# Repository Map

本仓库是 SmartOne（RK3506B）的完整固件 SDK，包含芯片 BSP（Linux 6.1 内核、U-Boot、Buildroot）与业务代码（`app/` 应用、buildroot 包、rootfs overlay、docs）。`fab_app` 与 `discovery_app` 仅以预编译二进制提供（`prebuilts/apps/`）。

## 本仓库

下面这些符合当前仓库，换项目时不要照搬。

- 固件构建、打包和 OTA 只走 `./build.sh`。模式、参数和产物见 `firmware-build` skill。
- kernel、u-boot、Buildroot 主体、工具链和 Rockchip 官方工具在 SmartOne-SDK 底包里，不在 git 中。`./build.sh` 按开头的 `PARKIA_SDK_*` 下载并校验；要重取用 `./build.sh fetch-sdk`。
- Buildroot 对 `app/*` 用 stamp 记录进度，普通 `make` 感知不到源码改动。`./build.sh` 默认先 `<pkg>-dirclean` 再 `<pkg>-rebuild`；绕过它手动编译时，这两步都要自己做。细节见 `firmware-build` skill。
- 新增 `app/net_app` 的 `.c` / `.cpp` 必须写入 `app/net_app/CMakeLists.txt` 的 `NET_APP_SOURCES`，否则静默不编译。
- `prebuilts/apps/` 里的二进制绑定当前工具链与 glibc。不要改工具链或 C 库相关 defconfig。
- 多 app 共享的库只放 `app/shared/libs/`（json/log/mongoose/file/platform/time/network/upgrade），只服务一个 app 的放 `app/<app>/libs/`（如 net_app 的 emk/irtek/minih264/provisioning）。引用走 `APP_SHARED_ROOT` 与 `APP_DEFAULT_LOG_PATH`。私有 `.so` 随 app 安装，OTA 后在 `/userdata/parkia/app/lib/`，不进系统 `/usr/lib`。
- mongoose、irtek 是引进的库，不改其源码。EMK 完整源码在 `app/net_app/libs/emk/`。固件用独立的 Buildroot 包 `emk` 编基础版静态库 `libemk.a` 和 `libmbedtls.a`，net_app 只链接这两个库，不编 OSD 升级版。
- 本仓库自动调用的技能只留一份，放在 `.agents/skills/<name>/SKILL.md`，不复制到 `.cline/`、`.cursor/`、`.claude/` 或 `.github/`。`tools/developer-kit/skills/` 随 Developer Kit 分发，不参与本仓库自动发现。
- `net_app` 里只有 `http_api_*.c` 和 `config/config_manager.c` 可调用 `config_get_*` / `config_set_*`。其它模块只读 `g_config`。
- `net_app` 与 `main_app` 各有 `app/<name>/docs/ARCHITECTURE.md`，写明启动顺序，以及每个模块的职责和数据从哪来。新功能沿用其中的模块与命名。要新增模块、跨模块调用或调整启动顺序，先向用户说明，同意后再改文档和代码。配网协议只在 `main_app`，`net_app` 不读。
- 网页在 `app/www/`，约定见 `app/www/README.md`。改页面时在已有的 `src/**/*.test.ts` 里补上对应测试，不另起测试目录。
- 用户程序用 `tools/developer-kit/`，说明在 `docs/user-app.md`，示例在 `samples/user_app/`。
- 与本产品业务无关、换个项目仍可使用的代码放进库；报警条件、配网策略、何时录像留在业务模块。
- 跨模块、跨线程，或含重试与分支的流程，用 mermaid `sequenceDiagram` 写入该 app 的架构文档或对应模块文档。在现有流程里加分支时，先读该流程的时序图。用户这次已经点名要改的流程，直接改代码并改时序图。用户没点名、但改动会和时序图不一致时，先说明差异，同意后再改。

## app/

| 目录 | 职责 |
| --- | --- |
| `main_app` | 入口守护：BLE 配网，拉起业务进程 |
| `net_app` | 设备后端 |
| `www` | 设备网页 |
| `shared` | 多个 app 共用的库 |
