#include "emk/emk.h"
#include "test_http.h"
#include "test_sim.h"
#include "test_suite.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static volatile LONG g_run = 1;
static BOOL WINAPI on_ctrl(DWORD kind) {
    (void)kind;
    InterlockedExchange(&g_run, 0);
    return TRUE;
}
#else
#include <signal.h>
static volatile sig_atomic_t g_run = 1;
static void on_sig(int s) {
    (void)s;
    g_run = 0;
}
#endif

static void usage(void) {
    fprintf(stderr,
            "emk_demo %s — emk 测试与网页控制台\n\n"
            "  [接口自测模式]\n"
            "    --self-test           运行全部自动化接口测试并退出\n"
            "    --case ID             只运行单个模块（如 crypto, srtp, media_rtp, rtsp, dtls）\n\n"
            "  [网页状态与视频流模式（默认启动）]\n"
            "    --http-port N         测试网页端口，默认 8080\n"
            "    --rtsp-port N         RTSP 服务端口，默认 8554，0 关闭\n"
            "    --bind IP             监听地址，默认 0.0.0.0\n"
            "    --public-ip IP        写入 SDP / 播放地址的本机 IP\n"
            "    --stream NAME         默认流名，默认 live\n"
            "    --pull URL            启动时拉取 RTSP 流（默认启动模拟视频帧源）\n"
            "    --annexb FILE         启动时读取本地 H.264/H.265 裸码流循环推流\n"
            "    --codec h264|h265     初始编码，默认 h264\n"
            "    --scene 0-3           初始模拟场景（0=热像 1=彩条 2=雷达 3=轮播）\n"
            "    --fps N               初始帧率，默认 10\n"
            "    --prerecord-sec N     最大提前预录时长（秒），默认 60\n"
            "    --record-sec N        默认触发后续录时长（秒），默认 60\n"
            "    --no-viewer-sec N     流无人观看触发回调延迟（秒），默认 15\n"
            "    --no-sim              启动时不自动开启模拟帧源\n"
            "    --gb-server IP:PORT   可选接入 GB28181 平台\n"
            "    --gb-server-id ID\n"
            "    --gb-domain DOM\n"
            "    --gb-device-id ID\n"
            "    --gb-channel-id ID\n"
            "    --gb-password PWD\n"
            "    --gb-local-port N\n"
            "    --log-level 0-3       默认 2\n",
            emk_version());
}

static const char *need_arg(int *i, int argc, char **argv) {
    if (*i + 1 >= argc) return NULL;
    *i += 1;
    return argv[*i];
}

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    int self_test = 0;
    const char *only_case = NULL;
    const char *bind_ip = NULL;
    const char *public_ip = NULL;
    const char *stream_name = "live";
    const char *pull_url = NULL;
    const char *annexb_path = NULL;
    const char *gb_server = NULL;
    const char *gb_server_id = NULL;
    const char *gb_domain = NULL;
    const char *gb_device = NULL;
    const char *gb_channel = NULL;
    const char *gb_password = NULL;
    emk_codec codec = EMK_CODEC_H264;
    int http_port = 8080;
    int rtsp_port = 8554;
    int scene = SIM_SCENE_THERMAL;
    int fps = 10;
    int prerecord_sec = 60;
    int record_sec = 60;
    int no_viewer_sec = 15;
    int auto_sim = 1;
    int gb_local = 0;
    int log_level = EMK_LOG_INFO;
    int osd_on = 0;
    int osd_font_px = 28;
    int osd_kbps = 4000;
    const char *osd_ttf = NULL;
    const char *osd_label = NULL;

    for (int i = 1; i < argc; i++) {
        const char *v = NULL;
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else if (strcmp(argv[i], "--self-test") == 0 || strcmp(argv[i], "--test") == 0) {
            self_test = 1;
        } else if (strcmp(argv[i], "--case") == 0 && (v = need_arg(&i, argc, argv))) {
            self_test = 1;
            only_case = v;
        } else if (strcmp(argv[i], "--no-sim") == 0) {
            auto_sim = 0;
        } else if (strcmp(argv[i], "--http-port") == 0 && (v = need_arg(&i, argc, argv))) {
            http_port = atoi(v);
        } else if (strcmp(argv[i], "--rtsp-port") == 0 && (v = need_arg(&i, argc, argv))) {
            rtsp_port = atoi(v);
        } else if (strcmp(argv[i], "--bind") == 0 && (v = need_arg(&i, argc, argv))) {
            bind_ip = v;
        } else if (strcmp(argv[i], "--public-ip") == 0 && (v = need_arg(&i, argc, argv))) {
            public_ip = v;
        } else if (strcmp(argv[i], "--stream") == 0 && (v = need_arg(&i, argc, argv))) {
            stream_name = v;
        } else if (strcmp(argv[i], "--pull") == 0 && (v = need_arg(&i, argc, argv))) {
            pull_url = v;
        } else if (strcmp(argv[i], "--annexb") == 0 && (v = need_arg(&i, argc, argv))) {
            annexb_path = v;
        } else if (strcmp(argv[i], "--codec") == 0 && (v = need_arg(&i, argc, argv))) {
            codec = (strcmp(v, "h265") == 0 || strcmp(v, "hevc") == 0) ? EMK_CODEC_H265 : EMK_CODEC_H264;
        } else if (strcmp(argv[i], "--scene") == 0 && (v = need_arg(&i, argc, argv))) {
            scene = atoi(v);
        } else if (strcmp(argv[i], "--fps") == 0 && (v = need_arg(&i, argc, argv))) {
            fps = atoi(v);
        } else if (strcmp(argv[i], "--prerecord-sec") == 0 && (v = need_arg(&i, argc, argv))) {
            prerecord_sec = atoi(v);
        } else if (strcmp(argv[i], "--record-sec") == 0 && (v = need_arg(&i, argc, argv))) {
            record_sec = atoi(v);
        } else if (strcmp(argv[i], "--no-viewer-sec") == 0 && (v = need_arg(&i, argc, argv))) {
            no_viewer_sec = atoi(v);
        } else if (strcmp(argv[i], "--log-level") == 0 && (v = need_arg(&i, argc, argv))) {
            log_level = atoi(v);
        } else if (strcmp(argv[i], "--gb-server") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_server = v;
        } else if (strcmp(argv[i], "--gb-server-id") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_server_id = v;
        } else if (strcmp(argv[i], "--gb-domain") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_domain = v;
        } else if (strcmp(argv[i], "--gb-device-id") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_device = v;
        } else if (strcmp(argv[i], "--gb-channel-id") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_channel = v;
        } else if (strcmp(argv[i], "--gb-password") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_password = v;
        } else if (strcmp(argv[i], "--gb-local-port") == 0 && (v = need_arg(&i, argc, argv))) {
            gb_local = atoi(v);
        } else if (strcmp(argv[i], "--osd") == 0) {
            osd_on = 1;
        } else if (strcmp(argv[i], "--ttf") == 0 && (v = need_arg(&i, argc, argv))) {
            osd_on = 1;
            osd_ttf = v;
        } else if (strcmp(argv[i], "--font-size") == 0 && (v = need_arg(&i, argc, argv))) {
            osd_font_px = atoi(v);
        } else if (strcmp(argv[i], "--label") == 0 && (v = need_arg(&i, argc, argv))) {
            osd_on = 1;
            osd_label = v;
        } else if (strcmp(argv[i], "--bitrate") == 0 && (v = need_arg(&i, argc, argv))) {
            osd_kbps = atoi(v);
        } else {
            fprintf(stderr, "未知参数: %s\n", argv[i]);
            usage();
            return 2;
        }
    }

    if (self_test) return test_suite_cli(only_case);

    if (pull_url && annexb_path) {
        fprintf(stderr, "--pull 与 --annexb 只能同时指定一个\n");
        return 2;
    }

    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = bind_ip;
    cfg.public_ip = public_ip;
    cfg.rtsp_port = (uint16_t)rtsp_port;
    cfg.http_port = (uint16_t)http_port;
    cfg.max_webrtc_peers = 4;
    cfg.prerecord_ms = prerecord_sec * 1000;
    cfg.record_duration_ms = record_sec * 1000;
    cfg.no_viewer_delay_ms = no_viewer_sec * 1000;
    cfg.log_level = log_level;

    emk_server *srv = emk_server_create(&cfg);
    if (!srv) {
        fprintf(stderr, "emk 服务器启动失败（请检查端口 %d 是否已被占用）\n", rtsp_port);
        return 1;
    }

    emk_stream *st = emk_stream_create(srv, stream_name);
    if (!st) {
        fprintf(stderr, "创建默认流 %s 失败\n", stream_name);
        emk_server_destroy(srv);
        return 1;
    }

    if (gb_server) {
        char host[64];
        const char *colon = strrchr(gb_server, ':');
        if (!colon || (size_t)(colon - gb_server) >= sizeof host || !gb_server_id || !gb_device || !gb_password) {
            fprintf(stderr, "GB28181 参数不完整\n");
            emk_server_destroy(srv);
            return 2;
        }
        memcpy(host, gb_server, (size_t)(colon - gb_server));
        host[colon - gb_server] = 0;
        emk_gb28181_config gb;
        emk_gb28181_config_init(&gb);
        gb.server_ip = host;
        gb.server_port = (uint16_t)atoi(colon + 1);
        gb.server_id = gb_server_id;
        gb.server_domain = gb_domain;
        gb.device_id = gb_device;
        gb.channel_id = gb_channel;
        gb.password = gb_password;
        gb.local_sip_port = (uint16_t)gb_local;
        if (emk_gb28181_start(srv, st, &gb) != EMK_OK) {
            fprintf(stderr, "GB28181 启动失败\n");
            emk_server_destroy(srv);
            return 1;
        }
    }

    test_http *http = NULL;
    if (http_port > 0) {
        http = test_http_start(srv, bind_ip, (uint16_t)http_port, (uint16_t)rtsp_port, stream_name, 0);
        if (!http) {
            fprintf(stderr, "HTTP 网页端口 %d 监听失败\n", http_port);
            emk_server_destroy(srv);
            return 1;
        }
    }

    if (http) {
#if defined(EMK_WITH_OSD) && EMK_WITH_OSD
        if (osd_on) {
            if (test_http_setup_osd(http, 1, 1, 1, osd_ttf, osd_font_px,
                                    osd_label, 24, 24, 1, osd_kbps) != EMK_OK) {
                fprintf(stderr, "开启初始硬件 OSD 管线失败\n");
            }
        }
#else
        (void)osd_on; (void)osd_font_px; (void)osd_kbps; (void)osd_ttf; (void)osd_label;
#endif
        if (pull_url) {
            if (test_http_start_pull(http, stream_name, pull_url, 0, codec) != EMK_OK)
                fprintf(stderr, "启动初始 RTSP 拉流失败: %s\n", pull_url);
        } else if (annexb_path) {
            if (test_http_start_annexb_file(http, stream_name, annexb_path, codec, fps, 1) != EMK_OK)
                fprintf(stderr, "读取初始 Annex-B 文件失败: %s\n", annexb_path);
        } else if (auto_sim) {
            test_http_start_sim(http, stream_name, codec, scene, fps, 0);
        }
    }

    const char *ip = emk_server_ip(srv);
    printf("emk %s  rtsp=%d webrtc=%d gb28181=%d record=%d (预录上限 %ds)\n",
           emk_version(), emk_has_rtsp(), emk_has_webrtc(), emk_has_gb28181(),
           emk_has_record(), cfg.prerecord_ms / 1000);
    if (http_port > 0) {
        printf("测试网页  http://127.0.0.1:%d/?stream=%s  (局域网 http://%s:%d/)\n",
               http_port, stream_name, ip, http_port);
    }
    if (rtsp_port > 0) {
        printf("RTSP播放  rtsp://%s:%d/%s\n", ip, rtsp_port, stream_name);
    }
    printf("接口自测  emk_demo --self-test\n");
    fflush(stdout);

#ifdef _WIN32
    SetConsoleCtrlHandler(on_ctrl, TRUE);
#else
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
#endif

    while (g_run) {
        if (http) test_http_poll(http, 50);
        emk_server_poll(srv, http ? 0 : 50);
    }

    test_http_stop(http);
    emk_server_destroy(srv);
    return 0;
}
