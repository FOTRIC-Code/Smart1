/*
 * osd_demo.c - OSD 款 (libemk_osd) 一体化实机演示与全功能网页控制台
 *
 * 完整保留原 emk_demo 的全部网页功能（视频流转发、模拟源/RTSP拉流/Annex-B裸流切换、
 * WebRTC 实时播放、流请求/无人观看回调、提前预录与 MP4 在线回放、14 模块接口自测与单接口调试），
 * 并默认启用硬件解码 + RGA 叠加 + 硬件再编码与外部标准 .ttf 多语言支持。
 */
#include "emk/emk.h"
#include "emk/emk_osd.h"
#include "test_http.h"
#include "test_sim.h"
#include "test_suite.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static volatile LONG g_run = 1;
static BOOL WINAPI on_ctrl(DWORD k) { (void)k; InterlockedExchange(&g_run, 0); return TRUE; }
#else
#include <signal.h>
static volatile sig_atomic_t g_run = 1;
static void on_sig(int s) { (void)s; g_run = 0; }
#endif

static void usage(void) {
    fprintf(stderr,
            "osd_demo — libemk_osd 完整流媒体转发 + 硬件编解码 OSD 控制台\n\n"
            "  --probe               仅检测本机硬解/RGA/硬编硬件能力并退出\n"
            "  --self-test           运行全部 14 个模块自动化接口测试并退出\n"
            "  --http-port N         完整网页测试台端口，默认 8080（0 关闭网页）\n"
            "  --rtsp-port N         RTSP 服务端口，默认 8554\n"
            "  --bind IP             监听地址，默认 0.0.0.0\n"
            "  --public-ip IP        写入 SDP / 播放地址的本机 IP\n"
            "  --stream NAME         默认流名，默认 live\n"
            "  --pull URL            启动时拉取外部 RTSP 流并叠加硬件 OSD\n"
            "  --annexb FILE         启动时读取本地 Annex-B 裸码流并叠加硬件 OSD\n"
            "  --codec h264|h265     初始编码，默认 h264\n"
            "  --scene 0-4           初始模拟场景（默认 4=1080p 高清动态彩条）\n"
            "  --fps N               初始帧率，默认 25\n"
            "  --bitrate KBPS        硬件重编码目标码率 (kbps)，默认 4000\n"
            "  --ttf FILE            外部标准 .ttf/.ttc 字体文件（默认自动加载示例 sample_multilang.ttf）\n"
            "  --font-size PX        外部 .ttf 渲染像素字高，默认 28\n"
            "  --label TEXT          初始 OSD UTF-8 文本\n"
            "  --x N / --y N         初始 OSD 坐标，默认 24, 24\n"
            "  --no-osd              启动时暂不打开硬件 OSD（可在网页随时开启）\n");
}

static const char *find_default_ttf(void) {
    FILE *fp = fopen("plugins/osd/examples/sample_multilang.ttf", "rb");
    if (fp) {
        fclose(fp);
        return "plugins/osd/examples/sample_multilang.ttf";
    }
#ifdef EMK_OSD_DEFAULT_TTF
    fp = fopen(EMK_OSD_DEFAULT_TTF, "rb");
    if (fp) {
        fclose(fp);
        return EMK_OSD_DEFAULT_TTF;
    }
#endif
    return NULL;
}

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    int only_probe = 0;
    int self_test = 0;
    const char *only_case = NULL;
    const char *bind_ip = NULL;
    const char *public_ip = NULL;
    const char *stream_name = "live";
    const char *pull_url = NULL;
    const char *annexb_path = NULL;
    const char *ttf_path = NULL;
    const char *init_label = "通道01 前门热像监控 正常";
    emk_codec codec = EMK_CODEC_H264;
    int http_port = 8080;
    int rtsp_port = 8554;
    int scene = 4; /* 默认 1080p 高清彩条源 */
    int fps = 25;
    int bitrate_kbps = 4000;
    int font_px = 28;
    int osd_x = 24;
    int osd_y = 24;
    int enable_osd = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage();
            return 0;
        } else if (strcmp(argv[i], "--probe") == 0) {
            only_probe = 1;
        } else if (strcmp(argv[i], "--self-test") == 0 || strcmp(argv[i], "--test") == 0) {
            self_test = 1;
        } else if (strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            self_test = 1;
            only_case = argv[++i];
        } else if (strcmp(argv[i], "--no-osd") == 0) {
            enable_osd = 0;
        } else if (strcmp(argv[i], "--http-port") == 0 && i + 1 < argc) {
            http_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rtsp-port") == 0 && i + 1 < argc) {
            rtsp_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (strcmp(argv[i], "--public-ip") == 0 && i + 1 < argc) {
            public_ip = argv[++i];
        } else if (strcmp(argv[i], "--stream") == 0 && i + 1 < argc) {
            stream_name = argv[++i];
        } else if (strcmp(argv[i], "--pull") == 0 && i + 1 < argc) {
            pull_url = argv[++i];
        } else if (strcmp(argv[i], "--annexb") == 0 && i + 1 < argc) {
            annexb_path = argv[++i];
        } else if (strcmp(argv[i], "--codec") == 0 && i + 1 < argc) {
            i++;
            codec = (strcmp(argv[i], "h265") == 0 || strcmp(argv[i], "hevc") == 0) ? EMK_CODEC_H265 : EMK_CODEC_H264;
        } else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            fps = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) {
            bitrate_kbps = atoi(argv[++i]);
        } else if ((strcmp(argv[i], "--ttf") == 0 || strcmp(argv[i], "--font") == 0) && i + 1 < argc) {
            ttf_path = argv[++i];
        } else if (strcmp(argv[i], "--font-size") == 0 && i + 1 < argc) {
            font_px = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--label") == 0 && i + 1 < argc) {
            init_label = argv[++i];
        } else if (strcmp(argv[i], "--x") == 0 && i + 1 < argc) {
            osd_x = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--y") == 0 && i + 1 < argc) {
            osd_y = atoi(argv[++i]);
        }
    }

    if (self_test) return test_suite_cli(only_case);

    emk_osd_caps caps;
    memset(&caps, 0, sizeof caps);
    caps.struct_size = sizeof caps;
    int probe_rc = emk_osd_probe(&caps);
    printf("emk_osd %s probe: available=%d detail=\"%s\"\n",
           emk_osd_version(), caps.available, caps.detail);
    if (only_probe) {
        return (probe_rc == EMK_OK && caps.available) ? 0 : 1;
    }

    if (!ttf_path) ttf_path = find_default_ttf();

    emk_config cfg;
    emk_config_init(&cfg);
    cfg.bind_ip = bind_ip;
    cfg.public_ip = public_ip;
    cfg.rtsp_port = (uint16_t)rtsp_port;
    cfg.http_port = (uint16_t)http_port;
    cfg.max_streams = 6;
    cfg.max_webrtc_peers = 4;

    emk_server *srv = emk_server_create(&cfg);
    if (!srv) {
        fprintf(stderr, "emk 服务器启动失败（请检查端口 %d 是否已被占用）\n", rtsp_port);
        return 1;
    }

    if (!emk_stream_create(srv, stream_name)) {
        emk_server_destroy(srv);
        return 1;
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
        if (enable_osd && caps.available) {
            int scale = ttf_path ? 1 : 2;
            if (test_http_setup_osd(http, 1, 1, 1, ttf_path, font_px,
                                    init_label, osd_x, osd_y, scale, bitrate_kbps) != EMK_OK) {
                fprintf(stderr, "警告: 初始开启硬件 OSD 失败，当前以直通模式启动\n");
            }
        }
        if (pull_url) {
            test_http_start_pull(http, stream_name, pull_url, 0, codec);
        } else if (annexb_path) {
            test_http_start_annexb_file(http, stream_name, annexb_path, codec, fps, 1);
        } else {
            test_http_start_sim(http, stream_name, codec, scene, fps, 0);
        }
    }

    const char *ip = emk_server_ip(srv);
    printf("============================================================\n");
    printf("  完整测试与视频控制台 : http://%s:%d/?stream=%s\n", ip, http_port, stream_name);
    printf("  RTSP 播放地址        : rtsp://%s:%d/%s\n", ip, rtsp_port, stream_name);
    printf("  外部多语言 TTF       : %s\n", ttf_path ? ttf_path : "(未指定，使用内置基础 ASCII)");
    printf("============================================================\n");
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
