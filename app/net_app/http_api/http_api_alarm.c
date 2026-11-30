#include "http_api_common.h"

#include <stdio.h>

char *handle_intrusion_alarm_get(void)
{
	intrusion_alarm_cfg *cfg = config_get_intrusion_alarm();
	intrusion_alarm_dto dto;

	if (!cfg)
		return create_error(EC_FAIL, "Config unavailable");
	intrusion_alarm_to_dto(cfg, &dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, intrusion_alarm_dto_fields,
					   intrusion_alarm_dto_fc));
}

char *handle_intrusion_alarm_put(const char *body, int len)
{
	intrusion_alarm_dto dto;
	intrusion_alarm_cfg updated;
	intrusion_alarm_cfg *cur = config_get_intrusion_alarm();

	if (!body || len <= 0 || !cur)
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	if (!parse_body_has_key(body, len, "region"))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	intrusion_alarm_to_dto(cur, &dto);
	if (parse_body_to_dto(body, len, &dto, intrusion_alarm_dto_fields,
			      intrusion_alarm_dto_fc) != 0 ||
	    !intrusion_alarm_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	intrusion_alarm_from_dto(&dto, &updated);
	if (config_set_intrusion_alarm(&updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	return create_response(EC_OK, "OK", NULL);
}

char *handle_high_temp_alarm_get(void)
{
	high_temp_alarm_cfg *cfg = config_get_high_temp_alarm();
	high_temp_alarm_dto dto;

	if (!cfg)
		return create_error(EC_FAIL, "Config unavailable");
	high_temp_alarm_to_dto(cfg, &dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, high_temp_alarm_dto_fields,
					   high_temp_alarm_dto_fc));
}

char *handle_high_temp_alarm_put(const char *body, int len)
{
	high_temp_alarm_dto dto;
	high_temp_alarm_cfg updated;
	high_temp_alarm_cfg *cur = config_get_high_temp_alarm();

	if (!body || len <= 0 || !cur)
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	if (!parse_body_has_key(body, len, "region"))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	high_temp_alarm_to_dto(cur, &dto);
	if (parse_body_to_dto(body, len, &dto, high_temp_alarm_dto_fields,
			      high_temp_alarm_dto_fc) != 0 ||
	    !high_temp_alarm_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	high_temp_alarm_from_dto(&dto, &updated);
	if (config_set_high_temp_alarm(&updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	return create_response(EC_OK, "OK", NULL);
}

char *handle_temp_detect_alarm_get(void)
{
	temp_detect_alarm_cfg *cfg = config_get_temp_detect_alarm();
	temp_detect_alarm_dto dto;

	if (!cfg)
		return create_error(EC_FAIL, "Config unavailable");
	temp_detect_alarm_to_dto(cfg, &dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, temp_detect_alarm_dto_fields,
					   temp_detect_alarm_dto_fc));
}

char *handle_temp_detect_alarm_put(const char *body, int len)
{
	temp_detect_alarm_dto dto;
	temp_detect_alarm_cfg updated;
	temp_detect_alarm_cfg *cur = config_get_temp_detect_alarm();

	if (!body || len <= 0 || !cur)
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	if (!parse_body_has_key(body, len, "region"))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	temp_detect_alarm_to_dto(cur, &dto);
	if (parse_body_to_dto(body, len, &dto, temp_detect_alarm_dto_fields,
			      temp_detect_alarm_dto_fc) != 0 ||
	    !temp_detect_alarm_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	temp_detect_alarm_from_dto(&dto, &updated);
	if (config_set_temp_detect_alarm(&updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	return create_response(EC_OK, "OK", NULL);
}

char *handle_alarm_trigger_get(int type)
{
	alarm_trigger_cfg *cfg;
	alarm_trigger_dto dto;

	if (!net_alarm_type_valid(type))
		return create_error(EC_INVALID_PARAM, "Invalid alarm type");
	cfg = config_get_alarm_trigger(type);
	if (!cfg)
		return create_error(EC_FAIL, "Config unavailable");
	alarm_trigger_to_dto(cfg, type, &dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, alarm_trigger_dto_fields,
					   alarm_trigger_dto_fc));
}

char *handle_alarm_trigger_put(int type, const char *body, int len)
{
	alarm_trigger_dto dto;
	alarm_trigger_cfg updated;
	alarm_trigger_cfg *cur;

	if (!net_alarm_type_valid(type))
		return create_error(EC_INVALID_PARAM, "Invalid alarm type");
	cur = config_get_alarm_trigger(type);
	if (!body || len <= 0 || !cur)
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	alarm_trigger_to_dto(cur, type, &dto);
	if (parse_body_to_dto(body, len, &dto, alarm_trigger_dto_fields,
			      alarm_trigger_dto_fc) != 0 ||
	    !alarm_trigger_dto_is_valid(&dto, type))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	if (dto.trigger_ftp_enabled &&
	    (!config_get_ftp_info() || !config_get_ftp_info()->ip[0]))
		return create_error(EC_INVALID_PARAM, "FTP target is not configured");
	if (dto.trigger_webhook_enabled) {
		int webhook_count = 0;
		webhook_info_cfg *webhooks = config_get_webhooks(&webhook_count);

		if (!webhooks || webhook_count <= 0 || !webhooks[0].url[0])
			return create_error(EC_INVALID_PARAM,
					    "Webhook target is not configured");
	}
	alarm_trigger_from_dto(&dto, &updated);
	if (config_set_alarm_trigger(type, &updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	return create_response(EC_OK, "OK", NULL);
}

char *handle_alarm_schedule_get(int type)
{
	alarm_schedule_cfg *cfg;
	alarm_schedule_dto dto;

	if (!net_alarm_type_valid(type))
		return create_error(EC_INVALID_PARAM, "Invalid alarm type");
	cfg = config_get_alarm_schedule(type);
	if (!cfg)
		return create_error(EC_FAIL, "Config unavailable");
	alarm_schedule_to_dto(cfg, &dto);
	return create_response(EC_OK, "OK",
			       cfg_to_json(&dto, alarm_schedule_dto_fields,
					   alarm_schedule_dto_fc));
}

char *handle_alarm_schedule_put(int type, const char *body, int len)
{
	alarm_schedule_dto dto;
	alarm_schedule_cfg updated;

	if (!net_alarm_type_valid(type))
		return create_error(EC_INVALID_PARAM, "Invalid alarm type");
	memset(&dto, 0, sizeof(dto));
	if (parse_body_to_dto(body, len, &dto, alarm_schedule_dto_fields,
			      alarm_schedule_dto_fc) != 0 ||
	    !alarm_schedule_dto_is_valid(&dto))
		return create_error(EC_INVALID_PARAM, "Invalid request body");
	alarm_schedule_from_dto(&dto, &updated);
	if (config_set_alarm_schedule(type, &updated) != 0)
		return create_error(EC_FAIL, "Failed to save");
	return create_response(EC_OK, "OK", NULL);
}
