#ifndef EMK_TEST_HTTP_H
#define EMK_TEST_HTTP_H

#include "emk/emk.h"

#include <stdint.h>

typedef struct test_http test_http;

test_http *test_http_start(emk_server *srv, const char *bind_ip, uint16_t http_port,
                           uint16_t rtsp_port, const char *default_stream, int quiet_console);
void test_http_stop(test_http *http);
void test_http_poll(test_http *http, int timeout_ms);

/* 控制输入源（供命令行启动参数与网页共用） */
int test_http_start_sim(test_http *http, const char *stream_name, emk_codec codec,
                        int scene, int fps, int via_parser);
int test_http_start_pull(test_http *http, const char *stream_name, const char *url,
                         int loopback, emk_codec loop_codec);
int test_http_start_annexb_file(test_http *http, const char *stream_name, const char *path,
                                emk_codec codec, int fps, int loop);

/* OSD 款构建时：供命令行启动或网页实时开启/配置硬件解码叠加再编码管线 */
int test_http_setup_osd(test_http *http, int pipe_on, int label_on, int clock_on,
                        const char *ttf_path, int font_px, const char *label_text,
                        int x, int y, int scale, int bitrate_kbps);

#endif
