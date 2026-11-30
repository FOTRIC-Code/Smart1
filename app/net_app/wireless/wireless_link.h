#ifndef NET_APP_WIRELESS_LINK_H
#define NET_APP_WIRELESS_LINK_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
	WIRELESS_LINK_MODE_UNKNOWN = -1,
	WIRELESS_LINK_MODE_AP = 0,
	WIRELESS_LINK_MODE_STA = 1
} wireless_link_mode_t;

typedef enum {
	WIRELESS_STA_OK = 0,
	WIRELESS_STA_FAIL_WPA,
	WIRELESS_STA_FAIL_CTRL,
	WIRELESS_STA_FAIL_ADDR,
	WIRELESS_STA_FAIL_ARP
} wireless_sta_health_t;

typedef struct {
	wireless_sta_health_t health;
	char detail[16];
	char ip[48];
	char gateway[48];
	char bssid[32];
	char wpa_state[32];
} wireless_sta_probe_t;

bool wireless_link_sta_running(void);
bool wireless_link_ap_running(void);
wireless_link_mode_t wireless_link_detect_mode(void);
/* AP address check. STA reachability is wireless_link_probe_sta(). */
bool wireless_link_is_connected(char *ip_out, size_t ip_out_size);
int wireless_link_connect(const char *ssid, const char *password,
			  char *ip_out, size_t ip_out_size);
int wireless_link_start_ap(const char *ssid, const char *password,
			   int channel);
int wireless_link_restore_ap_addr(void);

/*
 * gateway_required selects the ARP check. expected_gw empty accepts any
 * default route on wlan0; a non-empty value must be that route's gateway.
 */
void wireless_link_probe_sta(int gateway_required, const char *expected_gw,
			     wireless_sta_probe_t *out);
int wireless_link_reconnect_sta(void);
int wireless_link_recheck_ctrl(void);
int wireless_link_repair_dhcp(const char *request_ip);
int wireless_link_repair_static(const char *ip, const char *netmask,
				const char *gateway);
int wireless_link_reinit_sta(void);

#endif
