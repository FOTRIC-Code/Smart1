#include "time_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timeb.h>
#include <windows.h>

uint64_t time_now_us(void)
{
	struct __timeb64 value;
	_ftime64_s(&value);
	return (uint64_t)value.time * 1000000ULL + value.millitm * 1000ULL;
}

time_t time_now_sec(void)
{
	return (time_t)(time_now_us() / 1000000ULL);
}

uint64_t time_mono_us(void)
{
	LARGE_INTEGER frequency;
	LARGE_INTEGER value;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&value);
	return (uint64_t)((value.QuadPart * 1000000ULL) / frequency.QuadPart);
}

time_t time_mono_sec(void)
{
	return (time_t)(time_mono_us() / 1000000ULL);
}

int time_format_local_sec(time_t sec, const char *fmt, char *buf, size_t size)
{
	struct tm value;
	size_t written;
	if (!fmt || !buf || size == 0 || localtime_s(&value, &sec) != 0)
		return -1;
	written = strftime(buf, size, fmt, &value);
	return written > 0 ? (int)written : -1;
}

int time_format_local_us(uint64_t us, const char *fmt, char *buf, size_t size)
{
	return time_format_local_sec((time_t)(us / 1000000ULL), fmt, buf, size);
}

int time_format_now(const char *fmt, char *buf, size_t size)
{
	return time_format_local_us(time_now_us(), fmt, buf, size);
}

unsigned time_millis_of_us(uint64_t us)
{
	return (unsigned)((us / 1000ULL) % 1000ULL);
}

void time_tz_set_utc(void)
{
	_putenv_s("TZ", "UTC");
	_tzset();
}

void time_tz_set(const char *human_tz)
{
	(void)human_tz;
}

void time_tz_apply(const char *human_tz)
{
	(void)human_tz;
}

int time_parse_datetime(const char *datetime, time_t *utc)
{
	struct tm value;
	int count;
	if (!datetime || !utc)
		return -1;
	memset(&value, 0, sizeof(value));
	value.tm_isdst = -1;
	count = sscanf(datetime, "%d-%d-%d %d:%d:%d", &value.tm_year, &value.tm_mon,
		&value.tm_mday, &value.tm_hour, &value.tm_min, &value.tm_sec);
	if (count != 6)
		return -1;
	value.tm_year -= 1900;
	value.tm_mon -= 1;
	*utc = mktime(&value);
	return *utc == (time_t)-1 ? -1 : 0;
}

int time_parse_hms(const char *hms, int allow_24_end, int *out_seconds)
{
	int hour;
	int minute;
	int second;
	char trailing;
	if (!hms || !out_seconds || sscanf(hms, "%d:%d:%d%c", &hour, &minute, &second, &trailing) != 3)
		return -1;
	if (minute < 0 || minute > 59 || second < 0 || second > 59 || hour < 0 ||
	    hour > 24 || (hour == 24 && (!allow_24_end || minute != 0 || second != 0)))
		return -1;
	*out_seconds = hour * 3600 + minute * 60 + second;
	return 0;
}

int time_seconds_since_midnight(const struct tm *local_tm)
{
	return local_tm ? local_tm->tm_hour * 3600 + local_tm->tm_min * 60 + local_tm->tm_sec : -1;
}

int time_set_epoch(time_t utc)
{
	(void)utc;
	return -1;
}

int time_set_datetime(const char *datetime, time_t *utc)
{
	(void)datetime;
	(void)utc;
	return -1;
}
