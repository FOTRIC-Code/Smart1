#ifndef EMK_TEST_SIM_H
#define EMK_TEST_SIM_H

#include "emk/emk.h"

enum {
    SIM_SCENE_THERMAL = 0,
    SIM_SCENE_BARS = 1,
    SIM_SCENE_RADAR = 2,
    SIM_SCENE_CYCLE = 3
};

#define SIM_WIDTH  256
#define SIM_HEIGHT 144

/* 生成一帧模拟视频访问单元（Annex-B），无需外部编码库或文件。 */
int test_sim_build_frame(emk_codec codec, int scene, uint32_t seq_no, int keyframe,
                         uint8_t *out, size_t cap, size_t *out_len);

const char *test_sim_scene_name(int scene);

#endif
