---
name: system-clocks
description: 规定 Parkia.Cube 里墙上时钟与单调时钟的分工。改报警冷却、no_repeat、检测周期、温度斜率、重试间隔、pthread 定时等待、NTP、RTC、settimeofday 或任何“隔多久”的逻辑时使用。时长用 CLOCK_MONOTONIC，日历时间用 CLOCK_REALTIME。
compatibility: 适用于本仓库各 app。时长读 time_mono_us()；日历时间读 time_now_us() / time_now_sec()。
---

# 两只时钟

墙上时钟和单调时钟回答的是两个问题。间隔用错时钟后，NTP、手动校时或 RTC 同步一阶跃，冷却会立刻结束，或者被拉长到墙上时钟重新追上旧时间；绑在墙上时钟上的绝对等待还会一直睡到旧的绝对时刻。

## 墙上时钟

`CLOCK_REALTIME`。`time_now_us()`、`time_now_sec()`、`gettimeofday()`、`time()` 读的是它，表示 1970-01-01 UTC 起的日历时间，再按 `TZ` 换成当地时间。

`time_set_epoch()`、`time_set_datetime()`、`rtc_sync_system_time()` 都通过 `settimeofday()` 阶跃改写它。向前跳读数变大，向后拨读数变小。用它的差作为“过了多久”是错的。

用在：现在几点、报警 `timestamp_us`、`data.json`、录像窗口、布防时段、文件名、日志里给人看的时间。

## 单调时钟

`CLOCK_MONOTONIC`。`time_mono_us()` 读的是它，表示本次开机以来经过的微秒。`settimeofday()` 改不到它。本设备不休眠，不要改用 `CLOCK_BOOTTIME` 或 `CLOCK_MONOTONIC_RAW`。

用在：冷却、`no_repeat_minutes`、重试间隔、检测周期、温度斜率的 Δt、`pthread_cond_timedwait`。

不用 `0` 表示“还没发生过”。开机第一秒的读数可以是 `0`，另用一个标志。

## 定时等待

条件变量的超时是绝对时间，并且必须和条件变量绑定的是同一只钟。默认的 `PTHREAD_COND_INITIALIZER` 绑的是墙上时钟。

```c
pthread_condattr_init(&attr);
pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
pthread_cond_init(&cond, &attr);

clock_gettime(CLOCK_MONOTONIC, &wake);
wake.tv_sec += seconds;
pthread_cond_timedwait(&cond, &lock, &wake);
```

`wake` 不要用 `time_now_us()` 来填。

## 对外时间戳

同一次采样可以同时记下两只钟。写进事件、RTP、sqlite、`data.json` 的 `timestamp_us` 用 `time_now_us()`。算 Δt 用同时记下的 `time_mono_us()`。不要把单调时钟的读数写给外部。
