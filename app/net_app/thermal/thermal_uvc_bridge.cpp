#include "thermal_uvc_bridge.h"

#include "libs/irtek/irtek_uvc_dl.h"
#include "libs/log/log.h"
#include "video_process/image_convert.h"

#include "IRtekUVCSDK/IRtekUVCSDK.h"
#include "uvc_frame_utils.h"

extern "C" {
#include "net_common/net_common.h"
}

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <pthread.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern "C" {
#include "time/time_util.h"
}

namespace
{
/* Hotplug can surface the USB device before Novatek vendor controls answer.
 * Starting the stream in that window crashes inside libIRtekUVCSDK
 * (PROBE/COMMIT / bulk worker). Wait for at least one config GET to succeed. */
constexpr int kDeviceReadyAttempts = 8;
constexpr int kDeviceReadyDelayMs = 250;
/* A GET that blocks this long is the USB control timeout. Do not issue the
 * other GETs in the same attempt, and bail out after two slow timeouts instead
 * of burning all 8 attempts (~42s). */
constexpr unsigned kSlowControlMs = 1000;
constexpr int kSlowControlMaxAttempts = 2;
/* After logout, wait before the next login so the module can finish coming back.
 * CLOCK_MONOTONIC. video_process still calls start() every 1s. */
constexpr uint64_t kOpenSettleUs = 3ULL * 1000ULL * 1000ULL;
/* Re-enumeration on the same port keeps the IRtek bus/port path and changes
 * the usbfs device number. Remove and arrive can both land before the worker
 * runs; a one-slot queue keeps only arrive and the deleted fd stays open. */
constexpr size_t kHotplugQueueMax = 8;
constexpr int kHotplugPollMs = 500;
/* No frame callback (shutter frames included) for this long means the usbfs
 * node is gone. Measured with CLOCK_MONOTONIC. */
constexpr uint64_t kStreamStallUs = 3ULL * 1000ULL * 1000ULL;

class HotplugLock
{
public:
    explicit HotplugLock(pthread_mutex_t* mu) : _mu(mu)
    {
        pthread_mutex_lock(_mu);
    }

    ~HotplugLock()
    {
        pthread_mutex_unlock(_mu);
    }

    HotplugLock(const HotplugLock&) = delete;
    HotplugLock& operator=(const HotplugLock&) = delete;

private:
    pthread_mutex_t* _mu;
};

bool usb_callbacks_stalled(bool activity_valid, uint64_t activity_us,
                           uint64_t now_us, uint64_t stall_us)
{
    if (!activity_valid || now_us < activity_us)
    {
        return false;
    }
    return now_us - activity_us >= stall_us;
}

/* First gap is 3s. Further reopens that still get no callback wait longer,
 * so a sensor that enumerates but never streams is not reset every 3s. */
uint64_t stream_stall_limit_us(int reopens)
{
    constexpr uint64_t kCapUs = 30ULL * 1000ULL * 1000ULL;
    if (reopens <= 0)
    {
        return kStreamStallUs;
    }
    const unsigned shift = reopens > 4 ? 4u : static_cast<unsigned>(reopens);
    const uint64_t limit = kStreamStallUs << shift;
    return limit > kCapUs ? kCapUs : limit;
}

bool marker_requests_center(const char* marker_name)
{
    return marker_name && std::strstr(marker_name, "center") != nullptr;
}

/* Monotonic duration of one IRtek call. The SDK has no timeout argument;
 * a multi-second return is the USB control transfer blocking. */
template <typename Fn>
INT32 timed_uvc_call(const char* name, Fn&& fn, unsigned* elapsed_ms_out = nullptr)
{
    const uint64_t start_us = time_mono_us();
    const INT32 rc = fn();
    const uint64_t now_us = time_mono_us();
    const unsigned elapsed_ms = now_us >= start_us
        ? static_cast<unsigned>((now_us - start_us) / 1000ULL)
        : 0U;
    if (elapsed_ms_out)
    {
        *elapsed_ms_out = elapsed_ms;
    }
    if (rc == UVC_EC_OK)
    {
        LOGI("thermal_uvc: %s ok in %u ms", name, elapsed_ms);
    }
    else
    {
        LOGW("thermal_uvc: %s failed rc=%d in %u ms", name, static_cast<int>(rc), elapsed_ms);
    }
    return rc;
}

uvc_enum_color_dist_type color_dist_from_config(int value)
{
    if (value == NET_THERMAL_T_TWB)
    {
        return uvc_enum_color_dist_type::T_TWB;
    }
    if (value == NET_THERMAL_TEMP_LINEAR)
    {
        return uvc_enum_color_dist_type::TEMP_LINEAR;
    }
    return uvc_enum_color_dist_type::AD_LINEAR;
}

uvc_enum_thermal_gain_mode gain_mode_from_config(int value)
{
    if (value == NET_THERMAL_FIXED)
    {
        return uvc_enum_thermal_gain_mode::FIXED;
    }
    return uvc_enum_thermal_gain_mode::AUTO;
}

uvc_palette palette_from_config(const thermal_settings_t& cfg)
{
    uvc_palette pal {};
    pal.ref_no = static_cast<BYTE>(cfg.palette_ref_no & 0xFF);
    pal.inverted = cfg.palette_inverted ? 1 : 0;
    if (cfg.palette_ref_no == NET_CUSTOM_PALETTE && cfg.palette_color_count > 0)
    {
        const int count = std::min(cfg.palette_color_count, NET_MAX_PALETTE_COLORS);
        for (int i = 0; i < count; ++i)
        {
            pal.colors[i] = static_cast<UINT32>(static_cast<uint32_t>(cfg.palette_colors[i]) << 8);
        }
    }
    return pal;
}

bool thermal_gain_from_frame(const thermal_settings_t& cfg, const UvcParsedFrame& parsed,
                             uvc_thermal_gain* gain)
{
    float ad_min = 0.0f;
    float ad_max = 0.0f;
    if (!gain || !parsed.has_lut)
    {
        return false;
    }
    if (!kelvin_to_ad(cfg.gain_min, parsed.lut_ad, parsed.lut_temp, &ad_min)
        || !kelvin_to_ad(cfg.gain_max, parsed.lut_ad, parsed.lut_temp, &ad_max))
    {
        return false;
    }
    if (ad_max < ad_min)
    {
        const float swap = ad_min;
        ad_min = ad_max;
        ad_max = swap;
    }
    if (ad_max <= ad_min)
    {
        if (ad_max < 65535.0f)
        {
            ad_max = ad_min + 1.0f;
        }
        else if (ad_min > 0.0f)
        {
            ad_min = ad_max - 1.0f;
        }
        else
        {
            return false;
        }
    }
    float span = ad_max - ad_min;
    if (span < 1.0f)
    {
        span = 1.0f;
    }
    if (span > 65535.0f)
    {
        span = 65535.0f;
    }
    auto to_ad = [](float ad) -> USHORT {
        if (!std::isfinite(ad) || ad <= 0.0f)
        {
            return 0;
        }
        if (ad >= 65535.0f)
        {
            return 65535;
        }
        return static_cast<USHORT>(ad + 0.5f);
    };
    gain->mode = gain_mode_from_config(cfg.gain_mode);
    gain->min = to_ad(ad_min);
    gain->max = to_ad(ad_max);
    if (gain->max <= gain->min)
    {
        if (gain->max < 65535)
        {
            gain->max = static_cast<USHORT>(gain->min + 1);
        }
        else if (gain->min > 0)
        {
            gain->min = static_cast<USHORT>(gain->max - 1);
        }
        else
        {
            return false;
        }
    }
    USHORT span_ad = to_ad(span);
    if (span_ad == 0)
    {
        span_ad = 1;
    }
    if (span_ad > gain->max)
    {
        span_ad = gain->max;
    }
    gain->fixed_span = cfg.gain_fixed_span ? 1 : 0;
    gain->span = span_ad;
    return true;
}

class ThermalUvcProvider
{
public:
    static ThermalUvcProvider& instance()
    {
        static ThermalUvcProvider provider;
        return provider;
    }

    int start()
    {
        std::lock_guard<std::mutex> api(_api_mutex);
        if (stop_requested())
        {
            return 0;
        }

        bool initialized = false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_streaming)
            {
                return 0;
            }
            clear_last_error_locked();
            initialized = _sdk_initialized;
        }

        if (!initialized)
        {
            std::lock_guard<std::mutex> life(_lifecycle_mutex);
            if (!ensure_sdk_locked())
            {
                return -1;
            }
            ensure_worker_locked();
        }

        request_open();
        return 0;
    }

    void stop()
    {
        _stopping.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> api(_api_mutex);
        _stopping.store(true, std::memory_order_release);

        {
            HotplugLock lock(&_hotplug_mu);
            _worker_running = false;
            _open_requested = false;
            _hotplug_queue.clear();
            pthread_cond_broadcast(&_hotplug_cv);
        }
        if (_worker.joinable())
        {
            _worker.join();
        }

        std::lock_guard<std::mutex> life(_lifecycle_mutex);
        unregister_hotplug();
        close_session();
        cleanup_sdk();
        _stopping.store(false, std::memory_order_release);
    }

    int get_marker_max_temp(const char* marker_name, float* temp_celsius)
    {
        if (!temp_celsius)
        {
            return -1;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (!_has_raw)
        {
            return -1;
        }

        float value_kelvin = _max_temp_kelvin;
        if (marker_requests_center(marker_name))
        {
            value_kelvin = _center_temp_kelvin;
        }

        if (!std::isfinite(value_kelvin))
        {
            return -1;
        }

        *temp_celsius = value_kelvin - 273.15f;
        return 0;
    }

    int get_global_min_temp(float* temp_celsius)
    {
        if (!temp_celsius)
        {
            return -1;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (!_has_raw || !std::isfinite(_min_temp_kelvin))
        {
            return -1;
        }

        *temp_celsius = _min_temp_kelvin - 273.15f;
        return 0;
    }

    int ad_to_celsius(uint16_t ad, float* temp_celsius)
    {
        if (!temp_celsius)
        {
            return -1;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (!_has_raw || !_latest_raw.has_lut)
        {
            return -1;
        }

        const float kelvin = interpolate_temperature_kelvin(
            ad, _latest_raw.lut_ad, _latest_raw.lut_temp);
        if (!std::isfinite(kelvin))
        {
            return -1;
        }
        *temp_celsius = kelvin - 273.15f;
        return 0;
    }

    int copy_latest_raw(uint16_t* pixels, size_t capacity, size_t* count,
                        int* width, int* height, unsigned int* frame_no)
    {
        if (!count)
        {
            return -1;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (!_has_raw || _latest_raw.raw_pixels.empty())
        {
            *count = 0;
            return -1;
        }

        const size_t needed = _latest_raw.raw_pixels.size();
        *count = needed;
        if (width)
        {
            *width = static_cast<int>(_latest_raw.width);
        }
        if (height)
        {
            *height = static_cast<int>(_latest_raw.image_height);
        }
        if (frame_no)
        {
            *frame_no = _latest_raw.frame_no;
        }
        if (!pixels || capacity < needed)
        {
            return -1;
        }

        std::memcpy(pixels, _latest_raw.raw_pixels.data(),
                    needed * sizeof(uint16_t));
        return 0;
    }

    int copy_preview_bgr(thermal_preview_frame_t* frame)
    {
        UvcParsedFrame snapshot;
        uint32_t snapshot_gen = 0;
        int src_w = 0;
        int src_h = 0;
        int out_w = 0;
        int out_h = 0;
        int flip_mode = 0;
        int rotation = 0;
        uint32_t transform_gen = 0;
        uint32_t isp_gen = 0;
        unsigned int src_frame_no = 0;

        if (!frame)
        {
            return -1;
        }
        frame->err = THERMAL_PREVIEW_OK;

        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_has_raw || _latest_raw.image_height == 0 || _latest_raw.width == 0)
            {
                frame->err = THERMAL_PREVIEW_ERR_NO_RAW;
                return -1;
            }

            src_w = _latest_raw.width;
            src_h = _latest_raw.image_height;
            flip_mode = _flip_mode;
            rotation = _rotation;
            transform_gen = _transform_gen;
            isp_gen = _isp_gen;
            out_w = (rotation == 90 || rotation == 270) ? src_h : src_w;
            out_h = (rotation == 90 || rotation == 270) ? src_w : src_h;
            src_frame_no = _latest_raw.frame_no;
            frame->width = out_w;
            frame->height = out_h;
            frame->frame_no = src_frame_no;
            if (!frame->data)
            {
                return 0;
            }

            const size_t needed = static_cast<size_t>(out_w) * out_h * 3U;
            if (frame->capacity < needed)
            {
                frame->err = THERMAL_PREVIEW_ERR_BUF;
                return -1;
            }

            if (_preview_gen == _raw_gen
                && _preview_transform_gen == transform_gen
                && _preview_isp_gen == isp_gen
                && !_preview_bgr.empty()
                && _preview_bgr.size() >= needed)
            {
                std::memcpy(frame->data, _preview_bgr.data(), needed);
                return 0;
            }

            snapshot = _latest_raw;
            snapshot_gen = _raw_gen;
        }

        std::vector<uint8_t> rendered;
        bool rendered_ok = false;
        {
            std::lock_guard<std::mutex> render_lock(_render_mutex);
            rendered_ok = render_thermal_image(snapshot, rendered);
        }
        if (!rendered_ok)
        {
            render_gray_preview(snapshot, rendered);
        }

        const size_t raw_needed = static_cast<size_t>(src_w) * src_h * 3U;
        if (rendered.size() < raw_needed)
        {
            frame->err = THERMAL_PREVIEW_ERR_RENDER;
            return -1;
        }

        std::vector<uint8_t> output;
        if (flip_mode == 0 && rotation == 0)
        {
            output = std::move(rendered);
        }
        else
        {
            output.resize(raw_needed);
            if (image_transform_bgr(rendered.data(), src_w, src_h, flip_mode,
                                    rotation, output.data(), &out_w, &out_h) != 0)
            {
                frame->err = THERMAL_PREVIEW_ERR_RENDER;
                return -1;
            }
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _preview_bgr.swap(output);
            _preview_gen = snapshot_gen;
            _preview_transform_gen = transform_gen;
            _preview_isp_gen = isp_gen;
            publish_global_temps_locked();
            const size_t needed = static_cast<size_t>(out_w) * out_h * 3U;
            std::memcpy(frame->data, _preview_bgr.data(), needed);
        }
        return 0;
    }

    int get_frame_stats(thermal_frame_stats_t* stats)
    {
        if (!stats)
        {
            return -1;
        }

        stats->callbacks = _stat_callbacks.load();
        stats->drop_empty = _stat_drop_empty.load();
        stats->drop_parse = _stat_drop_parse.load();
        stats->drop_shutter = _stat_drop_shutter.load();
        stats->accepted = _stat_accepted.load();
        stats->last_length = _stat_last_length.load();
        return 0;
    }

    int get_native_size(int* width, int* height)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_streaming)
        {
            return -1;
        }
        const int w = _frame_width > 0 ? _frame_width : _selected_frame.width;
        const int h = _frame_height > 0 ? _frame_height : _selected_frame.height;
        if (w <= 0 || h <= 0)
        {
            return -1;
        }
        if (width)
        {
            *width = w;
        }
        if (height)
        {
            *height = h;
        }
        return 0;
    }

private:
    void publish_global_temps_locked()
    {
        net_global_temps_t temps {};

        if (!std::isfinite(_min_temp_kelvin) || !std::isfinite(_max_temp_kelvin))
        {
            net_common_set_global_temps(&temps);
            return;
        }

        const int src_w = _latest_raw.width;
        const int src_h = _latest_raw.image_height;
        temps.valid = 1;
        temps.min_c = _min_temp_kelvin - 273.15f;
        temps.max_c = _max_temp_kelvin - 273.15f;
        image_transform_point(_min_px, _min_py, src_w, src_h, _flip_mode,
                              _rotation, &temps.min_x, &temps.min_y,
                              &temps.width, &temps.height);
        image_transform_point(_max_px, _max_py, src_w, src_h, _flip_mode,
                              _rotation, &temps.max_x, &temps.max_y,
                              nullptr, nullptr);
        net_common_set_global_temps(&temps);
    }

    struct HotplugEvent
    {
        uvc_device device {};
        bool found = false;
    };

    ThermalUvcProvider()
    {
        pthread_mutex_init(&_hotplug_mu, nullptr);
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        pthread_cond_init(&_hotplug_cv, &attr);
        pthread_condattr_destroy(&attr);
    }

    ThermalUvcProvider(const ThermalUvcProvider&) = delete;
    ThermalUvcProvider& operator=(const ThermalUvcProvider&) = delete;

    std::mutex _lifecycle_mutex;
    std::mutex _api_mutex;
    std::mutex _mutex;
    std::mutex _render_mutex;
    pthread_mutex_t _hotplug_mu {};
    pthread_cond_t _hotplug_cv {};
    std::thread _worker;
    bool _worker_running = false;
    bool _open_requested = false;
    std::atomic<bool> _stopping { false };
    bool _hotplug_registered = false;
    std::deque<HotplugEvent> _hotplug_queue;
    std::atomic<uint64_t> _usb_activity_us { 0 };
    std::atomic<bool> _usb_activity_valid { false };
    std::atomic<int> _stall_reopens { 0 };
    /* Set after a not-ready logout. Callers hold _lifecycle_mutex. */
    bool _open_settle = false;
    uint64_t _open_settle_until_us = 0;
    uvc_device _current_device {};
    HANDLE _handle = nullptr;
    bool _sdk_initialized = false;
    bool _logged_in = false;
    bool _streaming = false;
    bool _has_raw = false;
    bool _lens_info_loaded = false;
    bool _thermal_params_loaded = false;
    bool _range_loaded = false;
    bool _image_params_loaded = false;
    uvc_frame_info _selected_frame {};
    UvcParsedFrame _incoming;
    UvcParsedFrame _latest_raw;
    uint32_t _raw_gen = 0;
    uint32_t _preview_gen = 0;
    uvc_lens_info _lens_info {};
    uvc_thermal_params _thermal_params {};
    uvc_image_params _image_params {};
    USHORT _range_id = 0;
    /* Display transform from g_config.image; _transform_gen invalidates the preview cache. */
    int _flip_mode = 0;
    int _rotation = 0;
    uint32_t _transform_gen = 0;
    uint32_t _preview_transform_gen = 0;
    uint32_t _isp_gen = 0;
    uint32_t _preview_isp_gen = 0;
    bool _isp_dirty = false;
    bool _device_push_pending = false;
    std::vector<uint8_t> _preview_bgr;
    float _max_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
    float _min_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
    float _center_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
    int _max_px = 0;
    int _max_py = 0;
    int _min_px = 0;
    int _min_py = 0;
    uint16_t _frame_width = 0;
    uint16_t _frame_height = 0;
    uint32_t _frame_no = 0;
    std::string _last_error;
    /* Written from the UVC callback thread, read from the capture thread. */
    std::atomic<unsigned int> _stat_callbacks { 0 };
    std::atomic<unsigned int> _stat_drop_empty { 0 };
    std::atomic<unsigned int> _stat_drop_parse { 0 };
    std::atomic<unsigned int> _stat_drop_shutter { 0 };
    std::atomic<unsigned int> _stat_accepted { 0 };
    std::atomic<unsigned int> _stat_last_length { 0 };

    static uvc_frame_info select_best_frame(const uvc_frame_info* frames, USHORT count)
    {
        uvc_frame_info best = frames[0];
        for (USHORT i = 1; i < count; ++i)
        {
            const int best_score = static_cast<int>(best.width) * static_cast<int>(best.height);
            const int candidate_score = static_cast<int>(frames[i].width) * static_cast<int>(frames[i].height);
            if (candidate_score > best_score)
            {
                best = frames[i];
            }
        }
        return best;
    }

    static void sample_minmax_temperature_kelvin(const UvcParsedFrame& parsed,
                                                 float* max_kelvin, float* min_kelvin,
                                                 int* max_x, int* max_y,
                                                 int* min_x, int* min_y)
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const int width = parsed.width;

        if (max_kelvin)
            *max_kelvin = nan;
        if (min_kelvin)
            *min_kelvin = nan;
        if (max_x)
            *max_x = 0;
        if (max_y)
            *max_y = 0;
        if (min_x)
            *min_x = 0;
        if (min_y)
            *min_y = 0;
        if (!parsed.has_lut || parsed.raw_pixels.empty() || width <= 0)
            return;

        uint16_t max_ad = 0;
        uint16_t min_ad = 0xffff;
        size_t max_i = 0;
        size_t min_i = 0;
        for (size_t i = 0; i < parsed.raw_pixels.size(); ++i)
        {
            const uint16_t ad = parsed.raw_pixels[i];
            if (ad > max_ad)
            {
                max_ad = ad;
                max_i = i;
            }
            if (ad < min_ad)
            {
                min_ad = ad;
                min_i = i;
            }
        }
        if (max_kelvin)
            *max_kelvin = interpolate_temperature_kelvin(max_ad, parsed.lut_ad,
                                                         parsed.lut_temp);
        if (min_kelvin)
            *min_kelvin = interpolate_temperature_kelvin(min_ad, parsed.lut_ad,
                                                         parsed.lut_temp);
        if (max_x)
            *max_x = static_cast<int>(max_i % static_cast<size_t>(width));
        if (max_y)
            *max_y = static_cast<int>(max_i / static_cast<size_t>(width));
        if (min_x)
            *min_x = static_cast<int>(min_i % static_cast<size_t>(width));
        if (min_y)
            *min_y = static_cast<int>(min_i / static_cast<size_t>(width));
    }

    static void render_gray_preview(const UvcParsedFrame& parsed, std::vector<uint8_t>& bgr)
    {
        const int width = parsed.width;
        const int height = parsed.image_height;
        if (width <= 0 || height <= 0 || parsed.raw_pixels.size() < static_cast<size_t>(width) * height)
        {
            bgr.clear();
            return;
        }

        bgr.resize(static_cast<size_t>(width) * height * 3);
        for (int i = 0; i < width * height; ++i)
        {
            const uint8_t gray = static_cast<uint8_t>(parsed.raw_pixels[static_cast<size_t>(i)] >> 8);
            bgr[static_cast<size_t>(i) * 3] = gray;
            bgr[static_cast<size_t>(i) * 3 + 1] = gray;
            bgr[static_cast<size_t>(i) * 3 + 2] = gray;
        }
    }

    static void UVC_CALLBACK on_frame_received(const uvc_frame_data* frame)
    {
        instance().note_frame_callback();
        instance().handle_frame(frame);
    }

    static void UVC_CALLBACK on_uvc_found(const uvc_device* device, bool found)
    {
        instance().queue_hotplug(device, found);
    }

    /* SDK path is a binary bus/port id (see build_device_id), not a C string. */
    static std::string format_device_path(const uvc_device& device)
    {
        char buf[3 * UVC_LEN_64 + 1];
        size_t pos = 0;
        for (size_t i = 0; i < sizeof(device.path) && pos + 3 < sizeof(buf); ++i)
        {
            if (device.path[i] == 0 && i > 0)
            {
                break;
            }
            pos += static_cast<size_t>(std::snprintf(
                buf + pos, sizeof(buf) - pos, "%s%02x", i ? ":" : "", device.path[i]));
        }
        buf[pos] = '\0';
        return buf;
    }

    static bool same_device(const uvc_device& lhs, const uvc_device& rhs)
    {
        if (lhs.path[0] != 0 || rhs.path[0] != 0)
        {
            return std::memcmp(lhs.path, rhs.path, sizeof(lhs.path)) == 0;
        }
        return lhs.vid == rhs.vid && lhs.pid == rhs.pid;
    }

    void handle_frame(const uvc_frame_data* frame)
    {
        ++_stat_callbacks;
        if (!frame || !frame->data || frame->length == 0)
        {
            ++_stat_drop_empty;
            return;
        }
        _stat_last_length = frame->length;

        if (!parse_uvc_frame_payload(frame->data, frame->length, frame->width, frame->height, _incoming))
        {
            ++_stat_drop_parse;
            return;
        }

        if (_incoming.has_metadata && _incoming.shutter_state == 1)
        {
            ++_stat_drop_shutter;
            return;
        }

        _incoming.payload.assign(frame->data, frame->data + frame->length);
        ++_stat_accepted;
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_streaming)
        {
            return;
        }
        std::swap(_incoming, _latest_raw);
        ++_raw_gen;
        _has_raw = true;
        _frame_width = _latest_raw.width;
        _frame_height = _latest_raw.image_height;
        _frame_no = _latest_raw.frame_no;
        _center_temp_kelvin = get_center_temperature_kelvin(_latest_raw);
        sample_minmax_temperature_kelvin(_latest_raw, &_max_temp_kelvin,
                                         &_min_temp_kelvin, &_max_px, &_max_py,
                                         &_min_px, &_min_py);
        publish_global_temps_locked();
    }

    bool ensure_sdk_locked()
    {
        if (_sdk_initialized)
        {
            return true;
        }

        /* Do not hold _mutex across IRtek USB calls: set_stream_callback may
         * deliver the first frame on another thread, and handle_frame needs it. */
        if (irtek_uvc_dl_open() != 0)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("dlopen libIRtekUVCSDK.so failed");
            LOGE("thermal_uvc: %s", _last_error.c_str());
            return false;
        }
        if (uvc_sdk_init() != UVC_EC_OK)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("uvc_sdk_init failed");
            LOGE("thermal_uvc: %s", _last_error.c_str());
            return false;
        }

        uvc_enable_log(false);
        if (uvc_set_hotplug_callback(&ThermalUvcProvider::on_uvc_found) != UVC_EC_OK)
        {
            LOGW("thermal_uvc: uvc_set_hotplug_callback failed, falling back to enumerate");
            _hotplug_registered = false;
        }
        else
        {
            _hotplug_registered = true;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        _sdk_initialized = true;
        return true;
    }

    void ensure_worker_locked()
    {
        if (_worker.joinable())
        {
            return;
        }
        {
            HotplugLock lock(&_hotplug_mu);
            _worker_running = true;
        }
        _worker = std::thread(&ThermalUvcProvider::worker_loop, this);
    }

    void unregister_hotplug()
    {
        if (_hotplug_registered)
        {
            uvc_set_hotplug_callback(nullptr);
            _hotplug_registered = false;
        }
    }

    void cleanup_sdk()
    {
        unregister_hotplug();
        _open_settle = false;
        _open_settle_until_us = 0;
        if (_sdk_initialized)
        {
            uvc_sdk_cleanup();
            std::lock_guard<std::mutex> lock(_mutex);
            _sdk_initialized = false;
        }
    }

    bool stop_requested() const
    {
        return _stopping.load(std::memory_order_acquire)
            || g_system_status.exit_flag != 0;
    }

    void request_open()
    {
        HotplugLock lock(&_hotplug_mu);
        if (!_worker_running)
        {
            return;
        }
        _open_requested = true;
        pthread_cond_signal(&_hotplug_cv);
    }

    static struct timespec mono_deadline_after_ms(int delay_ms)
    {
        struct timespec ts {};

        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (delay_ms > 0)
        {
            ts.tv_sec += delay_ms / 1000;
            ts.tv_nsec += static_cast<long>(delay_ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L)
            {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
        }
        return ts;
    }

    /* Interruptible delay using CLOCK_MONOTONIC. Caller must NOT hold _mutex. */
    void wait_ready_delay_ms(int delay_ms)
    {
        const struct timespec ts = mono_deadline_after_ms(delay_ms);
        HotplugLock lock(&_hotplug_mu);
        while (_worker_running && !stop_requested())
        {
            const int rc = pthread_cond_timedwait(&_hotplug_cv, &_hotplug_mu, &ts);
            if (rc == ETIMEDOUT)
            {
                return;
            }
        }
    }

    void note_usb_activity()
    {
        _usb_activity_us.store(time_mono_us(), std::memory_order_relaxed);
        _usb_activity_valid.store(true, std::memory_order_release);
    }

    void note_frame_callback()
    {
        note_usb_activity();
        _stall_reopens.store(0, std::memory_order_relaxed);
    }

    void clear_usb_activity()
    {
        _usb_activity_valid.store(false, std::memory_order_release);
    }

    /* Caller holds _hotplug_mu. Wakes on an open request, queued event, stop, or 500ms. */
    void wait_hotplug_locked()
    {
        const struct timespec ts = mono_deadline_after_ms(kHotplugPollMs);
        while (_worker_running && !_open_requested && _hotplug_queue.empty())
        {
            const int rc = pthread_cond_timedwait(&_hotplug_cv, &_hotplug_mu, &ts);
            if (rc == ETIMEDOUT)
            {
                return;
            }
        }
    }

    void queue_hotplug(const uvc_device* device, bool found)
    {
        HotplugEvent event {};
        event.found = found;
        if (device)
        {
            event.device = *device;
        }

        {
            HotplugLock lock(&_hotplug_mu);
            if (!_worker_running)
            {
                return;
            }
            if (_hotplug_queue.size() >= kHotplugQueueMax)
            {
                auto drop = _hotplug_queue.begin();
                for (auto it = _hotplug_queue.begin(); it != _hotplug_queue.end(); ++it)
                {
                    if (it->found)
                    {
                        drop = it;
                        break;
                    }
                }
                LOGW("thermal_uvc: hotplug queue full, dropping %s",
                     drop->found ? "arrive" : "remove");
                _hotplug_queue.erase(drop);
            }
            _hotplug_queue.push_back(event);
            pthread_cond_signal(&_hotplug_cv);
        }
        LOGI("thermal_uvc: hotplug %s vid=0x%04x pid=0x%04x path=%s",
             found ? "arrive" : "remove",
             event.device.vid, event.device.pid,
             format_device_path(event.device).c_str());
    }

    void worker_loop()
    {
        while (true)
        {
            HotplugEvent event {};
            bool have_event = false;
            bool do_open = false;
            {
                HotplugLock lock(&_hotplug_mu);
                wait_hotplug_locked();
                if (!_worker_running)
                {
                    _hotplug_queue.clear();
                    _open_requested = false;
                    break;
                }
                if (!_hotplug_queue.empty())
                {
                    event = _hotplug_queue.front();
                    _hotplug_queue.pop_front();
                    have_event = true;
                }
                else if (_open_requested)
                {
                    _open_requested = false;
                    do_open = true;
                }
            }

            if (stop_requested())
            {
                continue;
            }

            std::lock_guard<std::mutex> life(_lifecycle_mutex);
            if (!_sdk_initialized || stop_requested())
            {
                continue;
            }
            if (have_event)
            {
                handle_hotplug_event(event);
            }
            else if (do_open)
            {
                try_open_from_list();
            }
            else
            {
                reopen_if_callbacks_stalled();
            }
        }
    }

    void reopen_if_callbacks_stalled()
    {
        bool streaming = false;
        uvc_device current {};
        {
            std::lock_guard<std::mutex> lock(_mutex);
            streaming = _streaming;
            current = _current_device;
        }
        if (!streaming)
        {
            return;
        }

        const bool valid = _usb_activity_valid.load(std::memory_order_acquire);
        const uint64_t last = _usb_activity_us.load(std::memory_order_relaxed);
        const uint64_t now = time_mono_us();
        const int reopens = _stall_reopens.load(std::memory_order_relaxed);
        if (!usb_callbacks_stalled(valid, last, now, stream_stall_limit_us(reopens)))
        {
            return;
        }
        _stall_reopens.store(reopens + 1, std::memory_order_relaxed);

        LOGW("thermal_uvc: no UVC callbacks for %u ms, reopening session path=%s",
             static_cast<unsigned>((now - last) / 1000ULL),
             format_device_path(current).c_str());
        close_session();
        try_open_from_list();
    }

    void handle_hotplug_event(const HotplugEvent& event)
    {
        bool logged_in = false;
        uvc_device current {};
        {
            std::lock_guard<std::mutex> lock(_mutex);
            logged_in = _logged_in;
            current = _current_device;
        }

        if (event.found)
        {
            /* Path is the bus/port id. Re-enumeration keeps it and changes the
             * usbfs device number, so path equality is not a live node. A
             * remove queued ahead of this arrive already logged out. An arrive
             * alone keeps the session only while frame callbacks are still
             * moving; a stalled session is the deleted-node case. */
            const bool same = logged_in && same_device(current, event.device);
            const uint64_t now = time_mono_us();
            const bool stalled = usb_callbacks_stalled(
                _usb_activity_valid.load(std::memory_order_acquire),
                _usb_activity_us.load(std::memory_order_relaxed),
                now, kStreamStallUs);
            if (same && !stalled)
            {
                LOGI("thermal_uvc: hotplug arrive for current session, keeping it");
                return;
            }
            if (logged_in)
            {
                LOGI("%s", same
                              ? "thermal_uvc: reopening stalled session on same path"
                              : "thermal_uvc: switching UVC session");
                close_session();
            }
            const unsigned settle_ms = settle_remaining_ms();
            if (settle_ms > 0)
            {
                LOGI("thermal_uvc: hotplug arrive during settle, %u ms left", settle_ms);
                return;
            }
            if (!open_session(event.device))
            {
                LOGW("thermal_uvc: hotplug open failed");
            }
            return;
        }

        if (!logged_in)
        {
            return;
        }
        if (event.device.path[0] != 0 && !same_device(current, event.device))
        {
            return;
        }
        LOGI("thermal_uvc: closing UVC session after unplug");
        close_session();
    }

    void try_open_from_list()
    {
        if (stop_requested())
        {
            return;
        }
        bool streaming = false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            streaming = _streaming;
        }
        if (streaming)
        {
            return;
        }
        const unsigned settle_ms = settle_remaining_ms();
        if (settle_ms > 0)
        {
            LOGI("thermal_uvc: settle %u ms before next login", settle_ms);
            return;
        }

        uvc_device devices[8] {};
        USHORT device_count = 0;
        if (uvc_get_uvc_list(devices, static_cast<USHORT>(sizeof(devices) / sizeof(devices[0])), &device_count) != UVC_EC_OK
            || device_count == 0)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("waiting for UVC device");
            LOGI("thermal_uvc: no UVC devices found, waiting for hotplug");
            return;
        }

        LOGI("thermal_uvc: found %u device(s), first vid=0x%04x pid=0x%04x path=%s",
             device_count, devices[0].vid, devices[0].pid,
             format_device_path(devices[0]).c_str());
        if (!open_session(devices[0]))
        {
            const unsigned wait_ms = settle_remaining_ms();
            if (wait_ms > 0)
            {
                LOGW("thermal_uvc: enumerate open failed, settle %u ms", wait_ms);
            }
            else
            {
                LOGW("thermal_uvc: enumerate open failed, waiting for hotplug");
            }
        }
    }

    /* Caller holds _lifecycle_mutex. 0 means the next login may proceed. */
    unsigned settle_remaining_ms()
    {
        if (!_open_settle)
        {
            return 0;
        }
        const uint64_t now_us = time_mono_us();
        if (now_us >= _open_settle_until_us)
        {
            _open_settle = false;
            return 0;
        }
        return static_cast<unsigned>((_open_settle_until_us - now_us) / 1000ULL);
    }

    void arm_open_settle()
    {
        _open_settle = true;
        _open_settle_until_us = time_mono_us() + kOpenSettleUs;
        LOGI("thermal_uvc: settle %u ms before next login",
             static_cast<unsigned>(kOpenSettleUs / 1000ULL));
    }

    /* Runs without holding _mutex so USB control timeouts never block
     * video_process or HTTP readers. Caller holds _lifecycle_mutex. */
    bool wait_for_device_ready(HANDLE handle)
    {
        int slow_timeouts = 0;

        for (int attempt = 1; attempt <= kDeviceReadyAttempts; ++attempt)
        {
            if (stop_requested())
            {
                return false;
            }
            bool slow_timeout = false;
            if (load_device_configuration_outside_lock(handle, &slow_timeout))
            {
                if (attempt > 1)
                {
                    LOGI("thermal_uvc: device controls ready after %d attempt(s)", attempt);
                }
                return true;
            }
            if (stop_requested())
            {
                return false;
            }
            if (slow_timeout && ++slow_timeouts >= kSlowControlMaxAttempts)
            {
                LOGW("thermal_uvc: aborting readiness probe after %d slow control timeout(s)",
                     slow_timeouts);
                return false;
            }
            if (attempt < kDeviceReadyAttempts)
            {
                LOGW("thermal_uvc: device controls not ready (attempt %d/%d), waiting %dms",
                     attempt, kDeviceReadyAttempts, kDeviceReadyDelayMs);
                wait_ready_delay_ms(kDeviceReadyDelayMs);
                std::lock_guard<std::mutex> lock(_mutex);
                if (stop_requested() || !_logged_in || _handle != handle)
                {
                    return false;
                }
            }
        }
        return false;
    }

    bool open_session(const uvc_device& device)
    {
        if (stop_requested())
        {
            return false;
        }
        close_session();
        if (stop_requested())
        {
            return false;
        }

        uvc_device target = device;
        HANDLE handle = nullptr;
        INT32 login_rc = UVC_EC_FAIL;
        if (target.path[0] != 0)
        {
            login_rc = timed_uvc_call("uvc_login_by_path", [&] {
                return uvc_login_by_path(target.path, sizeof(target.path), &handle);
            });
        }
        if (login_rc != UVC_EC_OK && !stop_requested())
        {
            login_rc = timed_uvc_call("uvc_login", [&] {
                return uvc_login(target.vid, target.pid, &handle);
            });
        }
        if (login_rc != UVC_EC_OK)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("UVC login failed");
            LOGE("thermal_uvc: %s", _last_error.c_str());
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _handle = handle;
            _logged_in = true;
            _current_device = device;
        }
        const bool device_ready = wait_for_device_ready(handle);
        const bool aborted = stop_requested();
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (device_ready && !aborted)
            {
                /* net_app config is the SSOT: push it onto the fresh session. */
                apply_thermal_settings_locked();
                apply_image_settings_locked();
            }
            else if (!aborted)
            {
                set_last_error_locked("UVC device controls not ready after hotplug");
                LOGW("thermal_uvc: %s — deferring stream start", _last_error.c_str());
            }
        }
        if (aborted)
        {
            LOGI("thermal_uvc: open_session aborted by stop request");
            close_session();
            return false;
        }
        if (!device_ready)
        {
            /* Drop the half-ready login. Settle starts after logout returns,
             * so the module gets quiet time before the next login. */
            close_session();
            arm_open_settle();
            return false;
        }

        if (stop_requested())
        {
            LOGI("thermal_uvc: open_session aborted before frame list");
            close_session();
            return false;
        }

        uvc_frame_info frames[16] {};
        USHORT frame_count = 0;
        if (uvc_get_frame_list(handle, frames, static_cast<USHORT>(sizeof(frames) / sizeof(frames[0])), &frame_count) != UVC_EC_OK
            || frame_count == 0)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("UVC frame list is empty");
            LOGE("thermal_uvc: %s", _last_error.c_str());
            close_session();
            return false;
        }

        if (stop_requested())
        {
            LOGI("thermal_uvc: open_session aborted before stream start");
            close_session();
            return false;
        }

        for (USHORT i = 0; i < frame_count; ++i)
        {
            LOGI("thermal_uvc: frame[%u] %ux%u iface=%u alt=%u idx=%u fmt=%u %s",
                 i, frames[i].width, frames[i].height, frames[i].interface_num,
                 frames[i].alt_setting, frames[i].frame_index, frames[i].format_index,
                 reinterpret_cast<const char*>(frames[i].format));
        }

        uvc_frame_info selected = select_best_frame(frames, frame_count);
        LOGI("thermal_uvc: starting stream %ux%u frame_index=%u format_index=%u",
             selected.width, selected.height, selected.frame_index, selected.format_index);
        INT32 stream_rc = uvc_set_stream_callback(handle, &selected, &ThermalUvcProvider::on_frame_received);
        if (stream_rc != UVC_EC_OK)
        {
            for (USHORT i = 0; i < frame_count && stream_rc != UVC_EC_OK && !stop_requested(); ++i)
            {
                if (frames[i].frame_index == selected.frame_index
                    && frames[i].format_index == selected.format_index
                    && frames[i].interface_num == selected.interface_num)
                {
                    continue;
                }
                LOGW("thermal_uvc: retry stream on frame[%u] %ux%u",
                     i, frames[i].width, frames[i].height);
                selected = frames[i];
                stream_rc = uvc_set_stream_callback(handle, &selected, &ThermalUvcProvider::on_frame_received);
            }
        }
        if (stream_rc != UVC_EC_OK)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            set_last_error_locked("failed to start UVC stream");
            LOGE("thermal_uvc: %s (rc=%d)", _last_error.c_str(), static_cast<int>(stream_rc));
            close_session();
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _handle = handle;
            _selected_frame = selected;
            /* Anchor the stall clock before _streaming is visible. */
            note_usb_activity();
            _streaming = true;
            clear_last_error_locked();
        }
        if (stop_requested())
        {
            LOGI("thermal_uvc: open_session aborted after stream start");
            close_session();
            return false;
        }
        {
            UvcParsedFrame pending;
            std::lock_guard<std::mutex> render(_render_mutex);
            apply_isp_outside_lock(pending);
        }
        LOGI("thermal_uvc: streaming started %ux%u frame_index=%u",
             selected.width, selected.height, selected.frame_index);
        return true;
    }

    void close_session()
    {
        HANDLE handle = nullptr;
        bool streaming = false;
        bool logged_in = false;
        uvc_frame_info selected {};
        {
            std::lock_guard<std::mutex> lock(_mutex);
            handle = _handle;
            streaming = _streaming;
            logged_in = _logged_in;
            selected = _selected_frame;
            _streaming = false;
        }

        if (streaming && handle)
        {
            uvc_set_stream_callback(handle, &selected, nullptr);
        }
        if (logged_in)
        {
            timed_uvc_call("uvc_logout", [&] {
                return uvc_logout(&handle);
            });
        }

        std::lock_guard<std::mutex> lock(_mutex);
        reset_session_state_locked();
    }

    void reset_session_state_locked()
    {
        _isp_dirty = false;
        _handle = nullptr;
        _logged_in = false;
        _streaming = false;
        clear_usb_activity();
        _has_raw = false;
        _lens_info_loaded = false;
        _thermal_params_loaded = false;
        _range_loaded = false;
        _image_params_loaded = false;
        _frame_width = 0;
        _frame_height = 0;
        _frame_no = 0;
        _range_id = 0;
        _current_device = {};
        _selected_frame = {};
        std::memset(&_lens_info, 0, sizeof(_lens_info));
        std::memset(&_thermal_params, 0, sizeof(_thermal_params));
        std::memset(&_image_params, 0, sizeof(_image_params));
        _preview_bgr.clear();
        _incoming = {};
        _latest_raw = {};
        _raw_gen = 0;
        _preview_gen = 0;
        _max_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
        _min_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
        _center_temp_kelvin = std::numeric_limits<float>::quiet_NaN();
        _max_px = 0;
        _max_py = 0;
        _min_px = 0;
        _min_py = 0;
        publish_global_temps_locked();
    }

    void clear_last_error_locked()
    {
        _last_error.clear();
    }

    void set_last_error_locked(const std::string& message)
    {
        _last_error = message;
    }

    /* True when this attempt should stop: stop was requested, the control plane
     * answered, or this GET blocked long enough that the next GET would only
     * stack another timeout. */
    template <typename Fn>
    bool control_get_outside_lock(const char* name, Fn&& fn, bool* loaded,
                                  bool* slow_timeout)
    {
        if (stop_requested())
        {
            *loaded = false;
            return true;
        }
        unsigned elapsed_ms = 0;
        *loaded = timed_uvc_call(name, std::forward<Fn>(fn), &elapsed_ms) == UVC_EC_OK;
        const bool is_slow = !*loaded && elapsed_ms >= kSlowControlMs;
        if (is_slow && slow_timeout)
        {
            *slow_timeout = true;
        }
        return *loaded || is_slow || stop_requested();
    }

    bool load_device_configuration_outside_lock(HANDLE handle, bool* slow_timeout_out)
    {
        uvc_lens_info lens_info {};
        uvc_thermal_params thermal_params {};
        uvc_image_params image_params {};
        USHORT range_id = 0;
        bool lens_loaded = false;
        bool thermal_loaded = false;
        bool range_loaded = false;
        bool image_loaded = false;
        bool slow_timeout = false;

        auto commit = [&] {
            if (slow_timeout_out)
            {
                *slow_timeout_out = slow_timeout;
            }
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || _handle != handle)
            {
                return;
            }
            _lens_info = lens_info;
            _lens_info_loaded = lens_loaded;
            _thermal_params = thermal_params;
            _thermal_params_loaded = thermal_loaded;
            _range_id = range_id;
            _range_loaded = range_loaded;
            _image_params = image_params;
            _image_params_loaded = image_loaded;
        };

        if (control_get_outside_lock("uvc_get_lens_info", [&] {
                return uvc_get_lens_info(handle, &lens_info);
            }, &lens_loaded, &slow_timeout))
        {
            if (lens_loaded)
            {
                /* This UVC module reports lens ranges in Celsius; the frame LUT
                 * and the Volga wire contract both run in Kelvin. */
                for (USHORT i = 0; i < lens_info.ranges_count && i < THERMAL_LENS_MAX_RANGES; ++i)
                {
                    lens_info.range_map[i].range.min += 273.15f;
                    lens_info.range_map[i].range.max += 273.15f;
                }
            }
            commit();
            return lens_loaded;
        }

        if (control_get_outside_lock("uvc_get_thermal_params", [&] {
                return uvc_get_thermal_params(handle, &thermal_params);
            }, &thermal_loaded, &slow_timeout))
        {
            commit();
            return thermal_loaded;
        }

        if (control_get_outside_lock("uvc_get_thermal_range", [&] {
                return uvc_get_thermal_range(handle, &range_id);
            }, &range_loaded, &slow_timeout))
        {
            commit();
            return range_loaded;
        }

        control_get_outside_lock("uvc_get_image_params", [&] {
            return uvc_get_image_params(handle, &image_params);
        }, &image_loaded, &slow_timeout);
        commit();
        return lens_loaded || thermal_loaded || range_loaded || image_loaded;
    }

    /* Palette, color distribution and gain live on the UVC handle.
     * Gain is AD; config stays in Kelvin and is converted with this frame's LUT.
     * Super-resolution would double the preview, so it stays off. */
    void apply_isp_outside_lock(const UvcParsedFrame& parsed)
    {
        if (stop_requested())
        {
            return;
        }
        HANDLE handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_isp_dirty || !_logged_in || !_handle)
            {
                return;
            }
            _isp_dirty = false;
            handle = _handle;
        }

        const thermal_settings_t& cfg = g_config.thermal;
        bool retry = false;
        const uvc_enum_color_dist_type dist = color_dist_from_config(cfg.color_dist);
        if (uvc_set_thermal_color_dist(handle, &dist) != UVC_EC_OK)
        {
            LOGW("thermal_uvc: uvc_set_thermal_color_dist failed");
            retry = true;
        }
        if (stop_requested())
        {
            return;
        }

        const uvc_palette pal = palette_from_config(cfg);
        if (uvc_set_thermal_palette(handle, &pal) != UVC_EC_OK)
        {
            LOGW("thermal_uvc: uvc_set_thermal_palette failed");
            retry = true;
        }
        if (stop_requested())
        {
            return;
        }

        uvc_enum_sr_mode sr = uvc_enum_sr_mode::NONE;
        if (uvc_get_thermal_sr(handle, &sr) == UVC_EC_OK && sr != uvc_enum_sr_mode::NONE)
        {
            if (stop_requested())
            {
                return;
            }
            const uvc_enum_sr_mode none = uvc_enum_sr_mode::NONE;
            if (uvc_set_thermal_sr(handle, &none) != UVC_EC_OK)
            {
                LOGW("thermal_uvc: uvc_set_thermal_sr(NONE) failed");
            }
        }
        if (stop_requested())
        {
            return;
        }

        uvc_thermal_gain gain {};
        if (!parsed.has_lut)
        {
            retry = true;
        }
        else if (!thermal_gain_from_frame(cfg, parsed, &gain)
                 || uvc_set_thermal_gain(handle, &gain) != UVC_EC_OK)
        {
            LOGW("thermal_uvc: uvc_set_thermal_gain failed");
            retry = true;
        }

        if (retry)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _isp_dirty = true;
        }
    }

    bool render_thermal_image(const UvcParsedFrame& parsed, std::vector<uint8_t>& bgr)
    {
        push_device_calls_outside_lock();
        apply_isp_outside_lock(parsed);

        HANDLE handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || !_handle)
            {
                return false;
            }
            handle = _handle;
        }
        const size_t frame_bytes = static_cast<size_t>(parsed.width) * parsed.height * 2U;
        if (parsed.payload.size() < frame_bytes || parsed.width == 0 || parsed.image_height <= 0
            || parsed.height <= parsed.image_height)
        {
            return false;
        }

        const size_t out_bytes = static_cast<size_t>(parsed.width) * parsed.image_height * 3U;
        if (out_bytes > static_cast<size_t>(UINT32_MAX) || parsed.payload.size() > UINT32_MAX)
        {
            return false;
        }

        bgr.resize(out_bytes);
        uvc_frame_data src {};
        src.data = const_cast<BYTE*>(parsed.payload.data());
        src.length = static_cast<UINT32>(parsed.payload.size());
        src.width = parsed.width;
        src.height = parsed.height;

        uvc_frame_data image {};
        image.data = bgr.data();
        image.length = static_cast<UINT32>(out_bytes);
        image.width = parsed.width;
        image.height = parsed.image_height;

        const uvc_enum_color_space_type color = uvc_enum_color_space_type::BGR;
        uvc_thermal_image_info info {};
        info.size = sizeof(info);
        if (uvc_get_thermal_image_from_frame(handle, &src, &color, &image, &info) != UVC_EC_OK
            || image.length < out_bytes)
        {
            LOGW("thermal_uvc: uvc_get_thermal_image_from_frame failed");
            return false;
        }
        return true;
    }

    /* g_config.thermal -> runtime state + device. Hardware consumption is best-effort. */
    void apply_thermal_settings_locked()
    {
        const thermal_settings_t& cfg = g_config.thermal;

        _thermal_params.emissivity = cfg.emissivity;
        _thermal_params.distance = cfg.distance;
        _thermal_params.refl_temp = cfg.refl_temp;
        _thermal_params.atm_temp = cfg.atm_temp;
        _thermal_params.rel_humidity = cfg.rel_humidity;
        _thermal_params_loaded = true;
        _range_id = static_cast<USHORT>(cfg.range_id > 0 ? cfg.range_id : 1);
        _range_loaded = true;
        _isp_dirty = true;
        _device_push_pending = true;
        ++_isp_gen;

        /* Normalize against the lens id space (1-based): a stale/unknown id
         * falls back to the first range so the device range stays usable. */
        if (_lens_info_loaded)
        {
            bool found = false;
            for (USHORT i = 0; i < _lens_info.ranges_count && i < THERMAL_LENS_MAX_RANGES; ++i)
            {
                if (_lens_info.range_map[i].id == _range_id)
                {
                    found = true;
                    break;
                }
            }
            if (!found && _lens_info.ranges_count > 0)
            {
                LOGW("thermal_uvc: range_id %u not in lens range_map, fallback to %u",
                     _range_id, _lens_info.range_map[0].id);
                _range_id = _lens_info.range_map[0].id;
            }
        }

    }

    /*
     * Holly video thread: USB calls run on the capture path, never on the
     * HTTP thread, and never while _mutex is held.
     */
    void push_device_calls_outside_lock()
    {
        if (stop_requested())
        {
            return;
        }
        HANDLE handle = nullptr;
        uvc_thermal_params thermal {};
        uvc_image_params image {};
        bool image_loaded = false;
        USHORT range_id = 1;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_device_push_pending || !_logged_in || !_handle)
            {
                return;
            }
            _device_push_pending = false;
            handle = _handle;
            thermal = _thermal_params;
            image = _image_params;
            image_loaded = _image_params_loaded;
            range_id = _range_id;
        }

        /* Get failed: still set. Same value: skip the slow USB write. */
        auto device_matches = [](int get_rc, bool equal) {
            return get_rc == UVC_EC_OK && equal;
        };
        const thermal_settings_t& cfg = g_config.thermal;
        const uvc_enum_shutter_mode mode = cfg.shutter_mode == NET_SHUTTER_MANUAL
            ? uvc_enum_shutter_mode::MANUAL
            : uvc_enum_shutter_mode::AUTOMATIC;
        const USHORT minutes = static_cast<USHORT>(
            cfg.shutter_interval_min > 0 ? cfg.shutter_interval_min : 1);
        uvc_enum_shutter_mode cur_mode {};
        USHORT cur_minutes = 0;
        USHORT cur_range = 0;
        uvc_thermal_params cur_thermal {};
        uvc_image_params cur_image {};
        int rc = 0;

        rc = uvc_get_thermal_shutter_mode(handle, &cur_mode);
        if (stop_requested())
            return;
        if (!device_matches(rc, cur_mode == mode) &&
            uvc_set_thermal_shutter_mode(handle, &mode) != UVC_EC_OK)
            LOGW("thermal_uvc: uvc_set_thermal_shutter_mode failed");
        if (stop_requested())
            return;

        rc = uvc_get_thermal_shutter_time(handle, &cur_minutes);
        if (stop_requested())
            return;
        if (!device_matches(rc, cur_minutes == minutes) &&
            uvc_set_thermal_shutter_time(handle, &minutes) != UVC_EC_OK)
            LOGW("thermal_uvc: uvc_set_thermal_shutter_time failed");
        if (stop_requested())
            return;

        rc = uvc_get_thermal_range(handle, &cur_range);
        if (stop_requested())
            return;
        if (!device_matches(rc, cur_range == range_id) &&
            uvc_set_thermal_range(handle, &range_id) != UVC_EC_OK)
            LOGW("thermal_uvc: uvc_set_thermal_range failed");
        if (stop_requested())
            return;

        rc = uvc_get_thermal_params(handle, &cur_thermal);
        if (stop_requested())
            return;
        if (!device_matches(rc, cur_thermal.emissivity == thermal.emissivity &&
                                    cur_thermal.distance == thermal.distance &&
                                    cur_thermal.refl_temp == thermal.refl_temp &&
                                    cur_thermal.atm_temp == thermal.atm_temp &&
                                    cur_thermal.rel_humidity == thermal.rel_humidity) &&
            uvc_set_thermal_params(handle, &thermal) != UVC_EC_OK)
            LOGW("thermal_uvc: uvc_set_thermal_params failed (kept in software path)");
        if (stop_requested())
            return;

        if (image_loaded)
        {
            rc = uvc_get_image_params(handle, &cur_image);
            if (stop_requested())
                return;
            if (!device_matches(rc, cur_image.contrast == image.contrast &&
                                        cur_image.brightness == image.brightness &&
                                        cur_image.dde_enable == image.dde_enable &&
                                        cur_image.dde_value == image.dde_value) &&
                uvc_set_image_params(handle, &image) != UVC_EC_OK)
                LOGW("thermal_uvc: uvc_set_image_params failed");
        }
    }

    /* g_config.image -> runtime state + device; flip/rotation stay in software. */
    void apply_image_settings_locked()
    {
        const image_settings_t& cfg = g_config.image;

        _image_params.contrast = static_cast<USHORT>(cfg.contrast);
        _image_params.brightness = static_cast<USHORT>(cfg.brightness);
        _image_params.dde_enable = cfg.dde_enable ? 1 : 0;
        _image_params.dde_value = static_cast<USHORT>(cfg.dde_value);
        _image_params_loaded = true;
        _isp_dirty = true;
        _device_push_pending = true;

        if (_flip_mode != cfg.flip_mode || _rotation != cfg.rotation)
        {
            _flip_mode = cfg.flip_mode;
            _rotation = cfg.rotation;
            ++_transform_gen;
        }

    }

public:
    int apply_thermal_settings()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        apply_thermal_settings_locked();
        return 0;
    }

    int apply_image_settings()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        apply_image_settings_locked();
        return 0;
    }

    int calibrate()
    {
        if (stop_requested())
        {
            return -1;
        }
        std::lock_guard<std::mutex> life(_lifecycle_mutex);
        if (stop_requested())
        {
            return -1;
        }
        HANDLE handle = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || !_handle)
            {
                return -1;
            }
            handle = _handle;
        }
        return uvc_thermal_calibrate(handle) == UVC_EC_OK ? 0 : -1;
    }

    int get_lens_info(thermal_lens_info_t* info)
    {
        if (!info)
        {
            return -1;
        }

        std::lock_guard<std::mutex> lock(_mutex);
        if (!_logged_in || !_lens_info_loaded)
        {
            return -1;
        }

        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->name, _lens_info.name, sizeof(info->name) - 1);
        std::memcpy(info->band, _lens_info.band, sizeof(info->band) - 1);
        info->focal = _lens_info.focal;
        info->vfov = _lens_info.vfov;
        info->hfov = _lens_info.hfov;
        const int count = _lens_info.ranges_count < THERMAL_LENS_MAX_RANGES
            ? _lens_info.ranges_count
            : THERMAL_LENS_MAX_RANGES;
        for (int i = 0; i < count; ++i)
        {
            info->range_map[i].id = _lens_info.range_map[i].id;
            info->range_map[i].min = _lens_info.range_map[i].range.min;
            info->range_map[i].max = _lens_info.range_map[i].range.max;
        }
        info->ranges_count = count;
        return 0;
    }

    int get_preset_palettes(thermal_preset_palette_t* out, int max_count, int* out_count)
    {
        if (!out || max_count <= 0 || !out_count || stop_requested())
        {
            return -1;
        }

        HANDLE handle = nullptr;
        std::lock_guard<std::mutex> life(_lifecycle_mutex);
        if (stop_requested())
        {
            return -1;
        }
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || !_handle)
            {
                return -1;
            }
            handle = _handle;
        }

        std::lock_guard<std::mutex> render(_render_mutex);
        if (stop_requested())
        {
            return -1;
        }
        std::vector<uvc_preset_palette> buf(static_cast<size_t>(max_count));
        uvc_preset_palettes list {};
        list.count = static_cast<UINT32>(max_count);
        list.palettes = buf.data();
        if (uvc_get_thermal_preset_palettes(handle, &list) != UVC_EC_OK || list.count == 0)
        {
            return -1;
        }

        int count = static_cast<int>(list.count);
        if (count > max_count)
        {
            count = max_count;
        }
        for (int i = 0; i < count; ++i)
        {
            out[i].ref_no = buf[static_cast<size_t>(i)].ref_no;
            std::memset(out[i].name, 0, sizeof(out[i].name));
            std::memcpy(out[i].name, buf[static_cast<size_t>(i)].name,
                        sizeof(out[i].name) - 1);
        }
        *out_count = count;
        return 0;
    }

    int get_preset_palette_colors(int ref_no, int* colors, int max_colors, int* color_count)
    {
        if (!colors || !color_count || max_colors < NET_MAX_PALETTE_COLORS || stop_requested())
        {
            return -1;
        }
        if (ref_no < 0 || ref_no > 255)
        {
            return -1;
        }

        HANDLE handle = nullptr;
        std::lock_guard<std::mutex> life(_lifecycle_mutex);
        if (stop_requested())
        {
            return -1;
        }
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || !_handle)
            {
                return -1;
            }
            handle = _handle;
        }

        std::lock_guard<std::mutex> render(_render_mutex);
        if (stop_requested())
        {
            return -1;
        }
        uvc_palette pal {};
        if (uvc_get_thermal_palette(handle, &pal) != UVC_EC_OK
            || static_cast<int>(pal.ref_no) != ref_no)
        {
            return -1;
        }

        bool any = false;
        for (int i = 0; i < NET_MAX_PALETTE_COLORS; ++i)
        {
            colors[i] = static_cast<int>((pal.colors[i] >> 8) & 0x00FFFFFFu);
            if (colors[i] != 0)
            {
                any = true;
            }
        }
        if (!any)
        {
            return -1;
        }
        *color_count = NET_MAX_PALETTE_COLORS;
        return 0;
    }

    int get_live_gain(float* min_k, float* max_k)
    {
        if (!min_k || !max_k || stop_requested())
        {
            return -1;
        }

        HANDLE handle = nullptr;
        std::vector<uint16_t> lut_ad;
        std::vector<float> lut_temp;
        std::lock_guard<std::mutex> life(_lifecycle_mutex);
        if (stop_requested())
        {
            return -1;
        }
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_logged_in || !_handle || !_latest_raw.has_lut)
            {
                return -1;
            }
            handle = _handle;
            lut_ad = _latest_raw.lut_ad;
            lut_temp = _latest_raw.lut_temp;
        }

        std::lock_guard<std::mutex> render(_render_mutex);
        if (stop_requested())
        {
            return -1;
        }
        uvc_thermal_gain gain {};
        if (uvc_get_thermal_gain(handle, &gain) != UVC_EC_OK || !(gain.min < gain.max))
        {
            return -1;
        }

        float lo = interpolate_temperature_kelvin(gain.min, lut_ad, lut_temp);
        float hi = interpolate_temperature_kelvin(gain.max, lut_ad, lut_temp);
        if (!std::isfinite(lo) || !std::isfinite(hi) || lo == hi)
        {
            return -1;
        }
        if (hi < lo)
        {
            const float swap = lo;
            lo = hi;
            hi = swap;
        }
        *min_k = lo;
        *max_k = hi;
        return 0;
    }

};
}

extern "C" int thermal_uvc_provider_start(void)
{
    return ThermalUvcProvider::instance().start();
}

extern "C" void thermal_uvc_provider_stop(void)
{
    ThermalUvcProvider::instance().stop();
}

extern "C" int thermal_uvc_provider_get_marker_max_temp(const char* marker_name, float* temp_celsius)
{
    return ThermalUvcProvider::instance().get_marker_max_temp(marker_name, temp_celsius);
}

extern "C" int thermal_uvc_provider_get_global_min_temp(float* temp_celsius)
{
    return ThermalUvcProvider::instance().get_global_min_temp(temp_celsius);
}

extern "C" int thermal_uvc_provider_ad_to_celsius(uint16_t ad, float* temp_celsius)
{
    return ThermalUvcProvider::instance().ad_to_celsius(ad, temp_celsius);
}

extern "C" int thermal_uvc_provider_copy_latest_raw(uint16_t* pixels, size_t capacity,
                                                   size_t* count, int* width,
                                                   int* height, unsigned int* frame_no)
{
    return ThermalUvcProvider::instance().copy_latest_raw(pixels, capacity, count,
                                                          width, height, frame_no);
}

extern "C" int thermal_uvc_provider_copy_preview_bgr(thermal_preview_frame_t* frame)
{
    return ThermalUvcProvider::instance().copy_preview_bgr(frame);
}

extern "C" int thermal_uvc_provider_get_native_size(int* width, int* height)
{
    return ThermalUvcProvider::instance().get_native_size(width, height);
}

extern "C" int thermal_uvc_provider_get_frame_stats(thermal_frame_stats_t* stats)
{
    return ThermalUvcProvider::instance().get_frame_stats(stats);
}

extern "C" int thermal_uvc_provider_apply_thermal_settings(void)
{
    return ThermalUvcProvider::instance().apply_thermal_settings();
}

extern "C" int thermal_uvc_provider_apply_image_settings(void)
{
    return ThermalUvcProvider::instance().apply_image_settings();
}

extern "C" int thermal_uvc_provider_calibrate(void)
{
    return ThermalUvcProvider::instance().calibrate();
}

extern "C" int thermal_uvc_provider_get_lens_info(thermal_lens_info_t* info)
{
    return ThermalUvcProvider::instance().get_lens_info(info);
}

extern "C" int thermal_uvc_provider_get_preset_palettes(thermal_preset_palette_t* out,
                                                       int max_count, int* out_count)
{
    return ThermalUvcProvider::instance().get_preset_palettes(out, max_count, out_count);
}

extern "C" int thermal_uvc_provider_get_preset_palette_colors(int ref_no, int* colors,
                                                             int max_colors, int* color_count)
{
    return ThermalUvcProvider::instance().get_preset_palette_colors(ref_no, colors, max_colors,
                                                                    color_count);
}

extern "C" int thermal_uvc_provider_get_live_gain(float* min_k, float* max_k)
{
    return ThermalUvcProvider::instance().get_live_gain(min_k, max_k);
}
