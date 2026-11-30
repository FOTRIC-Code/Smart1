#include "http_api_common.h"
#include "libs/file/file_util.h"
#include "libs/json/json_util.h"
#include "libs/log/log.h"
#include "libs/network/network_manager.h"
#include "libs/upgrade/app_slot_upgrade.h"
#include "main_process/main_process.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void network_force_wlan0(char *name, size_t name_len)
{
	if (!name || name_len == 0)
		return;
	if (!name[0] || strcmp(name, NETWORK_IFACE_WLAN) != 0)
		snprintf(name, name_len, "%s", NETWORK_IFACE_WLAN);
}

static void queue_network_apply(const network_info_cfg *cfg)
{
	network_config_t apply;
	int dns_count;
	int i;

	if (!cfg)
		return;
	memset(&apply, 0, sizeof(apply));
	snprintf(apply.ifname, sizeof(apply.ifname), "%s",
		 cfg->name[0] ? cfg->name : NETWORK_IFACE_WLAN);
	snprintf(apply.ip, sizeof(apply.ip), "%s", cfg->ip);
	snprintf(apply.netmask, sizeof(apply.netmask), "%s", cfg->netmask);
	apply.dhcp = cfg->dhcp;
	if (cfg->gateway_count > 0 && cfg->gateway[0][0])
		snprintf(apply.gateway, sizeof(apply.gateway), "%s",
			 cfg->gateway[0]);
	dns_count = cfg->dns_count;
	if (dns_count > NETWORK_MAX_DNS)
		dns_count = NETWORK_MAX_DNS;
	apply.dns_count = dns_count;
	for (i = 0; i < dns_count; i++)
		snprintf(apply.dns[i], sizeof(apply.dns[i]), "%s", cfg->dns[i]);
	if (network_apply_config(&apply) != 0)
		LOGW("network apply queue failed ip=%s dhcp=%d", apply.ip,
		     apply.dhcp);
}

char *handle_system_device_info_get(void)
{
	hsi_info_cfg *hsi_info = config_get_hsi_info();
	recipe_info_cfg *recipe_info = config_get_recipe_info();
	device_info_dto device_dto;

	if (!hsi_info || !recipe_info)
		return create_error(EC_FAIL, "Config unavailable");

	device_info_from_hsi_info_to_dto(hsi_info, recipe_info, &device_dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&device_dto, device_info_dto_fields,
					   device_info_dto_fc));
}

char *handle_system_device_info_put(const char *body, int len)
{
	device_info_dto dto;
	hsi_info_cfg *hsi_info;

	memset(&dto, 0, sizeof(dto));
	if (parse_body_to_dto(body, len, &dto, device_info_dto_fields,
			      device_info_dto_fc) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid device info payload");
	if (str_contains_windows_folder_illegal_chars(dto.name))
		return create_error(EC_INVALID_PARAM,
				    "Device name contains invalid characters");

	hsi_info = config_get_hsi_info();
	if (!hsi_info)
		return create_error(EC_FAIL, "Failed to load HSI info");

	snprintf(hsi_info->name, sizeof(hsi_info->name), "%s", dto.name);

	if (config_set_hsi_info(hsi_info) != 0)
		return create_error(EC_FAIL, "Failed to save device info");

	return create_response(EC_OK, "Device info updated", NULL);
}

char *handle_system_restart(void)
{
	main_process_request_task(NET_TASK_DEVICE_RESTART);
	return create_response(EC_OK, "Restarting", NULL);
}

char *handle_system_reset(void)
{
	if (config_reset_factory_defaults() != 0)
		return create_error(EC_FAIL, "Factory reset failed");
	if (db_context_delete_files() != 0)
		LOGW("factory reset: database file delete failed");
	main_process_request_task(NET_TASK_DEVICE_RESTART);
	return create_response(EC_OK, "Device reset to factory defaults", NULL);
}

char *handle_system_upgrade(const char *filepath)
{
	app_slot_upgrade_result_t result;
	char err[128];

	memset(&result, 0, sizeof(result));
	err[0] = '\0';
	if (app_slot_upgrade_apply(filepath, &result, err, sizeof(err)) != 0)
		return create_error(EC_FAIL, err[0] ? err : "Upgrade failed");

	{
		hsi_info_cfg *cur = config_get_hsi_info();
		hsi_info_cfg next_hsi;

		if (cur) {
			next_hsi = *cur;
			snprintf(next_hsi.firmware_version,
				 sizeof(next_hsi.firmware_version), "%s",
				 result.version);
			if (result.firmware_name[0])
				snprintf(next_hsi.firmware_name,
					 sizeof(next_hsi.firmware_name), "%s",
					 result.firmware_name);
			config_set_hsi_info(&next_hsi);
		}
	}

	LOGI("Upgrade accepted, version=%s", result.version);
	main_process_request_task(NET_TASK_DEVICE_RESTART);
	return create_response(EC_OK, "Upgrade accepted", NULL);
}

char *handle_system_time_get(void)
{
	HANDLE_GET(time_info_cfg, time_info_dto, config_get_time_info,
		   time_info_to_dto, time_info_dto_fields, time_info_dto_fc);
}

char *handle_system_time_put(const char *body, int len)
{
	HANDLE_PUT_VALID_BODY(time_info_dto, time_info_cfg, config_get_time_info,
			      time_info_to_dto, time_info_from_dto,
			      config_set_time_info, time_info_dto_fields,
			      time_info_dto_fc, body, len, time_info_dto_is_valid,
			      "Time updated");
}

char *handle_system_ntp_server_get(void)
{
	HANDLE_GET(ntp_info_cfg, ntp_info_dto, config_get_ntp_server,
		   ntp_info_to_dto, ntp_info_dto_fields, ntp_info_dto_fc);
}

char *handle_system_ntp_server_put(const char *body, int len)
{
	HANDLE_PUT_VALID_BODY(ntp_info_dto, ntp_info_cfg, config_get_ntp_server,
			      ntp_info_to_dto, ntp_info_from_dto,
			      config_set_ntp_server, ntp_info_dto_fields,
			      ntp_info_dto_fc, body, len, ntp_info_dto_is_valid,
			      "NTP updated");
}

char *handle_system_networks_get(void)
{
	network_info_cfg networks[NET_MAX_NETWORKS];
	int count = 0;

	config_get_networks(networks, &count);
	return create_response(EC_OK, "OK", networks_to_json(networks, count));
}

char *handle_system_network_get(int id)
{
	network_info_cfg *net = config_get_network(id);
	network_info_dto dto;
	network_state_t state;

	if (!net)
		return create_error(EC_FAIL, "Network not found");
	network_info_to_dto(net, &dto);
	if (network_read_state(&state) == 0)
		network_dto_overlay_runtime(&dto, &state);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, network_info_dto_fields,
					   network_info_dto_fc));
}

char *handle_system_network_put(int id, const char *body, int len)
{
	network_info_dto dto;
	network_info_cfg cfg;
	network_info_cfg *cur = config_get_network(id);

	if (g_system_status.network_mode == NET_NETWORK_MODE_AP)
		return create_error(EC_NOT_SUPPORTED, "ap_ip_readonly");
	if (!cur)
		return create_error(EC_FAIL, "Network not found");
	network_info_to_dto(cur, &dto);
	if (parse_body_to_dto(body, len, &dto, network_info_dto_fields,
			      network_info_dto_fc) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid network info");
	network_force_wlan0(dto.name, sizeof(dto.name));
	if (!network_info_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid network info");
	if (!dto.dhcp && dto.ip[0]) {
		int conflict = network_check_ip_conflict(NETWORK_IFACE_WLAN,
							 dto.ip);
		if (conflict == 1)
			return create_error(EC_INVALID_PARAM,
					    "IP address conflict detected on LAN");
	}
	network_info_from_dto(&dto, &cfg);
	if (config_set_network(id, &cfg) != 0)
		return create_error(EC_FAIL, "Failed to save network");
	queue_network_apply(&cfg);
	return create_response(EC_OK, "Network updated", NULL);
}

char *handle_system_status_get(void)
{
	system_status_dto dto;

	system_status_to_dto(&dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, system_status_dto_fields,
					   system_status_dto_fc));
}

char *handle_system_port_get(void)
{
	HANDLE_GET(port_info_cfg, port_info_dto, config_get_port_info,
		   port_info_to_dto, port_info_dto_fields, port_info_dto_fc);
}

char *handle_system_port_put(const char *body, int len)
{
	HANDLE_PUT_VALID_BODY(port_info_dto, port_info_cfg, config_get_port_info,
			      port_info_to_dto, port_info_from_dto,
			      config_set_port_info, port_info_dto_fields,
			      port_info_dto_fc, body, len, port_info_dto_is_valid,
			      "Port updated");
}

char *handle_system_networks_put(const char *body, int len)
{
	network_info_cfg nets[NET_MAX_NETWORKS];
	int count = 0;
	int i;

	if (g_system_status.network_mode == NET_NETWORK_MODE_AP)
		return create_error(EC_NOT_SUPPORTED, "ap_ip_readonly");
	if (networks_from_json(body, len, nets, NET_MAX_NETWORKS, &count) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid networks payload");
	for (i = 0; i < count; ++i) {
		network_force_wlan0(nets[i].name, sizeof(nets[i].name));
		if (!nets[i].dhcp && nets[i].ip[0]) {
			int conflict = network_check_ip_conflict(
				NETWORK_IFACE_WLAN, nets[i].ip);
			if (conflict == 1)
				return create_error(EC_INVALID_PARAM,
					"IP address conflict detected on LAN");
		}
	}
	if (config_set_networks_batch(nets, count) != 0)
		return create_error(EC_FAIL, "Failed to save network settings");
	if (count > 0)
		queue_network_apply(&nets[0]);
	return create_response(EC_OK, "Networks updated", NULL);
}

char *handle_discovery_recover_dhcp(void)
{
	network_info_cfg networks[NET_MAX_NETWORKS];
	network_info_cfg cfg;
	network_info_dto dto;
	int count = 0;

	if (g_system_status.network_mode == NET_NETWORK_MODE_AP)
		return create_error(EC_NOT_SUPPORTED, "ap_ip_readonly");

	config_get_networks(networks, &count);
	if (count <= 0) {
		LOGE("recover_dhcp: no network interface in config");
		return create_error(EC_FAIL, "No network interface");
	}

	cfg = networks[0];
	network_force_wlan0(cfg.name, sizeof(cfg.name));
	LOGI("recover_dhcp: enable dhcp on id=%d name=%s (was dhcp=%d ip=%s)",
	     cfg.id, cfg.name, cfg.dhcp, cfg.ip);
	if (cfg.dhcp) {
		LOGI("recover_dhcp: already dhcp id=%d name=%s", cfg.id,
		     cfg.name);
		return create_response(EC_OK, "DHCP already enabled", NULL);
	}
	cfg.dhcp = 1;
	network_info_to_dto(&cfg, &dto);
	if (!network_info_dto_is_valid(&dto)) {
		LOGE("recover_dhcp: invalid network config id=%d name=%s",
		     cfg.id, cfg.name);
		return create_error(EC_INVALID_PARAM,
				    "Invalid network config");
	}
	if (config_set_network(cfg.id, &cfg) != 0) {
		LOGE("recover_dhcp: config_set_network(id=%d) failed", cfg.id);
		return create_error(EC_FAIL, "Failed to set DHCP");
	}
	LOGI("recover_dhcp: dhcp enabled ok id=%d name=%s", cfg.id, cfg.name);
	queue_network_apply(&cfg);
	return create_response(EC_OK, "DHCP enabled", NULL);
}
