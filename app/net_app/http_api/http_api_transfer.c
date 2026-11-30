#include "http_api_common.h"

#include "libs/ftp/ftp_client.h"
#include "main_process/main_process.h"

#include <stdio.h>

static int ftp_test_from_info(const ftp_info_t *info)
{
	ftp_conn_cfg_t conn;

	if (!info || !info->ip[0])
		return -1;
	memset(&conn, 0, sizeof(conn));
	snprintf(conn.ip, sizeof(conn.ip), "%s", info->ip);
	conn.port = info->port_no;
	snprintf(conn.user, sizeof(conn.user), "%s", info->user_name);
	snprintf(conn.pwd, sizeof(conn.pwd), "%s", info->pwd);
	conn.use_ssl = info->use_ssl;
	conn.enable_annoy = info->enable_annoy;
	return ftp_test_login(&conn);
}

char *handle_system_ftp_get(void)
{
	ftp_info_cfg *config = config_get_ftp_info();
	ftp_info_dto dto;

	if (!config)
		return create_error(EC_FAIL, "Config unavailable");
	ftp_info_to_dto(config, &dto);
	dto.pwd[0] = '\0';
	return create_response(
		EC_OK, "OK",
		cfg_to_json(&dto, ftp_info_dto_fields, ftp_info_dto_fc));
}

char *handle_system_ftp_put(const char *body, int len)
{
	ftp_info_cfg *current = config_get_ftp_info();
	ftp_info_cfg updated;
	ftp_info_dto dto;

	if (!body || len <= 0 || !current)
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	ftp_info_to_dto(current, &dto);
	if (parse_body_to_dto(body, len, &dto, ftp_info_dto_fields,
			      ftp_info_dto_fc) != 0 ||
	    !ftp_info_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid FTP config");
	if (dto.pwd[0] == '\0')
		snprintf(dto.pwd, sizeof(dto.pwd), "%s", current->pwd);
	ftp_info_from_dto(&dto, &updated);
	if (config_set_ftp_info(&updated) != 0)
		return create_error(EC_FAIL, "Failed to save FTP config");
	return create_response(EC_OK, "OK", NULL);
}

char *handle_system_ftp_test(const char *body, int len)
{
	ftp_info_cfg *current = config_get_ftp_info();
	ftp_info_dto dto;

	if (!current)
		return create_error(EC_FAIL, "Config unavailable");
	ftp_info_to_dto(current, &dto);
	if (body && len > 0 &&
	    parse_body_to_dto(body, len, &dto, ftp_info_dto_fields,
			      ftp_info_dto_fc) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid FTP config");
	if (dto.pwd[0] == '\0')
		snprintf(dto.pwd, sizeof(dto.pwd), "%s", current->pwd);
	if (!ftp_info_dto_is_valid(&dto) || ftp_test_from_info(&dto) != 0)
		return create_error(EC_FAIL, "FTP connection failed");
	dto.pwd[0] = '\0';
	return create_response(
		EC_OK, "OK",
		cfg_to_json(&dto, ftp_info_dto_fields, ftp_info_dto_fc));
}

static int webhook_url_index(const webhook_info_cfg *items, int count,
			    const char *url)
{
	int i;

	if (!items || !url || !url[0] || count <= 0)
		return -1;
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	for (i = 0; i < count; i++) {
		if (items[i].url[0] && strcmp(items[i].url, url) == 0)
			return i;
	}
	return -1;
}

static int webhook_max_id(const webhook_info_cfg *items, int count)
{
	int i;
	int max_id = 0;

	if (!items || count <= 0)
		return 0;
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	for (i = 0; i < count; i++) {
		if (items[i].id > max_id)
			max_id = items[i].id;
	}
	return max_id;
}

static int webhook_oldest_index(const webhook_info_cfg *items, int count)
{
	int i;
	int oldest = 0;

	if (!items || count <= 0)
		return -1;
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	for (i = 1; i < count; i++) {
		if (items[i].id < items[oldest].id)
			oldest = i;
	}
	return oldest;
}

static int webhook_copy_current(webhook_info_cfg *out, int *out_count)
{
	webhook_info_cfg *current;
	int count = 0;

	current = config_get_webhooks(&count);
	if (!current || !out || !out_count)
		return -1;
	if (count < 0)
		count = 0;
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	memset(out, 0, sizeof(*out) * (size_t)NET_MAX_WEBHOOKS);
	if (count > 0)
		memcpy(out, current, sizeof(*out) * (size_t)count);
	*out_count = count;
	return 0;
}

static void webhook_handoff_removed(const webhook_info_cfg *removed)
{
	int count;

	if (!removed || !removed->url[0])
		return;
	count = g_config.removed_webhook_count;
	if (count < 0)
		count = 0;
	if (count >= NET_MAX_WEBHOOKS) {
		(void)main_process_notify_webhook_removed();
		count = g_config.removed_webhook_count;
		if (count < 0)
			count = 0;
		if (count >= NET_MAX_WEBHOOKS)
			return;
	}
	memset(&g_config.removed_webhook[count], 0,
	       sizeof(g_config.removed_webhook[count]));
	snprintf(g_config.removed_webhook[count].url,
		 sizeof(g_config.removed_webhook[count].url), "%s",
		 removed->url);
	g_config.removed_webhook[count].id = removed->id;
	g_config.removed_webhook_count = count + 1;
	(void)main_process_notify_webhook_removed();
}

static int webhook_place(webhook_info_cfg *items, int *count, const char *url,
			 int id, webhook_info_cfg *removed)
{
	int i;
	int n;

	if (!items || !count || !url || !removed)
		return -1;
	n = *count;
	if (n < 0)
		n = 0;
	if (n > NET_MAX_WEBHOOKS)
		n = NET_MAX_WEBHOOKS;
	memset(removed, 0, sizeof(*removed));
	for (i = 0; i < n; i++) {
		if (items[i].url[0])
			continue;
		snprintf(items[i].url, sizeof(items[i].url), "%s", url);
		items[i].id = id;
		*count = n;
		return 0;
	}
	if (n < NET_MAX_WEBHOOKS) {
		snprintf(items[n].url, sizeof(items[n].url), "%s", url);
		items[n].id = id;
		*count = n + 1;
		return 0;
	}
	i = webhook_oldest_index(items, n);
	if (i < 0)
		return -1;
	*removed = items[i];
	snprintf(items[i].url, sizeof(items[i].url), "%s", url);
	items[i].id = id;
	*count = n;
	return 0;
}

static int webhook_apply_one(const webhook_info_cfg *incoming)
{
	webhook_info_cfg previous[NET_MAX_WEBHOOKS];
	webhook_info_cfg updated[NET_MAX_WEBHOOKS];
	webhook_info_cfg removed;
	int previous_count = 0;
	int count;
	int next_id;

	if (!incoming || !incoming->url[0])
		return -1;
	if (webhook_copy_current(previous, &previous_count) != 0)
		return -1;
	if (webhook_url_index(previous, previous_count, incoming->url) >= 0)
		return 0;

	memcpy(updated, previous, sizeof(updated));
	count = previous_count;
	next_id = webhook_max_id(previous, previous_count) + 1;
	if (webhook_place(updated, &count, incoming->url, next_id, &removed) != 0)
		return -1;
	if (config_set_webhooks(updated, count) != 0)
		return -1;
	webhook_handoff_removed(&removed);
	return 0;
}

char *handle_system_webhook_get(void)
{
	webhook_info_cfg *list;
	webhook_info_dto dto;
	int count = 0;
	int i;
	int found = -1;

	list = config_get_webhooks(&count);
	if (!list)
		return create_error(EC_FAIL, "Config unavailable");
	if (count > NET_MAX_WEBHOOKS)
		count = NET_MAX_WEBHOOKS;
	for (i = 0; i < count; i++) {
		if (!list[i].url[0] || list[i].id <= 0)
			continue;
		if (found < 0 || list[i].id > list[found].id)
			found = i;
	}
	memset(&dto, 0, sizeof(dto));
	if (found >= 0)
		webhook_info_to_dto(&list[found], &dto);
	dto.id = 0;
	return create_response(
		EC_OK, "OK",
		cfg_to_json(&dto, webhook_info_dto_fields, webhook_info_dto_fc));
}

char *handle_system_webhooks_get(void)
{
	int count = 0;
	webhook_info_cfg *list = config_get_webhooks(&count);

	if (!list)
		return create_error(EC_FAIL, "Config unavailable");
	return create_response(EC_OK, "OK", webhooks_to_json(list, count));
}

char *handle_system_webhooks_put(const char *body, int len)
{
	webhook_info_cfg incoming[NET_MAX_WEBHOOKS];
	int count = 0;
	int i;

	if (webhooks_from_json(body, len, incoming, &count) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid webhook config");
	for (i = 0; i < count; i++) {
		if (webhook_apply_one(&incoming[i]) != 0)
			return create_error(EC_FAIL, "Failed to save webhook config");
	}
	return create_response(EC_OK, "OK", NULL);
}

char *handle_system_webhook_put(const char *body, int len)
{
	webhook_info_cfg incoming;

	if (webhook_info_from_json(body, len, &incoming) != 0)
		return create_error(EC_INVALID_PARAM, "Invalid webhook config");
	if (webhook_apply_one(&incoming) != 0)
		return create_error(EC_FAIL, "Failed to save webhook config");
	return create_response(EC_OK, "OK", NULL);
}
