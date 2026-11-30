# `libemk_osd` 外部 `.ttf` 多语言字体示例 (`examples/`)

`libemk_osd` 库本体**不内置**中文、日文、韩文、俄文等非 ASCII 语言资源，也不依赖系统安装 `libfreetype.so`。

需要显示其它语言时，**无需对字体做任何二次转换处理**，由外部直接提供标准的 TrueType (`.ttf` / `.ttc`) 字体文件即可。

## 目录文件说明

- `sample_multilang.ttf`：一个轻量的标准 TrueType 示例字体文件（Apache-2.0 许可，约 `9 KB`，包含简体中文、日文、韩文、俄文、西班牙文、德文常用监控字形与数字）。在实际产品中，可直接替换为业务方任意现成的 `.ttf` / `.ttc` 字体文件（如 `NotoSansCJK-Regular.ttc`、`DroidSansFallbackFull.ttf`、`DejaVuSans.ttf` 等）。

## 在 `osd_demo` 中直接使用 `.ttf` 文件

```sh
# 1. 使用本目录附带的轻量多语言示例 .ttf
./build-osd/osd_demo \
  --ttf plugins/osd/examples/sample_multilang.ttf \
  --font-size 28 \
  --label "通道01 前门热像监控 正常"

# 2. 或直接指向系统中的任意完整原版 .ttf（零转换直读）
./build-osd/osd_demo \
  --ttf /usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf \
  --font-size 32 \
  --label "通道01 高温告警 38.5℃"
```

启动后浏览器打开 `http://<设备IP>:8080/`，点击页面上的「中文 / 日本語 / 한국어 / Русский / Español」按钮即可实时切换 1080p 视频画面上的多国语言抗锯齿硬件 OSD。详细的 C API 调用说明请参见 [../../../docs/osd.md](../../../docs/osd.md)。
