/*
 * emk - Embedded Media Kit
 *
 * 面向嵌入式的流媒体转发库。只做核心协议与预录：
 *   输入  RTSP 拉流，或调用方送入的 H.264 / H.265 Annex-B 访问单元
 *   输出  RTSP 播放、WebRTC 播放（ICE-lite）、GB28181 设备端上行
 *   录制  环形预录缓冲（默认最长 60 秒可调）与 MP4 / Annex-B 视频录制
 *
 * 线程模型：所有 API 都在调用 emk_server_poll 的那一个线程上使用。
 * 编码器若在别的线程，先在应用侧排队，再在 poll 线程里 emk_stream_push。
 *
 * 平台：Windows、Linux，以及带套接字的 RTOS（lwIP 这一类）。
 * 单片机在 emk_server_create 之前用 emk_sys_set 接上系统时钟、随机数和堆。
 *
 * MIT License. 这不是 ZLMediaKit 的裁剪版，协议实现是独立写的。
 */
#ifndef EMK_H
#define EMK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EMK_VERSION "1.0.0.8"

#define EMK_LOG_ERROR 0
#define EMK_LOG_WARN  1
#define EMK_LOG_INFO  2
#define EMK_LOG_DEBUG 3

enum {
    EMK_OK = 0,
    EMK_ERR = -1,
    EMK_ERR_NOMEM = -2,
    EMK_ERR_PARAM = -3,
    EMK_ERR_FULL = -4,
    EMK_ERR_STATE = -5,
    EMK_ERR_IO = -6,
    EMK_ERR_PROTO = -7,
    EMK_ERR_DISABLED = -8,
    EMK_ERR_TIMEOUT = -9,
    EMK_ERR_AUTH = -10
};

typedef enum emk_codec {
    EMK_CODEC_NONE = 0,
    EMK_CODEC_H264 = 1,
    EMK_CODEC_H265 = 2
} emk_codec;

typedef enum emk_proto {
    EMK_PROTO_NONE = 0,
    EMK_PROTO_RTSP = 1,
    EMK_PROTO_WEBRTC = 2,
    EMK_PROTO_GB28181 = 3
} emk_proto;

typedef enum emk_record_format {
    EMK_RECORD_MP4 = 0,    /* 标准 MP4 (.mp4)，样本在 moov 里，关文件时写入时长 */
    EMK_RECORD_ANNEXB = 1  /* 原始 H.264 / H.265 Annex-B 裸码流 (.h264 / .h265) */
} emk_record_format;

typedef struct emk_server emk_server;
typedef struct emk_stream emk_stream;
typedef struct emk_tap emk_tap;
typedef struct emk_au_parser emk_au_parser;

/* data 在回调返回后即失效，需要的话当场拷走。视频是一帧 Annex-B。 */
typedef struct emk_frame {
    emk_codec codec;
    int keyframe;
    int64_t pts_ms;
    const uint8_t *data;
    size_t size;
} emk_frame;

typedef void (*emk_log_fn)(int level, const char *msg, void *user);
typedef void (*emk_frame_fn)(const emk_frame *frame, void *user);
typedef void (*emk_au_cb)(const uint8_t *au, size_t len, int keyframe, void *user);

/*
 * 视频流请求回调（点播请求 / 按需拉流或唤醒编码器）：
 * 当 RTSP (DESCRIBE/SETUP)、WebRTC (emk_webrtc_answer) 或 GB28181 (INVITE) 请求播放某路流时触发。
 * 回调在 poll 线程内同步执行，可在回调中调用 emk_stream_create / emk_pull_rtsp / emk_stream_push。
 * 返回 EMK_OK (0) 允许播放；返回负值错误码（如 EMK_ERR_AUTH）拒绝本次播放请求。
 */
typedef int (*emk_stream_request_fn)(emk_server *srv, const char *stream_name,
                                     emk_proto proto, void *user);

/*
 * 流未观看回调（无人观看通知）：
 * 当流持续在 no_viewer_delay_ms 时间内没有任何活跃观看端（RTSP/WebRTC/GB28181）时触发。
 * 回调在 poll 线程内执行，可安全调用 emk_pull_stop / emk_stream_close 或通知编码器休眠。
 */
typedef void (*emk_stream_no_viewer_fn)(emk_server *srv, emk_stream *stream,
                                        const char *stream_name, void *user);

/* 录制写出与完成回调（无文件系统单片机可直接用 write 回调写 Flash / SD 卡）。 */
typedef int (*emk_record_write_fn)(const void *data, size_t len, void *user);
typedef void (*emk_record_done_fn)(emk_stream *stream, int status,
                                   uint32_t frames, uint64_t bytes, void *user);

/*
 * 替换时钟、随机数和堆。在 emk_server_create 之前调用。
 * 某一项为 NULL 就用当前系统的默认实现。传 NULL 表示全部恢复默认。
 * 单片机没有 GetTickCount / clock_gettime 时必须提供 now_ms。
 * mem_alloc 和 mem_free 要成对。库会先拦住空指针，mem_free 不用处理 NULL。
 */
typedef struct emk_sys {
    int64_t (*now_ms)(void);
    int (*random)(void *buf, size_t len);
    void *(*mem_alloc)(size_t size);
    void (*mem_free)(void *ptr);
} emk_sys;

void emk_sys_set(const emk_sys *sys);

/*
 * 先调用 emk_config_init，再改需要的字段。
 * rtsp_port = 0 关闭 RTSP 服务。
 * http_port 库不使用。WebRTC 的 SDP 交换由应用自己做，示例程序才带页面。
 * gop_bytes = 0 关闭 GOP 缓存（后加入的观看端要等到下一个关键帧）。
 */
typedef struct emk_config {
    const char *bind_ip;        /* NULL 表示 0.0.0.0 */
    const char *public_ip;      /* 写进 SDP / ICE 的地址。NULL 则自动猜本机 IPv4 */
    uint16_t rtsp_port;
    uint16_t http_port;         /* 保留字段，库不监听。示例程序用自己的页面端口。 */
    uint16_t rtp_port_min;      /* WebRTC 共享 UDP 端口范围起点 */
    uint16_t rtp_port_max;      /* 范围终点；等于起点时严格固定为单端口 */
    int max_streams;
    int max_rtsp_clients;
    int max_webrtc_peers;
    int max_pulls;
    size_t frame_bytes;         /* 单帧上限，也是拉流组帧缓冲 */
    size_t gop_bytes;
    size_t outbuf_bytes;        /* 每个 RTSP TCP 连接的发送缓冲，满了丢整帧。0 表示按所播流的画面尺寸自动计算 */
    int log_level;
    int no_viewer_delay_ms;     /* 流无人观看触发回调的等待时间，默认 15000ms，0 为断开即触发 */
    int prerecord_ms;           /* 默认最长提前预录时长，默认 60000ms（1 分钟），0 关闭预录 */
    size_t prerecord_max_bytes; /* 每路预录缓冲内存上限，0 表示按平台默认上限 */
    int record_duration_ms;     /* 默认触发后续录时长，默认 60000ms（1 分钟），可调 */
} emk_config;

typedef struct emk_gb28181_config {
    const char *server_ip;
    uint16_t server_port;       /* 通常 5060 */
    const char *server_id;      /* 20 位 SIP 服务器编码 */
    const char *server_domain;  /* NULL 则取 server_id 前 10 位 */
    const char *device_id;
    const char *channel_id;     /* NULL 则与 device_id 相同 */
    const char *password;
    const char *local_ip;       /* NULL 则用服务器 public_ip */
    uint16_t local_sip_port;    /* 0 则用 5060 */
    int expires_sec;
    int keepalive_sec;
    const char *device_name;
} emk_gb28181_config;

typedef struct emk_record_info {
    int recording;              /* 1 表示正在录制中 */
    int prerecord_max_ms;       /* 当前流配置的最大预录窗口（毫秒） */
    int buffered_ms;            /* 预录缓冲内当前已缓存的视频时长（毫秒） */
    int buffered_frames;        /* 预录缓冲内当前已缓存的帧数 */
    size_t buffered_bytes;      /* 预录缓冲当前占用的字节数 */
    uint32_t written_frames;    /* 当前/最近一次录制已写入的帧数 */
    uint64_t written_bytes;     /* 当前/最近一次录制已写入的字节数 */
    int elapsed_ms;             /* 当前/最近一次录制覆盖的视频总时长（含预录回溯部分，毫秒） */
    int active_tasks;           /* 当前同时活动的录制任务数（追加字段，保留旧字段布局） */
} emk_record_info;

void emk_config_init(emk_config *cfg);
void emk_gb28181_config_init(emk_gb28181_config *cfg);

const char *emk_version(void);
const char *emk_strerror(int err);
const char *emk_proto_name(emk_proto proto);
int emk_has_rtsp(void);
int emk_has_gb28181(void);
/* 1 表示 WebRTC 含 DTLS，浏览器能播。只编译了 SDP/SRTP 时返回 0。 */
int emk_has_webrtc(void);
int emk_has_record(void);

emk_server *emk_server_create(const emk_config *cfg);
void emk_server_destroy(emk_server *srv);
void emk_server_set_log(emk_server *srv, emk_log_fn fn, void *user);
const char *emk_server_ip(const emk_server *srv);

/* 注册视频流请求回调与流未观看回调；运行期可随时调整无人观看等待时长。 */
void emk_server_set_stream_callbacks(emk_server *srv,
                                     emk_stream_request_fn on_request,
                                     emk_stream_no_viewer_fn on_no_viewer,
                                     void *user);
void emk_server_set_no_viewer_delay(emk_server *srv, int delay_ms);

/* 调整服务器默认预录最大窗口与默认续录时长（新建流及传 -1 默认参数时生效）。 */
void emk_server_set_record_defaults(emk_server *srv, int prerecord_ms, int record_duration_ms);

/* timeout_ms < 0 一直等，0 只处理已经就绪的套接字。 */
int emk_server_poll(emk_server *srv, int timeout_ms);

emk_stream *emk_stream_create(emk_server *srv, const char *name);
emk_stream *emk_stream_find(emk_server *srv, const char *name);
void emk_stream_close(emk_stream *stream);
/* 返回当前流活跃的网络观看端数量（RTSP PLAYING + WebRTC 已连接 + GB28181 点播中，不含内部 tap）。 */
int emk_stream_viewers(const emk_stream *stream);

/* 送入一帧 Annex-B。库会自己扫描 SPS/PPS/VPS 和是否为关键帧。 */
int emk_stream_push(emk_stream *stream, const emk_frame *frame);

/* WebRTC PLI/FIR 会置位。返回 1 并清除，方便编码器立刻出 IDR。 */
int emk_stream_take_idr_request(emk_stream *stream);

/* 旁路观看，拿到的是已经转发的同一帧（不计入外部观看端人数）。 */
emk_tap *emk_stream_tap(emk_stream *stream, emk_frame_fn fn, void *user);
void emk_tap_close(emk_tap *tap);

/*
 * 提前视频录制（预录 + 实时录制）：
 * - emk_stream_set_prerecord：单独调整某路流的最大预录时长（毫秒，0 关闭）与内存上限（0 保持不变）。
 * - pre_ms：< 0 使用该流当前最大预录时长（默认 60000ms = 1 分钟）；0 不回溯历史；> 0 指定回溯毫秒数。
 * - duration_ms：< 0 使用服务器默认录制时长 record_duration_ms；0 仅导出预录历史并立即完成；
 *                > 0 在导出预录历史后继续录制指定毫秒数的实时帧，到时自动完成（也可中途 emk_record_stop）。
 */
int emk_stream_set_prerecord(emk_stream *stream, int max_prerecord_ms, size_t max_bytes);
int emk_record_start(emk_stream *stream, emk_record_format fmt,
                     int pre_ms, int duration_ms,
                     emk_record_write_fn write_fn, emk_record_done_fn done_fn, void *user);
int emk_record_start_file(emk_stream *stream, const char *file_path, emk_record_format fmt,
                          int pre_ms, int duration_ms,
                          emk_record_done_fn done_fn, void *user);
int emk_record_stop(emk_stream *stream);
int emk_record_status(const emk_stream *stream, emk_record_info *info);
/*
 * 将 JPEG 封面写入 EMK 生成的 MP4。
 * 使用同目录临时文件安全改写，成功后原子替换；失败时保留原文件不变。
 * 封面写入 moov/udta/meta/ilst/covr。moov 在文件末尾，前面的 mdat 原样保留。
 */
int emk_record_set_mp4_cover(const char *file_path, const void *jpeg_data, size_t jpeg_size);

/* 从远端 RTSP 拉一路，发布到本地 stream_name。优先 TCP 交织，被拒再试 UDP。 */
int emk_pull_rtsp(emk_server *srv, const char *url, const char *stream_name);
/* 停掉这一路拉流。没有在拉也返回成功。流本身还在。 */
int emk_pull_stop(emk_server *srv, const char *stream_name);
/* 0 空闲，1 连接中，2 协商中，3 正在收流，-1 没有这个拉流。 */
int emk_pull_state(emk_server *srv, const char *stream_name);

/* 作为 GB28181 设备注册，被平台 INVITE 后把 stream 以 PS/RTP 推上去。 */
int emk_gb28181_start(emk_server *srv, emk_stream *stream, const emk_gb28181_config *cfg);
void emk_gb28181_stop(emk_server *srv);
int emk_gb28181_registered(const emk_server *srv);

/*
 * 浏览器 SDP offer 换成 answer，并在服务器上留下一个 ICE-lite 对端。
 * 需要编译期启用 WebRTC，且链接带 DTLS-SRTP 的 mbedtls。
 */
int emk_webrtc_answer(emk_server *srv, const char *stream_name,
                      const char *offer_sdp, char *answer, size_t answer_len);
/*
 * 与 emk_webrtc_answer 相同，但 candidate_ip 仅覆盖本次 Answer 的 host
 * candidate，适用于设备同时存在 USB、SoftAP、STA 多条访问路径。
 * 传 NULL 或空字符串时仍使用 cfg.public_ip。
 */
int emk_webrtc_answer_for_ip(emk_server *srv, const char *stream_name,
                             const char *offer_sdp, const char *candidate_ip,
                             char *answer, size_t answer_len);

/* 把连续 Annex-B 字节流切成访问单元。给文件输入和裸码流用。 */
emk_au_parser *emk_au_parser_create(emk_codec codec, size_t cap);
void emk_au_parser_destroy(emk_au_parser *parser);
int emk_au_parser_feed(emk_au_parser *parser, const uint8_t *data, size_t len,
                       emk_au_cb cb, void *user);
int emk_au_parser_flush(emk_au_parser *parser, emk_au_cb cb, void *user);

#ifdef __cplusplus
}
#endif

#endif
