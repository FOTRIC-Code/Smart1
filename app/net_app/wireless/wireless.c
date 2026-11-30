#include "wireless.h"

#include "libs/led/led_manager.h"
#include "libs/log/log.h"
#include "libs/network/network_manager.h"
#include "libs/time/time_util.h"
#include "net_common/net_common.h"
#include "wireless_link.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIRELESS_CHECK_INTERVAL_MS 10000
#define WIRELESS_FAULT_CHECK_INTERVAL_MS 1000
#define WIRELESS_PING_FAIL_THRESHOLD 3
#define WIRELESS_FAIL_CONFIRM 3
#define WIRELESS_ACCEPT_ROUNDS 2
#define WIRELESS_LIGHT_BEFORE_REINIT 3
#define WIRELESS_BACKOFF_BASE_MS 10000ULL
#define WIRELESS_BACKOFF_MAX_MS 60000ULL

static pthread_t s_thread;
static int s_thread_started;
static volatile int s_exit;
static int s_ping_fail_count;
static int s_had_ip;
static int s_sta_fail_streak;
static int s_sta_healthy_streak;
static int s_sta_fault;
static int s_sta_light_attempts;
static int s_sta_ctrl_rechecked;
static uint64_t s_sta_backoff_until_us;
static wireless_sta_health_t s_sta_backoff_reason = WIRELESS_STA_OK;
static wireless_link_mode_t s_mode = WIRELESS_LINK_MODE_UNKNOWN;
static network_info_t s_applied;
static int s_applied_valid;
static int s_boot_applied;

static int network_info_same(const network_info_t *a, const network_info_t *b)
{
	int i;

	if (!a || !b)
		return 0;
	if (a->id != b->id || a->dhcp != b->dhcp)
		return 0;
	if (strcmp(a->name, b->name) != 0 || strcmp(a->ip, b->ip) != 0 ||
	    strcmp(a->netmask, b->netmask) != 0)
		return 0;
	if (a->gateway_count != b->gateway_count || a->dns_count != b->dns_count)
		return 0;
	for (i = 0; i < a->gateway_count && i < NET_MAX_ARRAY; i++) {
		if (strcmp(a->gateway[i], b->gateway[i]) != 0)
			return 0;
	}
	for (i = 0; i < a->dns_count && i < NET_MAX_ARRAY; i++) {
		if (strcmp(a->dns[i], b->dns[i]) != 0)
			return 0;
	}
	return 1;
}

static void fill_apply_cfg(const network_info_t *n, network_config_t *cfg)
{
	int i;
	int dns_count;

	memset(cfg, 0, sizeof(*cfg));
	snprintf(cfg->ifname, sizeof(cfg->ifname), "%s",
		 n->name[0] ? n->name : NETWORK_IFACE_WLAN);
	snprintf(cfg->ip, sizeof(cfg->ip), "%s", n->ip);
	snprintf(cfg->netmask, sizeof(cfg->netmask), "%s", n->netmask);
	cfg->dhcp = n->dhcp;
	if (n->gateway_count > 0 && n->gateway[0][0])
		snprintf(cfg->gateway, sizeof(cfg->gateway), "%s",
			 n->gateway[0]);
	dns_count = n->dns_count;
	if (dns_count > NETWORK_MAX_DNS)
		dns_count = NETWORK_MAX_DNS;
	cfg->dns_count = dns_count;
	for (i = 0; i < dns_count; i++)
		snprintf(cfg->dns[i], sizeof(cfg->dns[i]), "%s", n->dns[i]);
}

static void apply_boot_config(void)
{
	network_config_t cfgs[NET_MAX_NETWORKS];
	int count = 0;
	int i;

	if (s_boot_applied)
		return;
	if (s_mode != WIRELESS_LINK_MODE_STA || !wireless_link_sta_running())
		return;
	if (g_config.network_count <= 0) {
		s_boot_applied = 1;
		return;
	}

	for (i = 0; i < g_config.network_count && count < NET_MAX_NETWORKS;
	     i++) {
		fill_apply_cfg(&g_config.networks[i], &cfgs[count]);
		count++;
	}

	LOGI("wireless: boot apply count=%d dhcp=%d ip=%s", count,
	     cfgs[0].dhcp, cfgs[0].ip);
	network_init(cfgs, count);
	s_applied = g_config.networks[0];
	s_applied_valid = 1;
	s_boot_applied = 1;
}

static void apply_saved_if_needed(void)
{
	const network_info_t *want;
	network_config_t cfg;

	if (s_mode != WIRELESS_LINK_MODE_STA || !wireless_link_sta_running())
		return;
	if (!s_boot_applied)
		apply_boot_config();
	if (g_config.network_count <= 0)
		return;
	want = &g_config.networks[0];

	if (s_applied_valid && network_info_same(want, &s_applied))
		return;
	if (!want->dhcp && !want->ip[0])
		return;

	LOGI("wireless: applying %s ip=%s dhcp=%d",
	     want->name[0] ? want->name : NETWORK_IFACE_WLAN, want->ip,
	     want->dhcp);
	fill_apply_cfg(want, &cfg);
	if (network_apply_config(&cfg) == 0) {
		s_applied = *want;
		s_applied_valid = 1;
	}
}

static void mark_online(void)
{
	net_led_set_state(NET_LED_ONLINE);
}

static void mark_offline(void)
{
	net_led_set_state(NET_LED_OFFLINE);
}

static void reset_sta_watch(void)
{
	s_sta_fail_streak = 0;
	s_sta_healthy_streak = 0;
	s_sta_fault = 0;
	s_sta_light_attempts = 0;
	s_sta_ctrl_rechecked = 0;
	s_sta_backoff_until_us = 0;
	s_sta_backoff_reason = WIRELESS_STA_OK;
}

static const char *shown(const char *s)
{
	return (s && s[0]) ? s : "-";
}

static int sta_uses_dhcp(void)
{
	if (g_config.network_count <= 0)
		return 1;
	return g_config.networks[0].dhcp != 0;
}

/* 0: LAN with no gateway. 1: a default route must answer ARP.
 * expected receives the configured gateway, or stays empty when any
 * lease gateway is acceptable.
 */
static int sta_expect_gateway(char *expected, size_t expected_size)
{
	const network_info_t *net;

	if (!expected || expected_size == 0)
		return 1;
	expected[0] = '\0';
	if (g_config.network_count <= 0)
		return 1;
	net = &g_config.networks[0];
	if (!net->dhcp) {
		if (net->gateway_count <= 0 || !net->gateway[0][0])
			return 0;
		snprintf(expected, expected_size, "%s", net->gateway[0]);
		return 1;
	}
	/* DHCP learns the gateway from the lease. Count 0 means LAN-only. */
	return net->gateway_count > 0;
}

static int is_link_local_ip(const char *ip)
{
	return ip && strncmp(ip, "169.254.", 8) == 0;
}

static const char *dhcp_request_ip(const wireless_sta_probe_t *probe)
{
	if (probe && probe->ip[0] && !is_link_local_ip(probe->ip))
		return probe->ip;
	if (g_config.network_count > 0 && g_config.networks[0].ip[0] &&
	    !is_link_local_ip(g_config.networks[0].ip))
		return g_config.networks[0].ip;
	return NULL;
}

/*
 * Return 1 when the link moved forward to a higher layer than the one that
 * armed the current backoff (e.g. WPA associated and now only needs DHCP/route,
 * or control interface recovered). Do not make the new layer sit behind the
 * previous layer's backoff.
 */
static int sta_fault_progressed(wireless_sta_health_t prev,
				wireless_sta_health_t curr)
{
	if (curr == WIRELESS_STA_FAIL_ADDR &&
	    (prev == WIRELESS_STA_FAIL_CTRL || prev == WIRELESS_STA_FAIL_WPA ||
	     prev == WIRELESS_STA_FAIL_ARP))
		return 1;
	if (curr == WIRELESS_STA_FAIL_WPA && prev == WIRELESS_STA_FAIL_CTRL)
		return 1;
	return 0;
}

static int repair_saved_static(void)
{
	const network_info_t *net;
	const char *gw = "";

	if (g_config.network_count <= 0 || g_config.networks[0].dhcp)
		return -1;
	net = &g_config.networks[0];
	if (!net->ip[0])
		return -1;
	if (net->gateway_count > 0)
		gw = net->gateway[0];
	return wireless_link_repair_static(net->ip,
					   net->netmask[0] ? net->netmask :
							     "255.255.255.0",
					   gw);
}

static uint64_t sta_backoff_ms(int attempts)
{
	uint64_t ms = WIRELESS_BACKOFF_BASE_MS;
	int i;

	if (attempts < 1)
		attempts = 1;
	for (i = 1; i < attempts; i++) {
		if (ms > WIRELESS_BACKOFF_MAX_MS / 2)
			return WIRELESS_BACKOFF_MAX_MS;
		ms *= 2;
	}
	if (ms > WIRELESS_BACKOFF_MAX_MS)
		return WIRELESS_BACKOFF_MAX_MS;
	return ms;
}

static int repair_sta_addr(const wireless_sta_probe_t *probe,
			   const char **action_out)
{
	if (sta_uses_dhcp()) {
		if (action_out)
			*action_out = "dhcp";
		return wireless_link_repair_dhcp(dhcp_request_ip(probe));
	}
	if (action_out)
		*action_out = "static";
	return repair_saved_static();
}

static void run_sta_recovery(const wireless_sta_probe_t *probe, int want_gw,
			     const char *expected_gw)
{
	const char *action;
	int rc;
	int heavy = 0;
	int l2_recovered = 0;
	wireless_sta_health_t backoff_reason = probe->health;
	uint64_t backoff_ms;

	if (s_sta_light_attempts >= WIRELESS_LIGHT_BEFORE_REINIT ||
	    (probe->health == WIRELESS_STA_FAIL_CTRL && s_sta_ctrl_rechecked)) {
		action = "reinit";
		heavy = 1;
		rc = wireless_link_reinit_sta();
		l2_recovered = (rc == 0);
	} else if (probe->health == WIRELESS_STA_FAIL_CTRL) {
		action = "recheck-ctrl";
		rc = wireless_link_recheck_ctrl();
		if (rc != 0)
			s_sta_ctrl_rechecked = 1;
		s_sta_light_attempts++;
	} else if (probe->health == WIRELESS_STA_FAIL_WPA ||
		   probe->health == WIRELESS_STA_FAIL_ARP) {
		action = "reconnect";
		rc = wireless_link_reconnect_sta();
		l2_recovered = (rc == 0);
		s_sta_light_attempts++;
	} else {
		rc = repair_sta_addr(probe, &action);
		s_sta_light_attempts++;
	}

	if (heavy) {
		s_sta_light_attempts = 0;
		s_sta_ctrl_rechecked = 0;
		backoff_ms = WIRELESS_BACKOFF_BASE_MS;
	} else {
		backoff_ms = sta_backoff_ms(s_sta_light_attempts);
	}
	s_sta_backoff_until_us = time_mono_us() + backoff_ms * 1000ULL;
	s_sta_backoff_reason = backoff_reason;
	LOGI("wireless: STA action=%s result=%s reason=%s bssid=%s ip=%s gw=%s backoff=%llus",
	     action, rc == 0 ? "done" : "failed", shown(probe->detail),
	     shown(probe->bssid), shown(probe->ip), shown(probe->gateway),
	     (unsigned long long)(backoff_ms / 1000ULL));

	/*
	 * After reconnect/reinit succeeds, if WPA is now COMPLETED but IPv4 or
	 * default route is still missing, repair DHCP/static immediately instead
	 * of sitting out another check interval or backoff.
	 */
	if (l2_recovered) {
		wireless_sta_probe_t after;

		wireless_link_probe_sta(want_gw, expected_gw, &after);
		if (after.health == WIRELESS_STA_FAIL_ADDR) {
			const char *addr_action = "dhcp";
			int addr_rc = repair_sta_addr(&after, &addr_action);

			s_sta_backoff_reason = WIRELESS_STA_FAIL_ADDR;
			s_sta_backoff_until_us =
				time_mono_us() + WIRELESS_BACKOFF_BASE_MS * 1000ULL;
			LOGI("wireless: STA chained action=%s result=%s reason=%s bssid=%s ip=%s gw=%s backoff=%llus",
			     addr_action, addr_rc == 0 ? "done" : "failed",
			     shown(after.detail), shown(after.bssid),
			     shown(after.ip), shown(after.gateway),
			     (unsigned long long)(WIRELESS_BACKOFF_BASE_MS / 1000ULL));
		}
	}
}

static int ap_got_ip(char *ip, size_t ip_size)
{
	if (!wireless_link_ap_running())
		return 0;
	if (wireless_link_restore_ap_addr() == 0 &&
	    wireless_link_is_connected(ip, ip_size))
		return 1;
	return 0;
}

static void watch_ap(void)
{
	char ip[48] = { 0 };

	if (wireless_link_ap_running() &&
	    wireless_link_is_connected(ip, sizeof(ip))) {
		s_ping_fail_count = 0;
		s_had_ip = 1;
		mark_online();
		return;
	}

	mark_offline();
	if (s_had_ip) {
		s_ping_fail_count++;
		LOGW("wireless: AP unreachable (%d/%d)", s_ping_fail_count,
		     WIRELESS_PING_FAIL_THRESHOLD);
		if (s_ping_fail_count < WIRELESS_PING_FAIL_THRESHOLD)
			return;
		s_ping_fail_count = 0;
	}

	LOGI("wireless: AP not ready, recovering");
	if (ap_got_ip(ip, sizeof(ip))) {
		s_had_ip = 1;
		mark_online();
		LOGI("wireless: AP ip=%s", ip);
	} else {
		LOGW("wireless: AP still has no address");
	}
}

static void watch_sta(void)
{
	wireless_sta_probe_t probe;
	char expected_gw[64];
	int want_gw;

	want_gw = sta_expect_gateway(expected_gw, sizeof(expected_gw));
	wireless_link_probe_sta(want_gw, expected_gw, &probe);

	if (probe.health == WIRELESS_STA_OK) {
		if (!s_sta_fault) {
			s_sta_fail_streak = 0;
			s_sta_healthy_streak = 0;
			s_sta_light_attempts = 0;
			s_sta_ctrl_rechecked = 0;
			s_sta_backoff_until_us = 0;
			s_sta_backoff_reason = WIRELESS_STA_OK;
			s_had_ip = 1;
			mark_online();
			apply_saved_if_needed();
			return;
		}
		s_sta_healthy_streak++;
		if (s_sta_healthy_streak >= WIRELESS_ACCEPT_ROUNDS) {
			LOGI("wireless: recovery successful bssid=%s ip=%s gw=%s",
			     shown(probe.bssid), shown(probe.ip),
			     shown(probe.gateway));
			s_sta_fault = 0;
			s_sta_fail_streak = 0;
			s_sta_healthy_streak = 0;
			s_sta_light_attempts = 0;
			s_sta_ctrl_rechecked = 0;
			s_sta_backoff_until_us = 0;
			s_sta_backoff_reason = WIRELESS_STA_OK;
			s_had_ip = 1;
			mark_online();
			apply_saved_if_needed();
			return;
		}
		LOGI("wireless: STA acceptance %d/%d bssid=%s ip=%s gw=%s",
		     s_sta_healthy_streak, WIRELESS_ACCEPT_ROUNDS,
		     shown(probe.bssid), shown(probe.ip),
		     shown(probe.gateway));
		return;
	}

	s_sta_healthy_streak = 0;
	if (!s_sta_fault) {
		/* WPA is already COMPLETED but a routable IPv4 or default route
		 * is missing (or only 169.254.* link-local is present): this is
		 * deterministic rather than a transient packet drop, so trigger
		 * address recovery on the first probe without waiting 3 rounds. */
		int confirm_need =
			(probe.health == WIRELESS_STA_FAIL_ADDR) ?
				1 :
				WIRELESS_FAIL_CONFIRM;

		if (s_sta_fail_streak < confirm_need)
			s_sta_fail_streak++;
		LOGW("wireless: STA fail reason=%s bssid=%s ip=%s gw=%s wpa=%s (%d/%d)",
		     shown(probe.detail), shown(probe.bssid), shown(probe.ip),
		     shown(probe.gateway), shown(probe.wpa_state),
		     s_sta_fail_streak, confirm_need);
		if (s_sta_fail_streak < confirm_need)
			return;
		s_sta_fault = 1;
		mark_offline();
		LOGW("wireless: STA fault confirmed reason=%s bssid=%s ip=%s gw=%s",
		     shown(probe.detail), shown(probe.bssid), shown(probe.ip),
		     shown(probe.gateway));
	} else {
		LOGW("wireless: STA fail reason=%s bssid=%s ip=%s gw=%s wpa=%s",
		     shown(probe.detail), shown(probe.bssid), shown(probe.ip),
		     shown(probe.gateway), shown(probe.wpa_state));
	}

	if (s_sta_backoff_until_us != 0 &&
	    sta_fault_progressed(s_sta_backoff_reason, probe.health)) {
		LOGI("wireless: STA progressed to reason=%s bssid=%s, clearing backoff",
		     shown(probe.detail), shown(probe.bssid));
		s_sta_backoff_until_us = 0;
		s_sta_backoff_reason = WIRELESS_STA_OK;
		s_sta_light_attempts = 0;
	}

	if (s_sta_backoff_until_us != 0 &&
	    time_mono_us() < s_sta_backoff_until_us)
		return;

	run_sta_recovery(&probe, want_gw, expected_gw);
}

static void watch_link(void)
{
	wireless_link_mode_t mode = wireless_link_detect_mode();

	if (mode != s_mode) {
		LOGI("wireless: live mode %s",
		     mode == WIRELESS_LINK_MODE_AP ?
			     "AP" :
			     (mode == WIRELESS_LINK_MODE_STA ? "STA" :
							      "unknown"));
		s_had_ip = 0;
		s_ping_fail_count = 0;
		reset_sta_watch();
		s_applied_valid = 0;
		s_boot_applied = 0;
		s_mode = mode;
	}

	if (mode == WIRELESS_LINK_MODE_AP) {
		g_system_status.network_mode = NET_NETWORK_MODE_AP;
		watch_ap();
		return;
	}
	if (mode == WIRELESS_LINK_MODE_STA) {
		g_system_status.network_mode = NET_NETWORK_MODE_STA;
		watch_sta();
		return;
	}
	g_system_status.network_mode = -1;
	s_ping_fail_count = 0;
}

static uint64_t watch_interval_ms(void)
{
	if (s_mode == WIRELESS_LINK_MODE_STA &&
	    (s_sta_fault || s_sta_fail_streak > 0))
		return WIRELESS_FAULT_CHECK_INTERVAL_MS;
	return WIRELESS_CHECK_INTERVAL_MS;
}

static void sleep_watch_interval(uint64_t started_us)
{
	uint64_t interval_ms = watch_interval_ms();

	while (!s_exit) {
		uint64_t elapsed_ms = (time_mono_us() - started_us) / 1000ULL;

		if (elapsed_ms >= interval_ms)
			break;
		usleep(200 * 1000);
		apply_saved_if_needed();
	}
}

static void *wireless_thread(void *arg)
{
	(void)arg;
	while (!s_exit) {
		uint64_t started = time_mono_us();

		watch_link();
		sleep_watch_interval(started);
	}
	return NULL;
}

int wireless_start(void)
{
	if (s_thread_started)
		return 0;
	s_exit = 0;
	s_ping_fail_count = 0;
	s_had_ip = 0;
	reset_sta_watch();
	s_applied_valid = 0;
	s_boot_applied = 0;
	s_mode = wireless_link_detect_mode();
	if (s_mode == WIRELESS_LINK_MODE_AP)
		g_system_status.network_mode = NET_NETWORK_MODE_AP;
	else if (s_mode == WIRELESS_LINK_MODE_STA)
		g_system_status.network_mode = NET_NETWORK_MODE_STA;
	else {
		s_mode = WIRELESS_LINK_MODE_UNKNOWN;
		g_system_status.network_mode = -1;
	}
	if (net_led_start() != 0)
		LOGW("wireless: LED control unavailable");
	if (pthread_create(&s_thread, NULL, wireless_thread, NULL) != 0) {
		LOGE("wireless_start: thread failed");
		net_led_stop();
		return -1;
	}
	s_thread_started = 1;
	LOGI("wireless: link watchdog started");
	return 0;
}

void wireless_stop(void)
{
	if (!s_thread_started)
		return;
	s_exit = 1;
	pthread_join(s_thread, NULL);
	s_thread_started = 0;
	network_uninit();
	net_led_stop();
	LOGI("wireless: stopped");
}
