#include "network_manager.h"

#include "libs/log/log.h"
#include "libs/platform/command.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* Matches main_app: /var/run/udhcpc.wlan0.pid */
#define DHCP_PID_FMT "/var/run/udhcpc.%s.pid"
#define DHCP_PID_HOLLY_FMT "/var/run/udhcpc_%s.pid"

/* Long enough for mongoose to write the HTTP reply before the old address disappears. */
#define APPLY_REPLY_DELAY_US (50 * 1000)

static pthread_mutex_t apply_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t apply_cond = PTHREAD_COND_INITIALIZER;
static network_config_t *pending_cfg;
static network_config_t applying_cfg;
static int applying;
static int apply_exit;
static pthread_t apply_tid;
static int apply_started;

static int config_same(const network_config_t *a, const network_config_t *b)
{
	int i;

	if (!a || !b)
		return 0;
	if (a->dhcp != b->dhcp || a->dns_count != b->dns_count)
		return 0;
	if (strcmp(a->ifname, b->ifname) != 0 || strcmp(a->ip, b->ip) != 0 ||
	    strcmp(a->netmask, b->netmask) != 0 ||
	    strcmp(a->gateway, b->gateway) != 0)
		return 0;
	for (i = 0; i < a->dns_count && i < NETWORK_MAX_DNS; i++) {
		if (strcmp(a->dns[i], b->dns[i]) != 0)
			return 0;
	}
	return 1;
}

static int read_mac(const char *ifname, unsigned char mac[6])
{
	int fd;
	struct ifreq ifr;

	fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
	if (ioctl(fd, SIOCGIFHWADDR, &ifr) < 0) {
		close(fd);
		return -1;
	}
	memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);
	close(fd);
	return 0;
}

static int pid_alive(int pid)
{
	char proc_path[64];

	if (pid <= 1)
		return 0;
	snprintf(proc_path, sizeof(proc_path), "/proc/%d", pid);
	return access(proc_path, F_OK) == 0;
}

static void dhcp_pid_path(const char *ifname, char *path, size_t path_len)
{
	snprintf(path, path_len, DHCP_PID_FMT, ifname);
}

static int read_pid_file(const char *path)
{
	FILE *fp;
	int pid = 0;

	fp = fopen(path, "r");
	if (!fp)
		return 0;
	if (fscanf(fp, "%d", &pid) != 1)
		pid = 0;
	fclose(fp);
	return pid;
}

static int read_dhcp_pid(const char *ifname)
{
	char path[128];
	int pid;

	dhcp_pid_path(ifname, path, sizeof(path));
	pid = read_pid_file(path);
	if (pid > 1)
		return pid;
	snprintf(path, sizeof(path), DHCP_PID_HOLLY_FMT, ifname);
	return read_pid_file(path);
}

static int dhcp_running(const char *ifname)
{
	int pid = read_dhcp_pid(ifname);

	return pid > 1 && pid_alive(pid);
}

static void kill_pid_wait(int pid)
{
	int i;

	if (pid <= 1)
		return;
	LOGI("Killing udhcpc pid %d", pid);
	kill(pid, SIGTERM);
	for (i = 0; i < 20 && pid_alive(pid); i++)
		usleep(100 * 1000);
	if (pid_alive(pid)) {
		LOGW("udhcpc pid %d still alive, sending SIGKILL", pid);
		kill(pid, SIGKILL);
		for (i = 0; i < 10 && pid_alive(pid); i++)
			usleep(100 * 1000);
	}
}

static void kill_dhcp(const char *ifname)
{
	char path[128];
	int pid;

	pid = read_dhcp_pid(ifname);
	kill_pid_wait(pid);

	dhcp_pid_path(ifname, path, sizeof(path));
	unlink(path);
	snprintf(path, sizeof(path), DHCP_PID_HOLLY_FMT, ifname);
	unlink(path);

	net_run_command("killall udhcpc >/dev/null 2>&1");
	usleep(100 * 1000);
}

static int derive_gateway(const char *ip, const char *netmask, char *out,
			  size_t out_len)
{
	struct in_addr ip_a, mask_a, gw_a;
	const char *mask_s;
	uint32_t ip_h, mask_h, net, bcast, gw;

	if (!ip || !ip[0] || !out || out_len == 0)
		return -1;
	if (inet_pton(AF_INET, ip, &ip_a) != 1)
		return -1;

	mask_s = (netmask && netmask[0]) ? netmask : "255.255.255.0";
	if (inet_pton(AF_INET, mask_s, &mask_a) != 1)
		return -1;

	ip_h = ntohl(ip_a.s_addr);
	mask_h = ntohl(mask_a.s_addr);
	net = ip_h & mask_h;
	bcast = net | ~mask_h;
	gw = net + 1;

	if (gw == ip_h || gw == net || gw == bcast) {
		if (bcast > net + 1)
			gw = bcast - 1;
		else
			return -1;
		if (gw == ip_h)
			return -1;
	}

	gw_a.s_addr = htonl(gw);
	if (!inet_ntop(AF_INET, &gw_a, out, (socklen_t)out_len))
		return -1;
	return 0;
}

static void write_resolv_conf(const char *gateway,
			      const char dns[][NETWORK_STR_LEN], int count)
{
	static const char *tmp = "/tmp/resolv.conf.tmp";
	static const char *dst = "/tmp/resolv.conf";
	FILE *fp;
	int i;

	fp = fopen(tmp, "w");
	if (!fp) {
		LOGE("Cannot open %s: %s", tmp, strerror(errno));
		return;
	}

	fprintf(fp, "options timeout:1 attempts:1\n");
	if (gateway && gateway[0])
		fprintf(fp, "nameserver %s\n", gateway);
	for (i = 0; i < count; i++) {
		if (dns[i][0] && (!gateway || strcmp(dns[i], gateway) != 0))
			fprintf(fp, "nameserver %s\n", dns[i]);
	}

	if (fflush(fp) != 0) {
		LOGE("Failed to flush %s: %s", tmp, strerror(errno));
		fclose(fp);
		unlink(tmp);
		return;
	}
	fclose(fp);

	if (rename(tmp, dst) != 0) {
		LOGE("Failed to rename %s -> %s: %s", tmp, dst,
		     strerror(errno));
		unlink(tmp);
	}
}

static int apply_link_local(const char *ifname)
{
	unsigned char mac[6];
	char ll_ip[NETWORK_STR_LEN];
	char cmd[256];
	unsigned int third;
	unsigned int fourth;

	if (read_mac(ifname, mac) != 0) {
		LOGE("link-local: cannot read MAC on %s", ifname);
		return -1;
	}

	/* RFC 3927: 169.254.1.0 – 169.254.254.255 */
	third = mac[4];
	fourth = mac[5];
	if (third == 0)
		third = 1;
	if (third == 255)
		third = 254;
	if (fourth == 0)
		fourth = 1;
	if (fourth == 255)
		fourth = 254;

	snprintf(ll_ip, sizeof(ll_ip), "169.254.%u.%u", third, fourth);
	snprintf(cmd, sizeof(cmd), "ifconfig %s %s netmask 255.255.0.0 up",
		 ifname, ll_ip);
	if (net_run_command(cmd) != 0) {
		LOGE("Failed to set link-local on %s", ifname);
		return -1;
	}

	LOGW("DHCP failed on %s, fallback to link-local %s", ifname, ll_ip);
	return 0;
}

/*
 * Tell peers that this interface now owns ip.  This is best-effort: the
 * address is already configured, so a missing arping binary or a transient
 * Wi-Fi failure must not make applying the static configuration fail.
 */
static void announce_ipv4_address(const char *ifname, const char *ip)
{
	char cmd[256];
	int rc;

	if (!ifname || !ifname[0] || !ip || !ip[0])
		return;

	snprintf(cmd, sizeof(cmd),
		 "arping -U -b -I %s -c 3 %s >/dev/null 2>&1", ifname, ip);
	rc = net_run_command(cmd);
	if (rc != 0)
		LOGW("Failed to announce IPv4 address %s on %s rc=%d", ip,
		     ifname, rc);
	else
		LOGI("Announced IPv4 address %s on %s", ip, ifname);
}

static int apply_static(const network_config_t *cfg)
{
	char cmd[256];
	network_config_t local;
	const network_config_t *use = cfg;
	const char *mask;

	if (!cfg || cfg->ip[0] == '\0') {
		LOGE("Static apply skipped: empty IP on %s",
		     cfg ? cfg->ifname : "?");
		return -1;
	}

	if (!cfg->gateway[0]) {
		local = *cfg;
		if (derive_gateway(local.ip, local.netmask, local.gateway,
				   sizeof(local.gateway)) == 0) {
			LOGW("Static empty gateway on %s, derived gw=%s from ip=%s",
			     local.ifname, local.gateway, local.ip);
			use = &local;
		} else {
			LOGW("Static empty gateway on %s and derive failed (ip=%s)",
			     cfg->ifname, cfg->ip);
		}
	}

	mask = use->netmask[0] ? use->netmask : "255.255.255.0";
	snprintf(cmd, sizeof(cmd), "ifconfig %s %s netmask %s up", use->ifname,
		 use->ip, mask);
	if (net_run_command(cmd) != 0) {
		LOGE("Failed to set IP on %s", use->ifname);
		return -1;
	}

	announce_ipv4_address(use->ifname, use->ip);

	if (use->gateway[0]) {
		snprintf(cmd, sizeof(cmd),
			 "route del default dev %s >/dev/null 2>&1; "
			 "route add default gw %s dev %s",
			 use->ifname, use->gateway, use->ifname);
		net_run_command(cmd);
	}

	write_resolv_conf(use->gateway, use->dns, use->dns_count);
	LOGI("Static config applied on %s: ip=%s gw=%s", use->ifname, use->ip,
	     use->gateway[0] ? use->gateway : "<none>");
	return 0;
}

static int apply_dhcp(const network_config_t *cfg)
{
	char cmd[256];
	int ret;

	snprintf(cmd, sizeof(cmd), "ifconfig %s up", cfg->ifname);
	net_run_command(cmd);

	/*
	 * Foreground only: -n exits on failure. -q exits after a lease.
	 * -t 4 -T 3 ≈ 12s; the apply worker is off the HTTP thread.
	 */
	snprintf(cmd, sizeof(cmd),
		 "udhcpc -i %s -p " DHCP_PID_FMT
		 " -t 4 -T 3 -A 3 -n -q"
		 " -x hostname:$(hostname)",
		 cfg->ifname, cfg->ifname);
	ret = net_run_command(cmd);

	if (ret == 0) {
		if (cfg->dns_count > 0)
			write_resolv_conf(cfg->gateway, cfg->dns,
					  cfg->dns_count);
		/* Keep the lease alive the same way main_app does. */
		snprintf(cmd, sizeof(cmd),
			 "udhcpc -i %s -b -p " DHCP_PID_FMT
			 " >/dev/null 2>&1",
			 cfg->ifname, cfg->ifname);
		net_run_command(cmd);
		LOGI("DHCP applied on %s", cfg->ifname);
		return 0;
	}

	if (cfg->ip[0]) {
		LOGW("DHCP failed on %s, fallback to static ip=%s",
		     cfg->ifname, cfg->ip);
		return apply_static(cfg);
	}

	return apply_link_local(cfg->ifname);
}

static void fill_ifname(char *dst, size_t dst_len, const char *ifname)
{
	snprintf(dst, dst_len, "%s",
		 (ifname && ifname[0]) ? ifname : NETWORK_IFACE_WLAN);
}

static int static_already_applied(const network_config_t *cfg)
{
	network_iface_t live;
	const char *mask;

	if (!cfg || cfg->dhcp || !cfg->ip[0])
		return 0;
	if (network_read_iface(cfg->ifname, &live) != 0 || !live.ip[0])
		return 0;
	if (strcmp(live.ip, cfg->ip) != 0)
		return 0;
	mask = cfg->netmask[0] ? cfg->netmask : "255.255.255.0";
	if (live.netmask[0] && strcmp(live.netmask, mask) != 0)
		return 0;
	if (cfg->gateway[0] &&
	    (!live.has_gateway || strcmp(live.gateway, cfg->gateway) != 0))
		return 0;
	return 1;
}

static int do_apply(const network_config_t *cfg)
{
	network_config_t local;

	if (!cfg)
		return -1;

	local = *cfg;
	fill_ifname(local.ifname, sizeof(local.ifname), cfg->ifname);
	if (local.ifname[0] == '\0')
		return -1;

	if (!local.dhcp && static_already_applied(&local)) {
		write_resolv_conf(local.gateway, local.dns, local.dns_count);
		LOGI("Static already applied on %s ip=%s", local.ifname, local.ip);
		return 0;
	}
	if (local.dhcp && dhcp_running(local.ifname)) {
		if (local.dns_count > 0)
			write_resolv_conf(local.gateway, local.dns, local.dns_count);
		LOGI("DHCP already running on %s, keep client", local.ifname);
		return 0;
	}

	kill_dhcp(local.ifname);

	if (local.dhcp)
		return apply_dhcp(&local);

	if (local.ip[0] == '\0') {
		LOGE("Static config with empty IP on %s, rejected",
		     local.ifname);
		return -1;
	}

	return apply_static(&local);
}

static void *apply_worker(void *arg)
{
	(void)arg;

	pthread_mutex_lock(&apply_lock);
	while (!apply_exit) {
		while (!apply_exit && !pending_cfg)
			pthread_cond_wait(&apply_cond, &apply_lock);

		if (apply_exit)
			break;

		{
			network_config_t *cfg = pending_cfg;

			pending_cfg = NULL;
			if (cfg) {
				applying_cfg = *cfg;
				applying = 1;
			}
			pthread_mutex_unlock(&apply_lock);

			if (cfg) {
				/*
				 * reply_json only buffers. write_conn runs after the
				 * handler returns, still inside this poll. Wait that out
				 * before removing the address the response is using.
				 */
				usleep(APPLY_REPLY_DELAY_US);
				do_apply(cfg);
				free(cfg);
			}

			pthread_mutex_lock(&apply_lock);
			applying = 0;
		}
	}
	pthread_mutex_unlock(&apply_lock);
	return NULL;
}

static int ensure_apply_worker(void)
{
	if (apply_started)
		return 0;

	apply_exit = 0;
	if (pthread_create(&apply_tid, NULL, apply_worker, NULL) != 0) {
		LOGE("Failed to create network apply worker");
		return -1;
	}
	apply_started = 1;
	LOGI("network apply worker started");
	return 0;
}

int network_apply_config(const network_config_t *cfg)
{
	network_config_t *copy;

	if (!cfg)
		return -1;

	copy = malloc(sizeof(*copy));
	if (!copy)
		return do_apply(cfg);
	memcpy(copy, cfg, sizeof(*copy));
	fill_ifname(copy->ifname, sizeof(copy->ifname), cfg->ifname);

	if (ensure_apply_worker() != 0) {
		int ret = do_apply(copy);

		free(copy);
		return ret;
	}

	pthread_mutex_lock(&apply_lock);
	if ((pending_cfg && config_same(pending_cfg, copy)) ||
	    (applying && !pending_cfg && config_same(&applying_cfg, copy))) {
		pthread_mutex_unlock(&apply_lock);
		free(copy);
		return 0;
	}
	free(pending_cfg);
	pending_cfg = copy;
	pthread_cond_signal(&apply_cond);
	pthread_mutex_unlock(&apply_lock);
	return 0;
}

int network_read_mac(const char *ifname, char *mac_buf, int buf_len)
{
	unsigned char mac[6];

	if (!ifname || !mac_buf || buf_len < 18)
		return -1;
	if (read_mac(ifname, mac) != 0)
		return -1;
	snprintf(mac_buf, (size_t)buf_len, "%02X:%02X:%02X:%02X:%02X:%02X",
		 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	return 0;
}

static void copy_in_addr(char *dst, size_t size, const struct sockaddr *sa)
{
	const struct sockaddr_in *in = (const struct sockaddr_in *)sa;

	if (!dst || size == 0 || !sa)
		return;
	if (!inet_ntop(AF_INET, &in->sin_addr, dst, (socklen_t)size))
		dst[0] = '\0';
}

static void read_gateway(network_iface_t *iface)
{
	FILE *fp = fopen("/proc/net/route", "r");
	char line[256];

	if (!fp)
		return;

	if (!fgets(line, sizeof(line), fp)) {
		fclose(fp);
		return;
	}

	while (fgets(line, sizeof(line), fp)) {
		char name[64];
		unsigned long dest, gw;
		struct in_addr addr;

		if (sscanf(line, "%63s %lx %lx", name, &dest, &gw) != 3)
			continue;
		if (dest != 0 || gw == 0 || strcmp(name, iface->name) != 0)
			continue;
		addr.s_addr = (in_addr_t)gw;
		if (inet_ntop(AF_INET, &addr, iface->gateway,
			      sizeof(iface->gateway)))
			iface->has_gateway = 1;
		break;
	}
	fclose(fp);
}

static void read_dns(network_state_t *state)
{
	FILE *fp = fopen("/etc/resolv.conf", "r");
	char line[256];

	if (!fp)
		return;

	while (fgets(line, sizeof(line), fp) &&
	       state->dns_count < NETWORK_MAX_DNS) {
		char ns[NETWORK_STR_LEN];

		if (sscanf(line, "nameserver %63s", ns) != 1)
			continue;
		strncpy(state->dns[state->dns_count].server, ns,
			NETWORK_STR_LEN - 1);
		state->dns_count++;
	}
	fclose(fp);
}

int network_read_state(network_state_t *state)
{
	struct ifaddrs *ifaddr, *ifa;
	int cnt = 0;

	if (!state)
		return -1;
	memset(state, 0, sizeof(*state));

	if (getifaddrs(&ifaddr) == -1)
		return -1;

	for (ifa = ifaddr; ifa && cnt < NETWORK_MAX_IFACES; ifa = ifa->ifa_next) {
		network_iface_t *n;

		if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
			continue;
		if (ifa->ifa_flags & IFF_LOOPBACK)
			continue;
		if (strchr(ifa->ifa_name, ':'))
			continue;

		n = &state->ifaces[cnt];
		n->id = cnt + 1;
		strncpy(n->name, ifa->ifa_name, NETWORK_STR_LEN - 1);
		copy_in_addr(n->ip, sizeof(n->ip), ifa->ifa_addr);
		if (ifa->ifa_netmask)
			copy_in_addr(n->netmask, sizeof(n->netmask),
				     ifa->ifa_netmask);
		if ((ifa->ifa_flags & IFF_UP) && (ifa->ifa_flags & IFF_RUNNING))
			n->carrier = 1;
		read_gateway(n);
		cnt++;
	}
	freeifaddrs(ifaddr);
	state->iface_count = cnt;

	read_dns(state);

	if (cnt == 0) {
		LOGW("No network interfaces found");
		return -1;
	}
	return 0;
}

int network_read_iface(const char *ifname, network_iface_t *out)
{
	struct ifaddrs *list = NULL;
	struct ifaddrs *ifa;
	int found = 0;

	if (!ifname || !out)
		return -1;

	memset(out, 0, sizeof(*out));
	if (getifaddrs(&list) != 0)
		return -1;

	for (ifa = list; ifa; ifa = ifa->ifa_next) {
		if (!ifa->ifa_name || strcmp(ifa->ifa_name, ifname) != 0)
			continue;

		found = 1;
		if ((ifa->ifa_flags & IFF_UP) && (ifa->ifa_flags & IFF_RUNNING))
			out->carrier = 1;

		if (out->ip[0] || !ifa->ifa_addr ||
		    ifa->ifa_addr->sa_family != AF_INET)
			continue;

		copy_in_addr(out->ip, sizeof(out->ip), ifa->ifa_addr);
		if (ifa->ifa_netmask)
			copy_in_addr(out->netmask, sizeof(out->netmask),
				     ifa->ifa_netmask);
	}
	freeifaddrs(list);

	if (!found)
		return -1;
	strncpy(out->name, ifname, NETWORK_STR_LEN - 1);
	read_gateway(out);
	return 0;
}

int network_check_ip_conflict(const char *ifname, const char *ip)
{
	char cmd[256];
	int rc;
	const char *iface = (ifname && ifname[0]) ? ifname : NETWORK_IFACE_WLAN;

	if (!ip || !ip[0])
		return -1;

	snprintf(cmd, sizeof(cmd),
		 "arping -D -I %s -c 2 -w 3 %s >/dev/null 2>&1", iface, ip);
	LOGI("IP conflict check: %s", cmd);

	rc = net_run_command(cmd);
	if (rc < 0) {
		LOGW("arping exec failed, allow setting");
		return -1;
	}

	if (rc == 1) {
		LOGW("IP conflict detected: %s is already in use on %s", ip,
		     iface);
		return 1;
	}
	return 0;
}

void network_init(const network_config_t *configs, int config_count)
{
	int i;

	LOGI("network_init: %d saved configs", config_count);

	if (!configs || config_count <= 0) {
		LOGI("network_init: no saved config, leave existing network state unchanged");
		return;
	}

	ensure_apply_worker();

	for (i = 0; i < config_count; i++) {
		network_config_t cfg = configs[i];

		fill_ifname(cfg.ifname, sizeof(cfg.ifname), configs[i].ifname);
		if (cfg.ifname[0] == '\0')
			continue;
		if (cfg.dhcp && dhcp_running(cfg.ifname)) {
			LOGI("network_init: DHCP already running on %s, keep boot client",
			     cfg.ifname);
			continue;
		}

		if (!cfg.dhcp && cfg.ip[0]) {
			int conflict = network_check_ip_conflict(cfg.ifname,
								 cfg.ip);

			if (conflict == 1) {
				LOGW("network_init: IP conflict on %s ip=%s, "
				     "fallback to DHCP/link-local",
				     cfg.ifname, cfg.ip);
				cfg.dhcp = 1;
				cfg.ip[0] = '\0';
				do_apply(&cfg);
				continue;
			}
		}

		do_apply(&cfg);
	}
}

void network_uninit(void)
{
	if (!apply_started)
		return;

	pthread_mutex_lock(&apply_lock);
	apply_exit = 1;
	free(pending_cfg);
	pending_cfg = NULL;
	pthread_cond_signal(&apply_cond);
	pthread_mutex_unlock(&apply_lock);

	pthread_join(apply_tid, NULL);
	apply_started = 0;
	LOGI("network apply worker stopped");
}
