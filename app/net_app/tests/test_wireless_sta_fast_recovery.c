#include "../wireless/wireless.c"

#include <assert.h>
#include <string.h>

net_app_config_t g_config;
system_status_t g_system_status;

static wireless_sta_probe_t g_probe_queue[8];
static int g_probe_head;
static int g_probe_tail;
static int g_reconnect_rc;
static int g_reconnect_calls;
static int g_reinit_calls;
static int g_dhcp_calls;
static char g_last_dhcp_hint[64];
static int g_last_dhcp_hint_was_null;
static net_led_state_t g_led_state = NET_LED_WAIT_PROVISION;

void log_write(log_level_t level, const char *file, const char *func,
	       int line, const char *fmt, ...)
{
	(void)level;
	(void)file;
	(void)func;
	(void)line;
	(void)fmt;
}

int net_led_start(void) { return 0; }
void net_led_stop(void) {}
int net_led_set_state(net_led_state_t state) { g_led_state = state; return 0; }

void network_init(const network_config_t *configs, int count)
{
	(void)configs;
	(void)count;
}
void network_uninit(void) {}
int network_apply_config(const network_config_t *config)
{
	(void)config;
	return 0;
}

bool wireless_link_sta_running(void) { return true; }
bool wireless_link_ap_running(void) { return false; }
wireless_link_mode_t wireless_link_detect_mode(void)
{
	return WIRELESS_LINK_MODE_STA;
}
bool wireless_link_is_connected(char *ip_out, size_t ip_out_size)
{
	(void)ip_out;
	(void)ip_out_size;
	return false;
}
int wireless_link_restore_ap_addr(void) { return 0; }
int wireless_link_recheck_ctrl(void) { return 0; }
int wireless_link_repair_static(const char *ip, const char *netmask,
				const char *gateway)
{
	(void)ip;
	(void)netmask;
	(void)gateway;
	return 0;
}

int wireless_link_reconnect_sta(void)
{
	g_reconnect_calls++;
	return g_reconnect_rc;
}

int wireless_link_reinit_sta(void)
{
	g_reinit_calls++;
	return 0;
}

int wireless_link_repair_dhcp(const char *request_ip)
{
	g_dhcp_calls++;
	if (!request_ip) {
		g_last_dhcp_hint_was_null = 1;
		g_last_dhcp_hint[0] = '\0';
	} else {
		g_last_dhcp_hint_was_null = 0;
		snprintf(g_last_dhcp_hint, sizeof(g_last_dhcp_hint), "%s",
			 request_ip);
	}
	return 0;
}

void wireless_link_probe_sta(int gateway_required, const char *expected_gw,
			     wireless_sta_probe_t *out)
{
	(void)gateway_required;
	(void)expected_gw;
	assert(g_probe_head < g_probe_tail);
	*out = g_probe_queue[g_probe_head++];
}

static void reset_test_env(void)
{
	memset(&g_config, 0, sizeof(g_config));
	memset(&g_system_status, 0, sizeof(g_system_status));
	g_config.network_count = 1;
	g_config.networks[0].dhcp = 1;
	g_config.networks[0].gateway_count = 1;
	g_probe_head = 0;
	g_probe_tail = 0;
	g_reconnect_rc = -1;
	g_reconnect_calls = 0;
	g_reinit_calls = 0;
	g_dhcp_calls = 0;
	g_last_dhcp_hint[0] = '\0';
	g_last_dhcp_hint_was_null = 0;
	s_had_ip = 0;
	s_mode = WIRELESS_LINK_MODE_STA;
	reset_sta_watch();
}

static void push_probe(wireless_sta_health_t health, const char *detail,
		       const char *wpa, const char *ip, const char *gw)
{
	wireless_sta_probe_t p;

	memset(&p, 0, sizeof(p));
	p.health = health;
	snprintf(p.detail, sizeof(p.detail), "%s", detail);
	snprintf(p.wpa_state, sizeof(p.wpa_state), "%s", wpa);
	snprintf(p.ip, sizeof(p.ip), "%s", ip);
	snprintf(p.gateway, sizeof(p.gateway), "%s", gw);
	snprintf(p.bssid, sizeof(p.bssid), "%s",
		 strcmp(wpa, "COMPLETED") == 0 ? "0a:28:f7:b7:c2:33" : "");
	g_probe_queue[g_probe_tail++] = p;
}

/* Reproduces the field log: reconnect fails on WPA and arms backoff, then
 * WPA finishes COMPLETED with 169.254.x.x / no route. watch_sta() must clear
 * the WPA backoff and immediately invoke DHCP without passing 169.254.*. */
static void test_wpa_to_addr_clears_backoff_and_skips_link_local(void)
{
	reset_test_env();
	s_had_ip = 1;
	s_sta_fault = 1;
	s_sta_light_attempts = 1;
	g_reconnect_rc = -1;

	/* Round 1: WPA scanning -> reconnect fails -> arms 20s backoff. */
	push_probe(WIRELESS_STA_FAIL_WPA, "wpa", "SCANNING",
		   "169.254.245.215", "");
	watch_sta();
	assert(g_reconnect_calls == 1);
	assert(g_dhcp_calls == 0);
	assert(s_sta_backoff_until_us > time_mono_us());
	assert(s_sta_backoff_reason == WIRELESS_STA_FAIL_WPA);

	/* Round 2: WPA now COMPLETED, only missing route/IP. Must NOT wait for
	 * the 20s WPA backoff; must start DHCP immediately with NULL hint. */
	push_probe(WIRELESS_STA_FAIL_ADDR, "route", "COMPLETED",
		   "169.254.245.215", "");
	watch_sta();
	assert(g_dhcp_calls == 1);
	assert(g_last_dhcp_hint_was_null == 1);
	assert(watch_interval_ms() == WIRELESS_FAULT_CHECK_INTERVAL_MS);
}

/* When reconnect succeeds and WPA is COMPLETED without a routable IP/route,
 * run_sta_recovery() must chain DHCP repair in the same recovery turn. */
static void test_reconnect_chains_dhcp_immediately(void)
{
	reset_test_env();
	s_had_ip = 1;
	s_sta_fault = 1;
	g_reconnect_rc = 0;

	push_probe(WIRELESS_STA_FAIL_WPA, "wpa", "SCANNING",
		   "169.254.245.215", "");
	/* Post-reconnect re-probe inside run_sta_recovery(). */
	push_probe(WIRELESS_STA_FAIL_ADDR, "ipv4", "COMPLETED",
		   "169.254.245.215", "");
	watch_sta();

	assert(g_reconnect_calls == 1);
	assert(g_dhcp_calls == 1);
	assert(g_last_dhcp_hint_was_null == 1);
}

/* Fresh boot with WPA already COMPLETED and only 169.254.x.x / missing route
 * must trigger DHCP on the very first probe instead of waiting 3 rounds. */
static void test_boot_addr_missing_triggers_immediately(void)
{
	reset_test_env();
	s_had_ip = 0;

	push_probe(WIRELESS_STA_FAIL_ADDR, "route", "COMPLETED",
		   "169.254.245.215", "");
	watch_sta();

	assert(s_sta_fault == 1);
	assert(g_dhcp_calls == 1);
	assert(g_last_dhcp_hint_was_null == 1);
	assert(watch_interval_ms() == WIRELESS_FAULT_CHECK_INTERVAL_MS);

	/* Two healthy probes finish acceptance and return to 10s interval. */
	push_probe(WIRELESS_STA_OK, "ok", "COMPLETED",
		   "172.20.10.2", "172.20.10.1");
	push_probe(WIRELESS_STA_OK, "ok", "COMPLETED",
		   "172.20.10.2", "172.20.10.1");
	watch_sta();
	assert(s_sta_fault == 1);
	watch_sta();
	assert(s_sta_fault == 0);
	assert(g_led_state == NET_LED_ONLINE);
	assert(watch_interval_ms() == WIRELESS_CHECK_INTERVAL_MS);
}

/* Even after having been online (s_had_ip == 1), seeing WPA COMPLETED without
 * a valid IP/route must trigger address recovery on the very first probe. */
static void test_online_addr_loss_triggers_immediately(void)
{
	reset_test_env();
	s_had_ip = 1;

	push_probe(WIRELESS_STA_FAIL_ADDR, "route", "COMPLETED",
		   "169.254.245.215", "");
	watch_sta();

	assert(s_sta_fault == 1);
	assert(g_dhcp_calls == 1);
	assert(g_last_dhcp_hint_was_null == 1);
	assert(watch_interval_ms() == 1000);
}

int main(void)
{
	test_wpa_to_addr_clears_backoff_and_skips_link_local();
	test_reconnect_chains_dhcp_immediately();
	test_boot_addr_missing_triggers_immediately();
	test_online_addr_loss_triggers_immediately();
	printf("wireless sta fast recovery: ok\n");
	return 0;
}
