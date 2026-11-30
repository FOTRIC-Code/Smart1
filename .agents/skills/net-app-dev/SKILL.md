---
name: net-app-dev
description: 在 Parkia.Cube 的 app/net_app 里新增或修改模块、源文件、配置字段或运行时状态，并遵守模块边界。在被要求改 net_app 代码、新建模块目录、登记 .c 或 .cpp、增加落盘配置，或决定运行时数据放哪里时使用。
compatibility: 适用于 Parkia.Cube 的 app/net_app（C 与 C++，CMake 加 Buildroot 本地包）。
---

# net_app 开发

先读 `app/net_app/docs/ARCHITECTURE.md` 的模块表，改动落在已有目录里。模块之间不互相调用，数据只经 `net_common`。

## 任务清单

```text
任务进度：
- [ ] 1. 对照架构文档，确认落在哪个模块
- [ ] 2. 新的 .c / .cpp 写入 NET_APP_SOURCES
- [ ] 3. 跨模块的数据只读写 net_common
- [ ] 4. 对外函数按生命周期命名
- [ ] 5. 用户要求编译或上板时再跑 ./build.sh
```

## 命名与配置

- 拉起工作线程的用 `xxx_start` / `xxx_stop`，`stop` 里停线程并等待结束。只做一次性初始化的用 `xxx_init` / `xxx_uninit`。前缀是模块名，例如 `http_api_start`。按请求临时起的短线程不算 `xxx_start`。
- `*_cfg` 自己定义结构体，不把运行时类型 typedef 成配置类型。和 `g_config` 同步时按字段拷贝。路径用 `NET_CFG_*_PATH`。业务模块读 `g_config`，不调用 `http_api`。
- 仅 `http_api_*.c` 与 `config/config_manager.c` 可调用 `config_get_*` / `config_set_*`。其它模块只读 `g_config`。
- 业务代码不直接调 `sqlite_db_*`，经 `net_common` 的 `db_context_*`。表结构变了就改 `app/net_app/docs/SQLLite.md`。

## 条件编译

热像桥接由 `NET_APP_ENABLE_THERMAL_UVC` 决定：打开时编 `thermal/thermal_uvc_bridge.cpp` 和 `libs/irtek/*.cpp`，关闭时编 `thermal/thermal_uvc_stub.c`。这些文件写在对应的 `list(APPEND NET_APP_SOURCES ...)` 里。共享库用 `${APP_SHARED_LIBS_ROOT}/...`，不写相对路径 `../shared`。

新增 HTTP 接口见 `http-api-endpoint` 技能。构建见 `firmware-build` 技能。

## 时间

冷却、重试间隔、检测周期和 `pthread_cond_timedwait` 用单调时钟。日历时间才用墙上时钟。规则见 `system-clocks` 技能。
