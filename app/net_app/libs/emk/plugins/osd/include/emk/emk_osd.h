/*
 * emk_osd - Optional Hardware Decode + 2D OSD Overlay + Hardware Re-encode Plugin
 *
 * 独立于 libemk 核心转发库的可选插件库 (libemk_osd)。
 * 默认构建不编译、不链接、不安装本模块；仅在 CMake 显式开启 -DEMK_WITH_OSD=ON 时生成。
 *
 * 设计准则：
 *   1. 纯硬件编解码与 2D 合成，绝不在生产路径使用 CPU 软解/软编兜底。
 *   2. 运行时通过 dlopen 按序加载系统目录中的硬件运行库（如 librockchip_mpp.so* 与 librga.so*），
 *      不将厂商私有 .so 静态或动态链接进 DT_NEEDED，也不随安装包分发。
 *   3. 库内不内置非 ASCII 多国语言字库；多语言支持由外界直接传入标准 TrueType (.ttf/.ttc)
 *      字体文件，无需离线转换或依赖外部 FreeType 库。
 *   4. 所有公开配置与状态结构体首字段均为 struct_size，保证跨版本 ABI 前向兼容。
 */
#ifndef EMK_OSD_H
#define EMK_OSD_H

#include <stddef.h>
#include <stdint.h>

#include "emk/emk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EMK_OSD_VERSION "1.0.0"

#if defined(_WIN32) && defined(EMK_OSD_SHARED)
#  if defined(EMK_OSD_BUILDING)
#    define EMK_OSD_API __declspec(dllexport)
#  else
#    define EMK_OSD_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && __GNUC__ >= 4
#  define EMK_OSD_API __attribute__((visibility("default")))
#else
#  define EMK_OSD_API
#endif

/* emk_osd_take 返回值：0 = 成功取出一帧，1 = 当前无就绪帧，负值 = EMK_ERR_* 错误码 */
#define EMK_OSD_EMPTY 1

/* 单张 ARGB8888 OSD 位图内存上限（2 MB）与最大支持视频边长（4096） */
#define EMK_OSD_MAX_PLANE_BYTES (2u * 1024u * 1024u)
#define EMK_OSD_MAX_DIM         4096
#define EMK_OSD_MAX_SESSIONS    2

typedef enum emk_osd_backend {
    EMK_OSD_BACKEND_AUTO   = 0,  /* 自动选择当前设备硬件后端；无硬件直接返回错误，不回退软编 */
    EMK_OSD_BACKEND_RK_MPP = 1,  /* 瑞芯微 RKVDEC + RGA + RKVENC (dlopen librockchip_mpp & librga) */
    EMK_OSD_BACKEND_MOCK   = 99  /* 仅单元测试显式指定：无硬件队列/并发/故障注入测试桩 */
} emk_osd_backend;

typedef struct emk_osd_session emk_osd_session;
typedef struct emk_osd_font emk_osd_font;

/* 硬件能力探测结果（供业务启动时程序化自检） */
typedef struct emk_osd_caps {
    uint32_t struct_size;        /* 调用前可置 sizeof(emk_osd_caps)，0 表示按当前版本大小处理 */
    int available;               /* 1 表示硬解 + 硬编 + 2D 叠加全部就绪可用，0 表示不可用 */
    emk_osd_backend backend;     /* 匹配到的硬件后端类型 */
    int max_width;               /* 支持叠加的最大画面宽度（4096） */
    int max_height;              /* 支持叠加的最大画面高度（4096） */
    int max_sessions;            /* 最大同时打开的硬件会话路数（RK3588 双编码核为 2） */
    int has_h264;                /* 1 表示支持 H.264 硬解与硬编 */
    int has_h265;                /* 1 表示支持 H.265 硬解与硬编 */
    char mpp_lib[128];           /* 实际加载成功的编解码库名/路径 */
    char rga_lib[128];           /* 实际加载成功的 2D 叠加库名/路径 */
    char detail[160];            /* 人类可读的就绪摘要或缺失项诊断原因 */
} emk_osd_caps;

/* 会话创建配置（请先调用 emk_osd_config_init 初始化） */
typedef struct emk_osd_config {
    uint32_t struct_size;        /* ABI 版本标记，emk_osd_config_init 自动填入 */
    emk_osd_backend backend;     /* 默认 EMK_OSD_BACKEND_AUTO */
    uint32_t bitrate_bps;        /* 目标编码码率（bps），默认 2000000 (2 Mbps) */
    int fps;                     /* 参考帧率，默认 25，用于 CBR 与 GOP 帧间隔计算 */
    int gop_sec;                 /* 关键帧间隔秒数，默认 2 秒，无 B 帧 */
    int in_queue_frames;         /* 待解码队列帧上限，默认 3（范围 1..8） */
    int out_queue_frames;        /* 待取走队列帧上限，默认 3（范围 1..8） */
    int dec_buf_limit;           /* 硬件解码帧缓冲参考上限，默认 8 */
    size_t max_packet_bytes;     /* 单帧压缩码流上限，默认 512 KB */
    emk_log_fn log_fn;           /* 可选日志回调 */
    void *log_user;
} emk_osd_config;

/*
 * 单层 OSD 位图描述（请先调用 emk_osd_plane_init 初始化）：
 * - 像素格式为小端 32 位 0xAARRGGBB（内存字节序 B, G, R, A，对应 RK_FORMAT_BGRA_8888）。
 * - x, y, width, height 按 2 像素对齐（奇数坐标自动向偶像素对齐；width/height 须为正偶数）。
 * - enable = 0 时关闭叠加，视频帧仍经硬件直通编码。
 */
typedef struct emk_osd_plane {
    uint32_t struct_size;
    int enable;                  /* 1 显示叠加，0 隐藏 */
    int x;                       /* 左上角 X 坐标（>= 0，按 2 对齐） */
    int y;                       /* 左上角 Y 坐标（>= 0，按 2 对齐） */
    int width;                   /* 位图宽度（正偶数，<= 4096） */
    int height;                  /* 位图高度（正偶数，<= 4096） */
    int stride_bytes;            /* 行字节步长，0 表示紧凑 width * 4 */
    const uint8_t *argb8888;     /* 位图像素首地址，set_plane 返回后即可释放调用方缓冲 */
} emk_osd_plane;

/* 会话运行状态与统计（供监控、网页与自动化测试读取） */
typedef struct emk_osd_stats {
    uint32_t struct_size;
    int healthy;                 /* 1 正常，0 会话已进入不可恢复硬件错误态 */
    int last_err;                /* 最近一次内部错误码（0 为正常） */
    emk_codec codec;             /* 当前活动编码格式 */
    int width;                   /* 当前解码出的视频宽 */
    int height;                  /* 当前解码出的视频高 */
    uint64_t in_frames;          /* 成功入队的输入帧总数 */
    uint64_t out_frames;         /* 成功编码产出的帧总数 */
    uint64_t dropped_in;         /* 输入队列满丢弃的非关键帧数 */
    uint64_t dropped_out;        /* 输出队列满丢弃的帧数 */
    uint64_t idr_requests;       /* 触发强制关键帧的总次数 */
    uint32_t reconfigs;          /* 分辨率或编码格式变更触发硬件管线重建的次数 */
} emk_osd_stats;

EMK_OSD_API const char *emk_osd_version(void);

/* 探测当前机器是否具备硬解 + 2D 叠加 + 硬编能力。成功就绪返回 EMK_OK，缺失返回负值错误码。 */
EMK_OSD_API int emk_osd_probe(emk_osd_caps *caps);

EMK_OSD_API void emk_osd_config_init(emk_osd_config *cfg);
EMK_OSD_API void emk_osd_plane_init(emk_osd_plane *plane);

/* 打开与关闭硬件 OSD 会话（最多同时打开 EMK_OSD_MAX_SESSIONS = 2 路） */
EMK_OSD_API emk_osd_session *emk_osd_open(const emk_osd_config *cfg);
EMK_OSD_API void             emk_osd_close(emk_osd_session *s);

/*
 * poll 线程送入一帧 H.264 / H.265 Annex-B 访问单元。
 * 队列满时自动丢弃非关键帧并标记需要 IDR，不阻塞调用线程。
 */
EMK_OSD_API int emk_osd_push(emk_osd_session *s, const emk_frame *in);

/*
 * poll 线程非阻塞取出一帧已叠加并硬编完成的 Annex-B 访问单元。
 * - 返回 EMK_OK (0)：成功取出一帧，out->data 指向调用方传入的 buf，PTS 继承对应输入帧。
 * - 返回 EMK_OSD_EMPTY (1)：当前暂无完成帧。
 * - 返回 EMK_ERR_NOMEM：buf 容量 cap 小于该帧长度（帧保留在队首，可换更大缓冲重试）。
 * - 返回其它负值：会话处于错误态，调用方应关闭会话。
 */
EMK_OSD_API int emk_osd_take(emk_osd_session *s, emk_frame *out,
                             uint8_t *buf, size_t cap);

/* 请求编码器在下一帧立即输出带完整 VPS/SPS/PPS 的关键帧（对接 WebRTC PLI/FIR 等） */
EMK_OSD_API void emk_osd_request_idr(emk_osd_session *s);

/* 提交自定义 ARGB8888 位图图层（内部双缓冲交换，内容未变时不在 CPU 重绘） */
EMK_OSD_API int emk_osd_set_plane(emk_osd_session *s, const emk_osd_plane *plane);

/*
 * 在 (x, y) 渲染单行 UTF-8 文本标签到 OSD 图层：
 * - 默认未绑定外部 .ttf 字体时，仅内置最小 ASCII 字符（数字/时间/英文符号），不内置任何多国语言字库。
 * - 通过 emk_osd_set_font 绑定外部传入的标准 .ttf/.ttc 字体后，无需任何离线转换，即可直接抗锯齿渲染
 *   中文、日文、韩文、俄文、阿拉伯/西欧等该 .ttf 文件所包含的任意 UTF-8 文字。
 * - text 为 NULL 或空字符串时隐藏 OSD 图层。
 */
EMK_OSD_API int emk_osd_set_label(emk_osd_session *s, int x, int y, const char *text);

/* 可选设置文本前景/背景 ARGB8888 颜色与整数放大倍率（scale: 1..4） */
EMK_OSD_API int emk_osd_set_label_style(emk_osd_session *s, uint32_t fg_argb,
                                        uint32_t bg_argb, int scale);

/*
 * 外部标准 TrueType (.ttf / .ttc) 字体直读接口（无需 FreeType，无需二次转换）：
 * - pixel_height：目标字高像素（范围 10..120，如 1080p 画面推荐 28~36）。
 * - 支持从文件路径加载 (emk_osd_font_load_file) 或从内存/Flash 缓冲区直接加载 (emk_osd_font_load_mem)。
 * - 内部带线程安全引用计数与 LRU 字形缓存，同一 emk_osd_font 可绑定给多路会话共享；
 *   绑定后调用 emk_osd_font_free 安全无虞，底层资源在所有引用释放后自动回收。
 * - font 传 NULL 解绑外部字体，恢复仅内置最小 ASCII 模式。
 */
EMK_OSD_API emk_osd_font *emk_osd_font_load_file(const char *ttf_path, int pixel_height);
EMK_OSD_API emk_osd_font *emk_osd_font_load_mem(const void *ttf_data, size_t ttf_size,
                                                int pixel_height);
EMK_OSD_API void          emk_osd_font_free(emk_osd_font *font);
EMK_OSD_API int           emk_osd_font_has_glyph(const emk_osd_font *font, uint32_t codepoint);
EMK_OSD_API int           emk_osd_set_font(emk_osd_session *s, emk_osd_font *font);

/* 读取会话运行状态与统计 */
EMK_OSD_API int emk_osd_get_stats(const emk_osd_session *s, emk_osd_stats *stats);

#ifdef __cplusplus
}
#endif

#endif /* EMK_OSD_H */
