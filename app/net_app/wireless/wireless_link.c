#include "wireless_link.h"

#include "libs/log/log.h"
#include "libs/platform/command.h"
#include "libs/time/time_util.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIFI_IFACE "wlan0"
#define WIFI_WPA_CONF "/tmp/wpa_supplicant.conf"
#define WIFI_WPA_CTRL_DIR "/var/run/wpa_supplicant"
#define WIFI_WPA_LOG "/tmp/wpa_supplicant_ble.log"
#define UDHCPC_PID "/var/run/udhcpc.wlan0.pid"
#define UDHCPC_TIMEOUT_SEC 15
#define WPA_COMPLETED_WAIT_SEC 35
#define WPA_RECONNECT_WAIT_SEC 15
#define DHCP_REPAIR_WAIT_SEC 8
#define AP_IP "192.168.4.1"
#define AP_NETMASK "255.255.255.0"
#define HOSTAPD_CONF "/tmp/parkia_cube_hostapd.conf"
#define DNSMASQ_CONF "/tmp/parkia_cube_dnsmasq.conf"
#define DNSMASQ_PID "/var/run/parkia_cube_dnsmasq.pid"
#define HOSTAPD_CTRL "/var/run/hostapd"
#define STOCK_DNSMASQ_PID "/var/run/dnsmasq.pid"
#define USB_DNSMASQ_CONF "/tmp/usb_dnsmasq.conf"
#define USB_DNSMASQ_PID "/var/run/usb_dnsmasq.pid"

static void trim_newline(char *s)
{
	size_t len;

	if (!s)
		return;
	len = strlen(s);
	while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r'))
		s[--len] = '\0';
}

static void flatten_output(char *s)
{
	char *p;

	if (!s)
		return;
	for (p = s; *p; p++) {
		if (*p == '\n' || *p == '\r' || *p == '\t')
			*p = ' ';
	}
	trim_newline(s);
}

static int process_running(const char *name)
{
	char cmd[96];

	snprintf(cmd, sizeof(cmd), "pidof %s >/dev/null 2>&1", name);
	return net_run_command(cmd) == 0;
}

static void stop_udhcpc(void)
{
	net_run_command("if [ -f " UDHCPC_PID " ]; then "
		"kill \"$(cat " UDHCPC_PID ")\" 2>/dev/null; "
		"rm -f " UDHCPC_PID "; fi");
}

/*
 * '&' so system() returns. BusyBox udhcpc -b stays in the foreground
 * after it obtains a lease, and exiting that process runs deconfig.
 * Use -T 1 -A 2 instead of BusyBox defaults (-T 3 -A 20) so a hotspot
 * whose DHCP server is warming up does not stall recovery for 20s.
 */
static int start_udhcpc_daemon(const char *request_ip)
{
	char cmd[256];
	int n;

	if (request_ip && request_ip[0]) {
		n = snprintf(cmd, sizeof(cmd),
			     "udhcpc -i " WIFI_IFACE " -b -T 1 -A 2 -p "
			     UDHCPC_PID " -r %s >/dev/null 2>&1 &",
			     request_ip);
	} else {
		n = snprintf(cmd, sizeof(cmd),
			     "udhcpc -i " WIFI_IFACE " -b -T 1 -A 2 -p "
			     UDHCPC_PID " >/dev/null 2>&1 &");
	}
	if (n < 0 || (size_t)n >= sizeof(cmd))
		return -1;
	return net_run_command(cmd) == 0 ? 0 : -1;
}

static void stop_ap_dnsmasq(void)
{
	net_run_command("if [ -f " DNSMASQ_PID " ]; then "
		"kill \"$(cat " DNSMASQ_PID ")\" 2>/dev/null; "
		"rm -f " DNSMASQ_PID "; fi");
}

static void stop_stock_dnsmasq(void)
{
	net_run_command("if [ -f " STOCK_DNSMASQ_PID " ]; then "
		"kill \"$(cat " STOCK_DNSMASQ_PID ")\" 2>/dev/null; "
		"rm -f " STOCK_DNSMASQ_PID "; fi");
}

static void ensure_usb_dnsmasq(void)
{
	stop_stock_dnsmasq();
	net_run_command("if [ -f " USB_DNSMASQ_CONF " ] && "
		"{ [ ! -f " USB_DNSMASQ_PID " ] || "
		"! kill -0 \"$(cat " USB_DNSMASQ_PID ")\" 2>/dev/null; }; then "
		"dnsmasq -C " USB_DNSMASQ_CONF " >/dev/null 2>&1 || true; fi");
}

static int iface_exists(const char *name)
{
	char path[64];

	snprintf(path, sizeof(path), "/sys/class/net/%s", name);
	return access(path, F_OK) == 0;
}

static void release_idle_p2p_vif(void)
{
	if (!iface_exists("p2p0"))
		return;
	net_run_command("ifconfig p2p0 down >/dev/null 2>&1");
}

static int write_hostapd_config(const char *ssid, const char *password,
				int channel)
{
	FILE *fp;

	fp = fopen(HOSTAPD_CONF, "w");
	if (!fp) {
		LOGE("wireless: failed to open %s", HOSTAPD_CONF);
		return -1;
	}

	fprintf(fp, "interface=%s\n", WIFI_IFACE);
	fprintf(fp, "driver=nl80211\n");
	fprintf(fp, "ssid=%s\n", ssid);
	fprintf(fp, "hw_mode=g\n");
	fprintf(fp, "channel=%d\n",
		(channel >= 1 && channel <= 13) ? channel : 6);
	fprintf(fp, "ieee80211n=1\n");
	fprintf(fp, "wmm_enabled=1\n");
	fprintf(fp, "disassoc_low_ack=0\n");
	fprintf(fp, "ctrl_interface=%s\n", HOSTAPD_CTRL);
	fprintf(fp, "auth_algs=1\n");
	fprintf(fp, "ignore_broadcast_ssid=0\n");

	if (password && password[0]) {
		size_t pwd_len = strlen(password);

		if (pwd_len >= 8 && pwd_len <= 63) {
			fprintf(fp, "wpa=2\n");
			fprintf(fp, "wpa_passphrase=%s\n", password);
			fprintf(fp, "wpa_key_mgmt=WPA-PSK\n");
			fprintf(fp, "rsn_pairwise=CCMP\n");
		} else {
			LOGW("wireless: AP passphrase length %zu invalid; "
			     "starting open hotspot",
			     pwd_len);
		}
	}

	fclose(fp);
	return 0;
}

static int write_dnsmasq_config(void)
{
	FILE *fp;

	fp = fopen(DNSMASQ_CONF, "w");
	if (!fp) {
		LOGE("wireless: failed to open %s", DNSMASQ_CONF);
		return -1;
	}

	fprintf(fp, "interface=%s\n", WIFI_IFACE);
	fprintf(fp, "bind-interfaces\n");
	fprintf(fp, "dhcp-authoritative\n");
	fprintf(fp, "dhcp-range=192.168.4.20,192.168.4.200,%s,12h\n",
		AP_NETMASK);
	fprintf(fp, "dhcp-option=3,%s\n", AP_IP);
	fprintf(fp, "dhcp-option=6,%s\n", AP_IP);
	fprintf(fp, "pid-file=%s\n", DNSMASQ_PID);
	fclose(fp);
	return 0;
}

static int write_wpa_config(const char *ssid, const char *password)
{
	FILE *fp;

	fp = fopen(WIFI_WPA_CONF, "w");
	if (!fp) {
		LOGE("wireless: failed to open %s", WIFI_WPA_CONF);
		return -1;
	}
	fprintf(fp, "ctrl_interface=%s\n", WIFI_WPA_CTRL_DIR);
	fprintf(fp, "ap_scan=1\n");
	fprintf(fp, "update_config=1\n\n");
	fprintf(fp, "network={\n");
	fprintf(fp, "\tssid=\"%s\"\n", ssid);
	/*
	 * Phone hotspots beacon an empty SSID after the client drops.
	 * Without a directed probe, reboot stays in SCANNING. proto,
	 * pairwise and ieee80211w stay out: they break the AIC8800DC
	 * handshake.
	 */
	fprintf(fp, "\tscan_ssid=1\n");
	if (password && password[0]) {
		fprintf(fp, "\tpsk=\"%s\"\n", password);
		fprintf(fp, "\tkey_mgmt=WPA-PSK\n");
	} else {
		fprintf(fp, "\tkey_mgmt=NONE\n");
	}
	fprintf(fp, "}\n");
	fclose(fp);
	return 0;
}

static int wait_for_iface_up(int timeout_ms)
{
	int elapsed = 0;

	while (elapsed < timeout_ms) {
		if (net_run_command("ifconfig " WIFI_IFACE " up 2>/dev/null") == 0)
			return elapsed;
		usleep(500 * 1000);
		elapsed += 500;
	}
	return -1;
}

static int read_wpa_state(char *state, size_t state_size)
{
	if (!state || state_size == 0)
		return -1;
	state[0] = '\0';
	if (net_read_command_output("wpa_cli -i " WIFI_IFACE
			    " status 2>/dev/null"
			    " | awk -F= '/^wpa_state=/{print $2}'",
			    state, state_size) != 0) {
		state[0] = '\0';
		return -1;
	}
	trim_newline(state);
	return state[0] ? 0 : -1;
}

static int wait_for_wpa_completed_sec(int seconds)
{
	char wpa[64];
	uint64_t start_us;
	uint64_t deadline_us;

	if (seconds < 1)
		seconds = 1;
	start_us = time_mono_us();
	deadline_us = start_us + (uint64_t)seconds * 1000000ULL;
	for (;;) {
		if (read_wpa_state(wpa, sizeof(wpa)) == 0 &&
		    strcmp(wpa, "COMPLETED") == 0) {
			unsigned int elapsed_ms =
				(unsigned int)((time_mono_us() - start_us) /
					       1000ULL);
			LOGI("wireless: WPA COMPLETED after %ums", elapsed_ms);
			return 0;
		}
		if (time_mono_us() >= deadline_us)
			break;
		usleep(250 * 1000);
	}
	LOGW("wireless: wpa_state not COMPLETED after %ds", seconds);
	return -1;
}

static int wait_for_wpa_completed(void)
{
	return wait_for_wpa_completed_sec(WPA_COMPLETED_WAIT_SEC);
}

static int read_iface_ip(char *ip, size_t ip_size)
{
	char cmd[256];

	snprintf(cmd, sizeof(cmd),
		 "ip -4 addr show " WIFI_IFACE
		 " | awk '/inet /{split($2,a,\"/\"); print a[1]}'");
	if (net_read_command_output(cmd, ip, ip_size) != 0 || ip[0] == '\0')
		return -1;
	trim_newline(ip);
	return ip[0] ? 0 : -1;
}

static int is_ipv4_literal(const char *s)
{
	int groups = 0;
	int digits = 0;

	if (!s || !s[0])
		return 0;
	for (;; s++) {
		if (*s == '.' || *s == '\0') {
			if (digits == 0 || groups >= 4)
				return 0;
			groups++;
			digits = 0;
			if (*s == '\0')
				break;
			continue;
		}
		if (*s < '0' || *s > '9')
			return 0;
		digits++;
		if (digits > 3)
			return 0;
	}
	return groups == 4;
}

static int is_link_local_ipv4(const char *ip)
{
	return ip && strncmp(ip, "169.254.", 8) == 0;
}

static void copy_ip(char *ip_out, size_t ip_out_size, const char *ip)
{
	if (!ip_out || ip_out_size == 0)
		return;
	snprintf(ip_out, ip_out_size, "%s", ip ? ip : "");
}

static int udhcpc_pid_alive(void)
{
	FILE *fp;
	int pid = 0;
	char path[64];

	fp = fopen(UDHCPC_PID, "r");
	if (!fp)
		return 0;
	if (fscanf(fp, "%d", &pid) != 1)
		pid = 0;
	fclose(fp);
	if (pid <= 1)
		return 0;
	snprintf(path, sizeof(path), "/proc/%d", pid);
	if (access(path, F_OK) != 0)
		return 0;
	return pid;
}

static int wait_for_ipv4(char *ip, size_t ip_size, int timeout_sec)
{
	uint64_t deadline;

	if (ip && ip_size > 0)
		ip[0] = '\0';
	deadline = time_mono_us() + (uint64_t)timeout_sec * 1000000ULL;
	for (;;) {
		char got[48] = { 0 };

		if (read_iface_ip(got, sizeof(got)) == 0 &&
		    !is_link_local_ipv4(got)) {
			copy_ip(ip, ip_size, got);
			return 0;
		}
		if (time_mono_us() >= deadline)
			return -1;
		usleep(200 * 1000);
	}
}

int wireless_link_reconnect_sta(void)
{
	int rc;

	/* Leave a still-valid address and default route in place. */
	net_run_command("iwconfig " WIFI_IFACE " power off >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set power_save off >/dev/null 2>&1");
	net_run_command("wpa_cli -i " WIFI_IFACE " disconnect 2>/dev/null");
	usleep(300 * 1000);
	rc = net_run_command("wpa_cli -i " WIFI_IFACE " reconnect 2>/dev/null");
	if (rc != 0) {
		LOGW("wireless: wpa_cli reconnect failed rc=%d", rc);
		return -1;
	}

	return wait_for_wpa_completed_sec(WPA_RECONNECT_WAIT_SEC);
}

bool wireless_link_sta_running(void)
{
	return process_running("wpa_supplicant") != 0;
}

bool wireless_link_ap_running(void)
{
	return process_running("hostapd") != 0;
}

wireless_link_mode_t wireless_link_detect_mode(void)
{
	char buf[512];
	char ip[48];

	if (process_running("hostapd"))
		return WIRELESS_LINK_MODE_AP;
	if (process_running("wpa_supplicant"))
		return WIRELESS_LINK_MODE_STA;

	if (net_read_command_output("iw dev " WIFI_IFACE " info 2>/dev/null", buf,
			    sizeof(buf)) == 0) {
		if (strstr(buf, "type AP") || strstr(buf, "type __ap"))
			return WIRELESS_LINK_MODE_AP;
		if (strstr(buf, "type managed"))
			return WIRELESS_LINK_MODE_STA;
	}

	if (read_iface_ip(ip, sizeof(ip)) == 0 && strcmp(ip, AP_IP) == 0)
		return WIRELESS_LINK_MODE_AP;

	return WIRELESS_LINK_MODE_UNKNOWN;
}

int wireless_link_connect(const char *ssid, const char *password,
			  char *ip_out, size_t ip_out_size)
{
	char cmd[512];
	char ip[48] = { 0 };
	int rc;
	int ms;

	if (!ssid || ssid[0] == '\0')
		return -1;
	if (ip_out && ip_out_size > 0)
		ip_out[0] = '\0';

	LOGI("wireless: connecting ssid=%s", ssid);
	if (write_wpa_config(ssid, password) != 0)
		return -1;

	release_idle_p2p_vif();
	net_run_command("wpa_cli -i " WIFI_IFACE " terminate >/dev/null 2>&1");
	net_run_command("killall hostapd udhcpc wpa_supplicant >/dev/null 2>&1");
	stop_udhcpc();
	stop_ap_dnsmasq();
	stop_stock_dnsmasq();
	sleep(1);
	if (process_running("wpa_supplicant")) {
		net_run_command("killall -9 wpa_supplicant >/dev/null 2>&1");
		usleep(500 * 1000);
	}
	ensure_usb_dnsmasq();

	net_run_command("ifconfig " WIFI_IFACE " down >/dev/null 2>&1");
	net_run_command("ip addr flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("ip route flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set type managed >/dev/null 2>&1");
	net_run_command("rm -f " WIFI_WPA_CTRL_DIR "/" WIFI_IFACE
		" /var/run/udhcpc*.pid >/dev/null 2>&1");
	net_run_command("mkdir -p " WIFI_WPA_CTRL_DIR);

	ms = wait_for_iface_up(10000);
	if (ms < 0) {
		LOGE("wireless: ifconfig " WIFI_IFACE " up failed");
		(void)net_run_command("ifconfig " WIFI_IFACE " up >/dev/null 2>&1");
		return -1;
	}

	snprintf(cmd, sizeof(cmd),
		 "wpa_supplicant -B -i " WIFI_IFACE
		 " -c " WIFI_WPA_CONF " > " WIFI_WPA_LOG " 2>&1");
	rc = net_run_command(cmd);
	if (rc != 0) {
		LOGE("wireless: wpa_supplicant start failed rc=%d", rc);
		return -1;
	}
	usleep(200 * 1000);
	if (!process_running("wpa_supplicant")) {
		LOGE("wireless: wpa_supplicant not running after start");
		return -1;
	}

	if (wait_for_wpa_completed() != 0)
		return -1;

	net_run_command("iwconfig " WIFI_IFACE " power off >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set power_save off >/dev/null 2>&1");

	LOGI("wireless: requesting DHCP on " WIFI_IFACE);
	if (start_udhcpc_daemon(NULL) != 0) {
		LOGE("wireless: DHCP client start failed");
		return -1;
	}
	if (wait_for_ipv4(ip, sizeof(ip), UDHCPC_TIMEOUT_SEC) != 0) {
		LOGE("wireless: associated but no IP");
		return -1;
	}
	LOGI("wireless: connected ip=%s", ip);
	if (ip_out && ip_out_size > 0)
		snprintf(ip_out, ip_out_size, "%s", ip);
	return 0;
}

static void read_bssid(char *bssid, size_t bssid_size)
{
	if (!bssid || bssid_size == 0)
		return;
	bssid[0] = '\0';
	if (net_read_command_output("iw dev " WIFI_IFACE
				    " link 2>/dev/null | awk '/Connected to/{print $3; exit}'",
				    bssid, bssid_size) != 0) {
		bssid[0] = '\0';
		return;
	}
	trim_newline(bssid);
}

static int read_default_gateway(char *gw, size_t gw_size)
{
	if (!gw || gw_size == 0)
		return -1;
	gw[0] = '\0';
	if (net_read_command_output("ip route show default dev " WIFI_IFACE
				    " | awk '/via/{print $3; exit}'",
				    gw, gw_size) != 0) {
		gw[0] = '\0';
		return -1;
	}
	trim_newline(gw);
	return gw[0] ? 0 : -1;
}

static void probe_set(wireless_sta_probe_t *out, wireless_sta_health_t health,
		      const char *detail)
{
	out->health = health;
	snprintf(out->detail, sizeof(out->detail), "%s", detail ? detail : "");
}

static int arp_gateway(const char *gw)
{
	char cmd[192];
	char out[256];
	int rc;

	snprintf(cmd, sizeof(cmd),
		 "arping -b -f -c 2 -w 2 -I " WIFI_IFACE " %s 2>&1", gw);
	out[0] = '\0';
	rc = net_read_command_output(cmd, out, sizeof(out));
	flatten_output(out);
	if (rc == 0) {
		LOGI("wireless: gateway ARP ok gw=%s %s", gw, out);
		return 0;
	}
	if (rc == 127) {
		LOGW("wireless: arping not found, skip gateway check gw=%s", gw);
		return 0;
	}
	LOGW("wireless: gateway ARP no reply gw=%s rc=%d %s", gw, rc, out);
	return -1;
}

void wireless_link_probe_sta(int gateway_required, const char *expected_gw,
			     wireless_sta_probe_t *out)
{
	char wpa[64];

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	read_bssid(out->bssid, sizeof(out->bssid));
	(void)read_iface_ip(out->ip, sizeof(out->ip));
	(void)read_default_gateway(out->gateway, sizeof(out->gateway));

	if (read_wpa_state(wpa, sizeof(wpa)) != 0) {
		probe_set(out, WIRELESS_STA_FAIL_CTRL, "ctrl");
		return;
	}
	snprintf(out->wpa_state, sizeof(out->wpa_state), "%s", wpa);
	if (strcmp(wpa, "COMPLETED") != 0) {
		probe_set(out, WIRELESS_STA_FAIL_WPA, "wpa");
		return;
	}
	if (!out->ip[0] || is_link_local_ipv4(out->ip)) {
		probe_set(out, WIRELESS_STA_FAIL_ADDR, "ipv4");
		return;
	}
	if (!gateway_required) {
		probe_set(out, WIRELESS_STA_OK, "ok");
		return;
	}
	if (!is_ipv4_literal(out->gateway) ||
	    (expected_gw && expected_gw[0] &&
	     strcmp(out->gateway, expected_gw) != 0)) {
		probe_set(out, WIRELESS_STA_FAIL_ADDR, "route");
		return;
	}
	if (arp_gateway(out->gateway) != 0) {
		probe_set(out, WIRELESS_STA_FAIL_ARP, "arp");
		return;
	}
	probe_set(out, WIRELESS_STA_OK, "ok");
}

bool wireless_link_is_connected(char *ip_out, size_t ip_out_size)
{
	char ip[48] = { 0 };
	char wpa[64] = { 0 };
	char gw[48] = { 0 };
	char out[256];
	char cmd[192];
	const char *wpa_state;
	int rc;

	if (read_iface_ip(ip, sizeof(ip)) != 0) {
		LOGW("wireless: link down, " WIFI_IFACE " has no IPv4");
		return false;
	}
	if (ip_out && ip_out_size > 0)
		snprintf(ip_out, ip_out_size, "%s", ip);

	if (read_wpa_state(wpa, sizeof(wpa)) == 0 &&
	    strcmp(wpa, "COMPLETED") != 0) {
		LOGW("wireless: link down ip=%s wpa_state=%s", ip, wpa);
		return false;
	}
	wpa_state = wpa[0] ? wpa : "-";

	if (net_read_command_output("ip route show default dev " WIFI_IFACE
			    " | awk '/via/{print $3}'",
			    gw, sizeof(gw)) != 0 ||
	    gw[0] == '\0') {
		LOGI("wireless: link up ip=%s wpa=%s, no default gateway",
		     ip, wpa_state);
		return true;
	}
	trim_newline(gw);
	if (!gw[0]) {
		LOGI("wireless: link up ip=%s wpa=%s, no default gateway",
		     ip, wpa_state);
		return true;
	}

	/* Diagnostic only. A miss must not clear the address or drop the association. */
	snprintf(cmd, sizeof(cmd),
		 "arping -b -f -c 2 -w 2 -I " WIFI_IFACE " %s 2>&1", gw);
	out[0] = '\0';
	rc = net_read_command_output(cmd, out, sizeof(out));
	flatten_output(out);
	if (rc == 0) {
		LOGI("wireless: link up ip=%s wpa=%s arping -b -f -c 2 -w 2 -I "
		     WIFI_IFACE " %s rc=0 %s",
		     ip, wpa_state, gw, out);
		return true;
	}
	if (rc == 127) {
		LOGW("wireless: link up ip=%s wpa=%s gw=%s, arping not found",
		     ip, wpa_state, gw);
		return true;
	}
	LOGW("wireless: gateway ARP no reply ip=%s wpa=%s gw=%s rc=%d %s",
	     ip, wpa_state, gw, rc, out);
	return true;
}

int wireless_link_recheck_ctrl(void)
{
	char wpa[64];

	if (read_wpa_state(wpa, sizeof(wpa)) == 0)
		return 0;
	net_run_command("mkdir -p " WIFI_WPA_CTRL_DIR);
	usleep(200 * 1000);
	if (read_wpa_state(wpa, sizeof(wpa)) == 0) {
		LOGI("wireless: WPA control interface answered on recheck");
		return 0;
	}
	LOGW("wireless: WPA control interface still unavailable");
	return -1;
}

int wireless_link_repair_dhcp(const char *request_ip)
{
	int pid;
	const char *hint = NULL;

	if (request_ip && request_ip[0] && is_ipv4_literal(request_ip) &&
	    !is_link_local_ipv4(request_ip))
		hint = request_ip;

	pid = udhcpc_pid_alive();
	if (pid > 0) {
		LOGI("wireless: renew udhcpc pid=%d", pid);
		if (kill(pid, SIGUSR1) != 0) {
			LOGW("wireless: udhcpc renew failed pid=%d", pid);
			return -1;
		}
		return wait_for_ipv4(NULL, 0, DHCP_REPAIR_WAIT_SEC);
	}
	if (hint)
		LOGI("wireless: starting udhcpc -b -T 1 -A 2 -r %s", hint);
	else
		LOGI("wireless: starting udhcpc -b -T 1 -A 2");
	if (start_udhcpc_daemon(hint) != 0) {
		LOGW("wireless: udhcpc -b start failed");
		return -1;
	}
	return wait_for_ipv4(NULL, 0, DHCP_REPAIR_WAIT_SEC);
}

int wireless_link_repair_static(const char *ip, const char *netmask,
				const char *gateway)
{
	char cmd[256];
	const char *mask = (netmask && netmask[0]) ? netmask : "255.255.255.0";

	if (!is_ipv4_literal(ip) || !is_ipv4_literal(mask))
		return -1;
	if (gateway && gateway[0] && !is_ipv4_literal(gateway))
		return -1;

	stop_udhcpc();
	net_run_command("killall udhcpc >/dev/null 2>&1");
	snprintf(cmd, sizeof(cmd), "ifconfig " WIFI_IFACE " %s netmask %s up",
		 ip, mask);
	if (net_run_command(cmd) != 0) {
		LOGW("wireless: static address apply failed ip=%s", ip);
		return -1;
	}
	if (gateway && gateway[0]) {
		snprintf(cmd, sizeof(cmd),
			 "route del default dev " WIFI_IFACE " >/dev/null 2>&1; "
			 "route add default gw %s dev " WIFI_IFACE,
			 gateway);
		if (net_run_command(cmd) != 0) {
			LOGW("wireless: static route apply failed gw=%s", gateway);
			return -1;
		}
	}
	LOGI("wireless: static reapplied ip=%s mask=%s gw=%s", ip, mask,
	     (gateway && gateway[0]) ? gateway : "-");
	return 0;
}

int wireless_link_reinit_sta(void)
{
	char cmd[512];
	int rc;
	int ms;

	if (access(WIFI_WPA_CONF, F_OK) != 0) {
		LOGE("wireless: reinit skipped, missing %s", WIFI_WPA_CONF);
		return -1;
	}

	LOGI("wireless: reinit " WIFI_IFACE " and wpa_supplicant");
	net_run_command("wpa_cli -i " WIFI_IFACE " terminate >/dev/null 2>&1");
	net_run_command("killall hostapd udhcpc wpa_supplicant >/dev/null 2>&1");
	stop_udhcpc();
	stop_ap_dnsmasq();
	stop_stock_dnsmasq();
	for (ms = 0; ms < 1000; ms += 100) {
		if (!process_running("wpa_supplicant") &&
		    !process_running("hostapd") &&
		    !process_running("udhcpc"))
			break;
		usleep(100 * 1000);
	}
	if (process_running("wpa_supplicant")) {
		net_run_command("killall -9 wpa_supplicant >/dev/null 2>&1");
		usleep(500 * 1000);
	}
	ensure_usb_dnsmasq();

	net_run_command("ifconfig " WIFI_IFACE " down >/dev/null 2>&1");
	net_run_command("ip addr flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("ip route flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set type managed >/dev/null 2>&1");
	net_run_command("rm -f " WIFI_WPA_CTRL_DIR "/" WIFI_IFACE
			" /var/run/udhcpc*.pid >/dev/null 2>&1");
	net_run_command("mkdir -p " WIFI_WPA_CTRL_DIR);

	ms = wait_for_iface_up(10000);
	if (ms < 0) {
		LOGE("wireless: reinit ifconfig " WIFI_IFACE " up failed");
		(void)net_run_command("ifconfig " WIFI_IFACE " up >/dev/null 2>&1");
		return -1;
	}

	snprintf(cmd, sizeof(cmd),
		 "wpa_supplicant -B -i " WIFI_IFACE " -c " WIFI_WPA_CONF
		 " > " WIFI_WPA_LOG " 2>&1");
	rc = net_run_command(cmd);
	if (rc != 0) {
		LOGE("wireless: reinit wpa_supplicant start failed rc=%d", rc);
		return -1;
	}
	usleep(200 * 1000);
	if (!process_running("wpa_supplicant")) {
		LOGE("wireless: reinit wpa_supplicant not running");
		return -1;
	}

	net_run_command("iwconfig " WIFI_IFACE " power off >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set power_save off >/dev/null 2>&1");
	if (wait_for_wpa_completed_sec(WPA_RECONNECT_WAIT_SEC) != 0)
		LOGW("wireless: reinit wpa not COMPLETED within %ds",
		     WPA_RECONNECT_WAIT_SEC);
	return 0;
}

int wireless_link_restore_ap_addr(void)
{
	char cmd[128];

	snprintf(cmd, sizeof(cmd), "ifconfig " WIFI_IFACE " %s netmask %s",
		 AP_IP, AP_NETMASK);
	LOGI("wireless: restore AP address %s", AP_IP);
	return net_run_command(cmd);
}

int wireless_link_start_ap(const char *ssid, const char *password, int channel)
{
	char cmd[256];
	int rc;
	int ms;

	if (!ssid || ssid[0] == '\0')
		return -1;

	LOGI("wireless: starting AP ssid=%s channel=%d", ssid, channel);
	release_idle_p2p_vif();
	net_run_command("wpa_cli -i " WIFI_IFACE " terminate >/dev/null 2>&1");
	net_run_command("killall wpa_supplicant hostapd udhcpc >/dev/null 2>&1");
	stop_udhcpc();
	stop_ap_dnsmasq();
	stop_stock_dnsmasq();
	sleep(1);
	if (process_running("hostapd")) {
		net_run_command("killall -9 hostapd >/dev/null 2>&1");
		usleep(500 * 1000);
	}

	net_run_command("ifconfig " WIFI_IFACE " down >/dev/null 2>&1");
	net_run_command("ip addr flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("ip route flush dev " WIFI_IFACE " >/dev/null 2>&1");
	net_run_command("iw dev " WIFI_IFACE " set type __ap 2>/dev/null");

	ms = wait_for_iface_up(10000);
	if (ms < 0) {
		LOGE("wireless: ifconfig " WIFI_IFACE " up failed (AP)");
		(void)net_run_command("ifconfig " WIFI_IFACE " up >/dev/null 2>&1");
		return -1;
	}

	snprintf(cmd, sizeof(cmd), "ifconfig " WIFI_IFACE " %s netmask %s",
		 AP_IP, AP_NETMASK);
	rc = net_run_command(cmd);
	if (rc != 0) {
		LOGE("wireless: ifconfig AP IP failed rc=%d", rc);
		return -1;
	}

	if (write_hostapd_config(ssid, password, channel) != 0)
		return -1;
	if (write_dnsmasq_config() != 0)
		return -1;

	snprintf(cmd, sizeof(cmd), "dnsmasq -C %s", DNSMASQ_CONF);
	rc = net_run_command(cmd);
	if (rc != 0) {
		LOGE("wireless: dnsmasq start failed rc=%d", rc);
		ensure_usb_dnsmasq();
		return -1;
	}
	ensure_usb_dnsmasq();

	net_run_command("mkdir -p " HOSTAPD_CTRL);
	snprintf(cmd, sizeof(cmd), "hostapd -B %s", HOSTAPD_CONF);
	rc = net_run_command(cmd);
	if (rc != 0) {
		LOGE("wireless: hostapd start failed rc=%d", rc);
		stop_ap_dnsmasq();
		return -1;
	}
	usleep(500 * 1000);
	if (!process_running("hostapd")) {
		LOGE("wireless: hostapd not running after start");
		stop_ap_dnsmasq();
		return -1;
	}

	LOGI("wireless: AP started ssid=%s ip=%s", ssid, AP_IP);
	return 0;
}
