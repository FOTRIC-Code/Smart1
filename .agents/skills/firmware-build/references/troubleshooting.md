# 构建排错对照表

## build.sh 自身报错

| 报错 | 原因 | 处理 |
| --- | --- | --- |
| `no existing build tree; run ./build.sh --rebuild first` | 增量模式找不到 `buildroot/output` | 先 `./build.sh --rebuild` |
| `buildroot output not found (run ./build.sh --rebuild first)` | `parkia_rebuild_app_packages` 拿不到构建输出目录 | 同上 |
| `output/firmware incomplete (run ./build.sh --rebuild first)` | 缺 `output/firmware/parameter.txt` | 同上；若刚 clean 过属正常 |
| `missing <www>/index.html` / `www build failed` | 前端没产出 | 单独跑 `make -C app/www build` 看 pnpm 报错 |
| `pnpm/npm not found` | 环境变量 PATH 里没有 node | `export PATH=/opt/nodejs/current/bin:$PATH` 或 `. ~/.nvm/nvm.sh` |
| `missing net_app` / `missing <target>/usr/bin/<app> (build first)` | app 包没编出来 | 看 `buildroot/output/*/build/<pkg>-*/build.log` |
| `missing net_app private lib: <so>` | 私有 `.so` 未安装到 `target/usr/lib/net_app` | 检查 `buildroot/package/net_app/net_app.mk` 的安装规则 |
| `private key not found` / `openssl not found` | 签名依赖缺失 | 确认 `-k` 路径；`sudo apt install openssl` |
| `pigz not found (sudo apt install pigz)` | `pack-opt` 需要 pigz | `sudo apt install pigz` |
| `unknown argument: xxx (see --help)` | 参数拼错，或想传 SDK 目标 | `./build.sh help` 看 SDK 目标；SDK 目标必须作为**首个**参数 |
| `use only one of --rebuild / clean / publish / pack-opt / fetch-sdk` | 同时给了两个模式 | 一次只给一个 |

## SmartOne-SDK 底包

| 现象 | 说明 |
| --- | --- |
| `SmartOne-SDK: need vX.Y.Z (installed: none)` | 首次构建自动下载并解压到底仓根 |
| `sha256 mismatch for <name>` | 缓存文件损坏；重跑会自动重下（支持 `.part` 续传） |
| `SDK extraction failed` | 分卷不完整；删 `.smartone_sdk/cache/` 重试 |
| `SDK package does not contain vX.Y.Z` | 包与 `build.sh` 里 `# >>> smartone-sdk` 块版本不一致 |
| `PARKIA_SDK_URL is empty` | build.sh 中未配置下载地址；改用 `SMARTONE_SDK_URL` 覆盖 |
| `Removing files of the old SDK ...` 后编译报缺文件 | 按旧 `MANIFEST` 删除了非 git 跟踪文件；重新 `git status` 检查，必要时重新导出 SDK |

## Buildroot / SDK 侧

| 现象 | 排查 |
| --- | --- |
| app 改动不生效 | `buildroot/output/*/build/<pkg>-*/` 是否有新时间戳；未生效说明只跑了 `make` 而非 `-dirclean -rebuild` |
| 源文件删了还报旧符号（重复定义/结构体错位） | `rsync -au` 残留，`make <pkg>-dirclean` 后重编 |
| `CMakeLists.txt` 里报 `net_app must be built via Buildroot cross toolchain` | 在宿主直接 `cmake` 了；必须经 `./build.sh` 用 buildroot 工具链 |
| 进入交互式菜单并卡住，或持续集成超时 | 缺 `device/rockchip/.chip`；`ln -rsf device/rockchip/.chips/rk3506 device/rockchip/.chip` |
| kernel / u-boot 改了没变 | 两者是原地编译，`clean` 只清 `dist/ output/ buildroot/output/`；用 `make -C kernel distclean` 或 `./build.sh cleanall` |
| rootfs 里残留旧文件 | `target-finalize` 每次会重跑，但 `build/<pkg>` 目录残留；确认 `dirclean` |

## 产物检查

```sh
ls -lh dist/
# 确认整包能被识别
file dist/parkia_cube_fw_V*.img
# 小包里有哪些文件
tar -tf dist/parkia_cube_tiny_fw_V*.bin
```

发布前核对：

- `dist/` 同时存在 `.img` 与 `.bin`
- `publish` 模式额外有 `sha256_V<ver>.txt`
- 加了 `-k` 时，小包内含 `sign`，且 `build.sh` 日志打印了 `Signed: ... (N bytes)`
