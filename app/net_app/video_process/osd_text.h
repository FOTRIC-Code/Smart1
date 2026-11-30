#ifndef NET_APP_OSD_TEXT_H
#define NET_APP_OSD_TEXT_H

#include "rga_convert.h"

#include <stdint.h>

/*
 * Max/Min labels and extrema marks as straight-alpha RGBA patches.
 * Glyphs are rasterized here; RGA blends the patches onto the live frame.
 * Content rebuilds at 1 Hz, or when the unit / encode size changes.
 */
int osd_text_collect(int width, int height, uint64_t now_us,
		     struct rga_rgba_patch *out, int max_out);
void osd_text_reset(void);

#endif
