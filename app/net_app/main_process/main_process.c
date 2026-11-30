#include "main_process.h"

#include "alarm_transfer.h"
#include "alarm_worker.h"
#include "main_process_tasks.h"
#include "libs/log/log.h"
#include "libs/network/network_manager.h"
#include "libs/time/time_util.h"
#include "net_common/net_common.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define IP_REFRESH_INTERVAL_SEC 10
#define TASK_LOOP_NS (100L * 1000L * 1000L)
#define ALARM_IFACE_USB "usb0"

/* Alarm identity uses the Wi-Fi address. The USB gadget address is only
 * used when wlan0 has no IPv4 (cable-only or not associated yet).
 */
static const char *iface_ipv4(const network_state_t *state, const char *name)
{
	int i;

	if (!state || !name)
		return NULL;
	for (i = 0; i < state->iface_count; i++) {
		if (strcmp(state->ifaces[i].name, name) != 0)
			continue;
		if (state->ifaces[i].ip[0])
			return state->ifaces[i].ip;
	}
	return NULL;
}

static const char *pick_alarm_ip(const network_state_t *state)
{
	const char *ip;

	ip = iface_ipv4(state, NETWORK_IFACE_WLAN);
	if (ip)
		return ip;
	return iface_ipv4(state, ALARM_IFACE_USB);
}

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_task_cond = PTHREAD_COND_INITIALIZER;
static unsigned s_pending;
static time_t s_last_ntp;
static time_t s_last_ip_refresh;
static int s_inited;
static pthread_t s_task_thread;
static int s_task_thread_started;

static void apply_dev_info(void)
{
	net_alarm_device_info_t next;
	network_state_t state;
	const char *ip;
	int port;

	memset(&next, 0, sizeof(next));
	snprintf(next.ip, sizeof(next.ip), "%s", g_dev_info.ip);
	if (network_read_state(&state) == 0) {
		ip = pick_alarm_ip(&state);
		if (ip)
			snprintf(next.ip, sizeof(next.ip), "%s", ip);
	}
	port = g_config.port_info.http_port_no;
	if (port <= 0 || port > 65535)
		port = NET_DEFAULT_HTTP_PORT;
	next.port_no = (uint16_t)port;
	next.channel_id = NET_ALARM_CHANNEL_ID;
	if (memcmp(&g_dev_info, &next, sizeof(next)) == 0)
		return;
	g_dev_info = next;
}

static void refresh_ip(void)
{
	network_state_t state;
	const char *ip;

	if (network_read_state(&state) != 0)
		return;
	ip = pick_alarm_ip(&state);
	if (!ip || strcmp(g_dev_info.ip, ip) == 0)
		return;
	LOGI("IP changed: %s -> %s", g_dev_info.ip, ip);
	apply_dev_info();
}

int main_process_submit_alarm_event(const alarm_event_t *event)
{
	return alarm_worker_submit(event);
}

int main_process_notify_webhook_removed(void)
{
	return alarm_webhook_post_removed();
}

void main_process_request_task(net_enum_task_type_t task)
{
	pthread_mutex_lock(&s_lock);
	s_pending |= (unsigned)task;
	pthread_cond_signal(&s_task_cond);
	pthread_mutex_unlock(&s_lock);
}

static void main_process_run_pending(void)
{
	unsigned pending = 0;
	time_t now;
	int interval_sec;

	pthread_mutex_lock(&s_lock);
	pending = s_pending;
	s_pending = 0;
	pthread_mutex_unlock(&s_lock);

	if (pending & NET_TASK_NTP_SYNC)
		main_task_ntp_sync();
	if (pending & NET_TASK_DEVICE_RESTART)
		main_task_device_restart();
	if (pending & NET_TASK_HTTP_REBIND) {
		main_task_http_rebind();
		apply_dev_info();
	}

	now = time_now_sec();
	if (s_last_ip_refresh == 0 ||
	    now - s_last_ip_refresh >= IP_REFRESH_INTERVAL_SEC) {
		s_last_ip_refresh = now;
		refresh_ip();
	}
	interval_sec = g_config.ntp_server.syn_interval > 0 ?
			       g_config.ntp_server.syn_interval * 60 :
			       86400;
	if (g_config.time_info.time_mode == NET_TIME_MODE_NTP &&
	    (s_last_ntp == 0 || now - s_last_ntp >= interval_sec)) {
		main_task_ntp_sync();
		s_last_ntp = now;
	}
}

static void *task_thread_main(void *opaque)
{
	(void)opaque;
	pthread_mutex_lock(&s_lock);
	while (s_inited) {
		if (s_pending == 0) {
			struct timespec wake;

			clock_gettime(CLOCK_REALTIME, &wake);
			wake.tv_nsec += TASK_LOOP_NS;
			pthread_cond_timedwait(&s_task_cond, &s_lock, &wake);
			if (!s_inited)
				break;
		}
		pthread_mutex_unlock(&s_lock);
		main_process_run_pending();
		pthread_mutex_lock(&s_lock);
	}
	pthread_mutex_unlock(&s_lock);
	return NULL;
}

int main_process_start(void)
{
	s_pending = 0;
	s_last_ntp = 0;
	s_last_ip_refresh = 0;
	s_inited = 1;
	apply_dev_info();
	if (alarm_worker_start() != 0) {
		s_inited = 0;
		return -1;
	}
	if (pthread_create(&s_task_thread, NULL, task_thread_main, NULL) != 0) {
		s_inited = 0;
		alarm_worker_stop();
		LOGE("Failed to start main process task thread");
		return -1;
	}
	s_task_thread_started = 1;
	LOGI("main_process_start");
	return 0;
}

void main_process_stop(void)
{
	pthread_mutex_lock(&s_lock);
	s_inited = 0;
	pthread_cond_signal(&s_task_cond);
	pthread_mutex_unlock(&s_lock);
	if (s_task_thread_started) {
		pthread_join(s_task_thread, NULL);
		s_task_thread_started = 0;
	}
	alarm_worker_stop();
}
