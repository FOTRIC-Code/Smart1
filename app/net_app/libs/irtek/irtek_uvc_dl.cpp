#include "irtek_uvc_dl.h"

#include "IRtekUVCSDK/IRtekUVCSDK.h"
#include "libs/app_lib_bind.h"
#include "libs/log/log.h"

#include <dlfcn.h>
#include <stdint.h>
#include <sys/stat.h>

static void *s_h;

#define LOAD(name)                                                             \
	do {                                                                   \
		*(void **)(&p_##name) = dlsym(s_h, #name);                     \
		if (!p_##name) {                                               \
			LOGE("irtek uvc dlsym %s: %s", #name, dlerror());      \
			return -1;                                             \
		}                                                              \
	} while (0)

static INT32 (*p_uvc_sdk_init)();
static INT32 (*p_uvc_enable_log)(bool);
static INT32 (*p_uvc_sdk_cleanup)();
static INT32 (*p_uvc_get_uvc_list)(uvc_device *, USHORT, USHORT *);
static INT32 (*p_uvc_set_hotplug_callback)(on_uvc_found_cb);
static INT32 (*p_uvc_login)(USHORT, USHORT, HANDLE *);
static INT32 (*p_uvc_login_by_path)(BYTE *, USHORT, HANDLE *);
static INT32 (*p_uvc_logout)(HANDLE *);
static INT32 (*p_uvc_get_frame_list)(HANDLE, uvc_frame_info *, USHORT, USHORT *);
static INT32 (*p_uvc_set_stream_callback)(HANDLE, uvc_frame_info *,
					  on_frame_received_cb);
static INT32 (*p_uvc_get_lens_info)(HANDLE, uvc_lens_info *);
static INT32 (*p_uvc_thermal_calibrate)(HANDLE);
static INT32 (*p_uvc_get_thermal_shutter_mode)(HANDLE, uvc_enum_shutter_mode *);
static INT32 (*p_uvc_set_thermal_shutter_mode)(HANDLE,
					       const uvc_enum_shutter_mode *);
static INT32 (*p_uvc_get_thermal_shutter_time)(HANDLE, USHORT *);
static INT32 (*p_uvc_set_thermal_shutter_time)(HANDLE, const USHORT *);
static INT32 (*p_uvc_get_thermal_range)(HANDLE, USHORT *);
static INT32 (*p_uvc_set_thermal_range)(HANDLE, const USHORT *);
static INT32 (*p_uvc_get_thermal_params)(HANDLE, uvc_thermal_params *);
static INT32 (*p_uvc_set_thermal_params)(HANDLE, const uvc_thermal_params *);
static INT32 (*p_uvc_get_image_params)(HANDLE, uvc_image_params *);
static INT32 (*p_uvc_set_image_params)(HANDLE, const uvc_image_params *);
static INT32 (*p_uvc_set_thermal_color_dist)(HANDLE, const uvc_enum_color_dist_type *);
static INT32 (*p_uvc_get_thermal_palette)(HANDLE, uvc_palette *);
static INT32 (*p_uvc_set_thermal_palette)(HANDLE, const uvc_palette *);
static INT32 (*p_uvc_get_thermal_gain)(HANDLE, uvc_thermal_gain *);
static INT32 (*p_uvc_set_thermal_gain)(HANDLE, const uvc_thermal_gain *);
static INT32 (*p_uvc_get_thermal_preset_palettes)(HANDLE, uvc_preset_palettes *);
static INT32 (*p_uvc_get_thermal_image_from_frame)(HANDLE, const uvc_frame_data *,
						   const uvc_enum_color_space_type *,
						   uvc_frame_data *,
						   uvc_thermal_image_info *);
static INT32 (*p_uvc_get_thermal_sr)(HANDLE, uvc_enum_sr_mode *);
static INT32 (*p_uvc_set_thermal_sr)(HANDLE, const uvc_enum_sr_mode *);

int irtek_uvc_dl_open(void)
{
	Dl_info info;
	struct stat st;
	char path[320];
	const char *loaded = path;
	void *sym;

	if (s_h)
		return 0;
	if (app_lib_resolve("libIRtekUVCSDK.so", path, sizeof(path)) != 0)
		return -1;
	s_h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
	if (!s_h) {
		LOGE("irtek uvc dlopen %s: %s", path, dlerror());
		return -1;
	}
	LOAD(uvc_sdk_init);
	LOAD(uvc_enable_log);
	LOAD(uvc_sdk_cleanup);
	LOAD(uvc_get_uvc_list);
	LOAD(uvc_set_hotplug_callback);
	LOAD(uvc_login);
	LOAD(uvc_login_by_path);
	LOAD(uvc_logout);
	LOAD(uvc_get_frame_list);
	LOAD(uvc_set_stream_callback);
	LOAD(uvc_get_lens_info);
	LOAD(uvc_thermal_calibrate);
	LOAD(uvc_get_thermal_shutter_mode);
	LOAD(uvc_set_thermal_shutter_mode);
	LOAD(uvc_get_thermal_shutter_time);
	LOAD(uvc_set_thermal_shutter_time);
	LOAD(uvc_get_thermal_range);
	LOAD(uvc_set_thermal_range);
	LOAD(uvc_get_thermal_params);
	LOAD(uvc_set_thermal_params);
	LOAD(uvc_get_image_params);
	LOAD(uvc_set_image_params);
	LOAD(uvc_set_thermal_color_dist);
	LOAD(uvc_get_thermal_palette);
	LOAD(uvc_set_thermal_palette);
	LOAD(uvc_get_thermal_gain);
	LOAD(uvc_set_thermal_gain);
	LOAD(uvc_get_thermal_preset_palettes);
	LOAD(uvc_get_thermal_image_from_frame);
	LOAD(uvc_get_thermal_sr);
	LOAD(uvc_set_thermal_sr);

	sym = (void *)(uintptr_t)p_uvc_sdk_init;
	if (dladdr(sym, &info) && info.dli_fname)
		loaded = info.dli_fname;
	if (stat(loaded, &st) == 0)
		LOGI("irtek uvc dlopen %s (%lld bytes)", loaded,
		     (long long)st.st_size);
	else
		LOGI("irtek uvc dlopen %s", loaded);
	return 0;
}

INT32 uvc_sdk_init()
{
	return p_uvc_sdk_init();
}

INT32 uvc_enable_log(bool enable)
{
	return p_uvc_enable_log(enable);
}

INT32 uvc_sdk_cleanup()
{
	return p_uvc_sdk_cleanup();
}

INT32 uvc_get_uvc_list(uvc_device *device_list, USHORT length, USHORT *out_length)
{
	return p_uvc_get_uvc_list(device_list, length, out_length);
}

INT32 uvc_set_hotplug_callback(on_uvc_found_cb cb)
{
	return p_uvc_set_hotplug_callback(cb);
}

INT32 uvc_login(USHORT vid, USHORT pid, HANDLE *h)
{
	return p_uvc_login(vid, pid, h);
}

INT32 uvc_login_by_path(BYTE *path, USHORT length, HANDLE *h)
{
	return p_uvc_login_by_path(path, length, h);
}

INT32 uvc_logout(HANDLE *h)
{
	return p_uvc_logout(h);
}

INT32 uvc_get_frame_list(HANDLE h, uvc_frame_info *frames, USHORT length,
			 USHORT *out_length)
{
	return p_uvc_get_frame_list(h, frames, length, out_length);
}

INT32 uvc_set_stream_callback(HANDLE h, uvc_frame_info *frame,
			      on_frame_received_cb cb)
{
	return p_uvc_set_stream_callback(h, frame, cb);
}

INT32 uvc_get_lens_info(HANDLE h, uvc_lens_info *info)
{
	return p_uvc_get_lens_info(h, info);
}

INT32 uvc_thermal_calibrate(HANDLE h)
{
	return p_uvc_thermal_calibrate(h);
}

INT32 uvc_get_thermal_shutter_mode(HANDLE h, uvc_enum_shutter_mode *mode)
{
	return p_uvc_get_thermal_shutter_mode(h, mode);
}

INT32 uvc_set_thermal_shutter_mode(HANDLE h, const uvc_enum_shutter_mode *mode)
{
	return p_uvc_set_thermal_shutter_mode(h, mode);
}

INT32 uvc_get_thermal_shutter_time(HANDLE h, USHORT *minutes)
{
	return p_uvc_get_thermal_shutter_time(h, minutes);
}

INT32 uvc_set_thermal_shutter_time(HANDLE h, const USHORT *minutes)
{
	return p_uvc_set_thermal_shutter_time(h, minutes);
}

INT32 uvc_get_thermal_range(HANDLE h, USHORT *range_id)
{
	return p_uvc_get_thermal_range(h, range_id);
}

INT32 uvc_set_thermal_range(HANDLE h, const USHORT *range_id)
{
	return p_uvc_set_thermal_range(h, range_id);
}

INT32 uvc_get_thermal_params(HANDLE h, uvc_thermal_params *param)
{
	return p_uvc_get_thermal_params(h, param);
}

INT32 uvc_set_thermal_params(HANDLE h, const uvc_thermal_params *param)
{
	return p_uvc_set_thermal_params(h, param);
}

INT32 uvc_get_image_params(HANDLE h, uvc_image_params *param)
{
	return p_uvc_get_image_params(h, param);
}

INT32 uvc_set_image_params(HANDLE h, const uvc_image_params *param)
{
	return p_uvc_set_image_params(h, param);
}

INT32 uvc_set_thermal_color_dist(HANDLE h, const uvc_enum_color_dist_type *type)
{
	return p_uvc_set_thermal_color_dist(h, type);
}

INT32 uvc_get_thermal_palette(HANDLE h, uvc_palette *palette)
{
	return p_uvc_get_thermal_palette(h, palette);
}

INT32 uvc_set_thermal_palette(HANDLE h, const uvc_palette *palette)
{
	return p_uvc_set_thermal_palette(h, palette);
}

INT32 uvc_get_thermal_gain(HANDLE h, uvc_thermal_gain *gain)
{
	return p_uvc_get_thermal_gain(h, gain);
}

INT32 uvc_set_thermal_gain(HANDLE h, const uvc_thermal_gain *gain)
{
	return p_uvc_set_thermal_gain(h, gain);
}

INT32 uvc_get_thermal_preset_palettes(HANDLE h, uvc_preset_palettes *palettes)
{
	return p_uvc_get_thermal_preset_palettes(h, palettes);
}

INT32 uvc_get_thermal_image_from_frame(HANDLE h, const uvc_frame_data *frame,
				       const uvc_enum_color_space_type *type,
				       uvc_frame_data *image,
				       uvc_thermal_image_info *info)
{
	return p_uvc_get_thermal_image_from_frame(h, frame, type, image, info);
}

INT32 uvc_get_thermal_sr(HANDLE h, uvc_enum_sr_mode *mode)
{
	return p_uvc_get_thermal_sr(h, mode);
}

INT32 uvc_set_thermal_sr(HANDLE h, const uvc_enum_sr_mode *mode)
{
	return p_uvc_set_thermal_sr(h, mode);
}
