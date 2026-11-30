#include "tools/registry.h"

#include "net_app/backend.h"
#include "net_app/http_client.h"
#include "rtp/alarm_client.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

static const char *kAlarmEventsTool = "net_app_alarm_events";
static const char *kStatusTool = "net_app_status";

const std::vector<ToolRegistry::Definition> &ToolRegistry::definitions()
{
	using P = PathArgument;
	using V = ValueArgument;
	using S = Special;
	static const std::vector<Definition> items = {
		{kStatusTool, "Return net_app, alarm stream and last device_info state; UVC readiness remains unknown.", "GET", "", P::None, V::None, S::Status, true, false},
		{"net_app_device_info", "Read device identity and firmware information.", "GET", "system/device_info", P::None, V::None, S::None, true, false},
		{"net_app_set_device_info", "Set the device name through net_app.", "PUT", "system/device_info", P::None, V::Object, S::None, true, false},
		{"net_app_restart", "Request a device restart through net_app.", "PUT", "system/device_restart", P::None, V::Object, S::None, false, true},
		{"net_app_reset", "Request a factory reset through net_app.", "PUT", "system/device_reset", P::None, V::Object, S::None, false, true},
		{"net_app_get_time", "Read device time settings.", "GET", "system/time", P::None, V::None, S::None, true, false},
		{"net_app_set_time", "Set device time settings.", "PUT", "system/time", P::None, V::Object, S::None, true, false},
		{"net_app_get_ntp_server", "Read NTP server settings.", "GET", "system/ntp_server", P::None, V::None, S::None, true, false},
		{"net_app_set_ntp_server", "Set NTP server settings.", "PUT", "system/ntp_server", P::None, V::Object, S::None, true, false},
		{"net_app_get_networks", "Read all network configurations.", "GET", "system/networks", P::None, V::None, S::None, true, false},
		{"net_app_set_networks", "Batch update network configurations.", "PUT", "system/networks", P::None, V::Array, S::None, true, false},
		{"net_app_get_network", "Read one network configuration.", "GET", "system/networks/%d", P::NetworkId, V::None, S::None, true, false},
		{"net_app_set_network", "Update one network configuration.", "PUT", "system/networks/%d", P::NetworkId, V::Object, S::None, true, false},
		{"net_app_get_port", "Read service port settings.", "GET", "system/port", P::None, V::None, S::None, true, false},
		{"net_app_set_port", "Set service port settings.", "PUT", "system/port", P::None, V::Object, S::None, true, false},
		{"net_app_get_ftp", "Read FTP settings; net_app controls password disclosure.", "GET", "system/ftp", P::None, V::None, S::None, true, false},
		{"net_app_set_ftp", "Set FTP settings.", "PUT", "system/ftp", P::None, V::Object, S::None, true, false},
		{"net_app_test_ftp", "Test an FTP configuration without persisting it.", "POST", "system/ftp/test", P::None, V::Object, S::None, false, false},
		{"net_app_get_webhook", "Read the most recently assigned webhook.", "GET", "system/webhook", P::None, V::None, S::None, true, false},
		{"net_app_set_webhook", "Set one webhook using net_app rules.", "PUT", "system/webhook", P::None, V::Object, S::None, true, false},
		{"net_app_get_webhooks", "Read configured webhooks.", "GET", "system/webhooks", P::None, V::None, S::None, true, false},
		{"net_app_set_webhooks", "Set webhooks sequentially using net_app rules.", "PUT", "system/webhooks", P::None, V::Array, S::None, true, false},
		{"net_app_get_system_status", "Read net_app system runtime status.", "GET", "system/status", P::None, V::None, S::None, true, false},
		{"net_app_get_streaming_channels", "List configured streaming channels.", "GET", "streaming/channels", P::None, V::None, S::None, true, false},
		{"net_app_get_streaming_channel", "Read one streaming channel configuration.", "GET", "streaming/channels/%d", P::StreamId, V::None, S::None, true, false},
		{"net_app_get_streaming_channel_status", "Read one streaming channel runtime status.", "GET", "streaming/channels/%d/status", P::StreamId, V::None, S::None, true, false},
		{"net_app_get_image_params", "Read image parameters for one channel.", "GET", "image/channels/%d/image_params", P::ChannelId, V::None, S::None, true, false},
		{"net_app_set_image_params", "Set image parameters for one channel.", "PUT", "image/channels/%d/image_params", P::ChannelId, V::Object, S::None, true, false},
		{"net_app_get_image_flip", "Read image flip settings for one channel.", "GET", "image/channels/%d/image_flip", P::ChannelId, V::None, S::None, true, false},
		{"net_app_set_image_flip", "Set image flip settings for one channel.", "PUT", "image/channels/%d/image_flip", P::ChannelId, V::Object, S::None, true, false},
		{"net_app_get_thermal_lens_info", "Read thermal lens information from net_app.", "GET", "thermal/lens_info", P::None, V::None, S::None, true, false},
		{"net_app_calibrate_thermal", "Run thermal calibration through net_app.", "PUT", "thermal/thermal_calibrate", P::None, V::Object, S::None, false, false},
		{"net_app_get_thermal_shutter_mode", "Read thermal shutter mode.", "GET", "thermal/thermal_shutter_mode", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_shutter_mode", "Set thermal shutter mode.", "PUT", "thermal/thermal_shutter_mode", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_shutter_time", "Read automatic shutter timing.", "GET", "thermal/thermal_shutter_time", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_shutter_time", "Set automatic shutter timing.", "PUT", "thermal/thermal_shutter_time", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_range", "Read the configured thermal measurement range.", "GET", "thermal/thermal_range", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_range", "Set the thermal measurement range.", "PUT", "thermal/thermal_range", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_params", "Read thermal measurement parameters.", "GET", "thermal/thermal_params", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_params", "Set thermal measurement parameters.", "PUT", "thermal/thermal_params", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_color_dist", "Read thermal color distribution settings.", "GET", "thermal/color_dist", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_color_dist", "Set thermal color distribution settings.", "PUT", "thermal/color_dist", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_gain", "Read thermal gain settings.", "GET", "thermal/gain", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_gain", "Set thermal gain settings.", "PUT", "thermal/gain", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_preset_palettes", "List preset thermal palettes.", "GET", "thermal/preset_palettes", P::None, V::None, S::None, true, false},
		{"net_app_get_thermal_palette", "Read the active thermal palette.", "GET", "thermal/palette", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_palette", "Set the active thermal palette.", "PUT", "thermal/palette", P::None, V::Object, S::None, true, false},
		{"net_app_get_thermal_unit", "Read the thermal display unit.", "GET", "thermal/thermal_unit", P::None, V::None, S::None, true, false},
		{"net_app_set_thermal_unit", "Set the thermal display unit.", "PUT", "thermal/thermal_unit", P::None, V::Object, S::None, true, false},
		{"net_app_get_intrusion_alarm", "Read intrusion alarm settings.", "GET", "thermal/intrusion/alarm", P::None, V::None, S::None, true, false},
		{"net_app_set_intrusion_alarm", "Set intrusion alarm settings.", "PUT", "thermal/intrusion/alarm", P::None, V::Object, S::None, true, false},
		{"net_app_get_high_temp_alarm", "Read high-temperature alarm settings.", "GET", "thermal/high_temp/alarm", P::None, V::None, S::None, true, false},
		{"net_app_set_high_temp_alarm", "Set high-temperature alarm settings.", "PUT", "thermal/high_temp/alarm", P::None, V::Object, S::None, true, false},
		{"net_app_get_temp_detect_alarm", "Read temperature-detection alarm settings.", "GET", "thermal/temp_detect/alarm", P::None, V::None, S::None, true, false},
		{"net_app_set_temp_detect_alarm", "Set temperature-detection alarm settings.", "PUT", "thermal/temp_detect/alarm", P::None, V::Object, S::None, true, false},
		{"net_app_get_alarm_trigger", "Read alarm trigger settings for one alarm type.", "GET", "alarm/triggers/%d", P::AlarmType, V::None, S::None, true, false},
		{"net_app_set_alarm_trigger", "Set alarm trigger settings for one alarm type.", "PUT", "alarm/triggers/%d", P::AlarmType, V::Object, S::None, true, false},
		{"net_app_get_alarm_schedule", "Read the schedule for one alarm type.", "GET", "alarm/schedule/%d", P::AlarmType, V::None, S::None, true, false},
		{"net_app_set_alarm_schedule", "Set the schedule for one alarm type.", "PUT", "alarm/schedule/%d", P::AlarmType, V::Object, S::None, true, false},
		{"net_app_get_storage_info", "List storage volumes.", "GET", "storage/info", P::None, V::None, S::None, true, false},
		{"net_app_set_storage_info", "Set storage volume name, attributes or recycling.", "PUT", "storage/info/%d", P::StorageId, V::Object, S::None, true, false},
		{"net_app_search_alarm_data", "Search stored alarm records with six optional integer filters.", "GET", "storage/alarm_datas", P::None, V::None, S::AlarmSearch, true, false},
		{"net_app_format_storage", "Queue storage formatting through net_app.", "POST", "storage/format", P::None, V::Object, S::None, false, true},
		{"net_app_get_format_progress", "Read storage formatting progress.", "GET", "storage/format", P::None, V::None, S::None, true, false},
		{"net_app_upgrade_device", "Admin: upload a device-local firmware file to net_app system/device_upgrade.", "POST", "system/device_upgrade", P::None, V::None, S::Upgrade, false, true},
		{kAlarmEventsTool, "Read buffered intrusion, high-temperature and temperature-detection alarms after a cursor.", "GET", "", P::None, V::None, S::AlarmEvents, true, false}
	};
	return items;
}

ToolRegistry::ToolRegistry(std::shared_ptr<HttpClient> client, HealthMonitor &health,
			   RtpAlarmClient &alarm)
	: client_(std::move(client)), health_(health), alarm_(alarm)
{
}

static void add_integer_property(cJSON *properties, const char *name,
				 double minimum, double maximum)
{
	Json property(cJSON_CreateObject());
	cJSON_AddStringToObject(property.get(), "type", "integer");
	cJSON_AddNumberToObject(property.get(), "minimum", minimum);
	if (maximum >= 0)
		cJSON_AddNumberToObject(property.get(), "maximum", maximum);
	cJSON_AddItemToObject(properties, name, property.release());
}

static void add_string_property(cJSON *properties, const char *name)
{
	Json property(cJSON_CreateObject());
	cJSON_AddStringToObject(property.get(), "type", "string");
	cJSON_AddNumberToObject(property.get(), "minLength", 1);
	cJSON_AddItemToObject(properties, name, property.release());
}

static void path_argument_info(ToolRegistry::PathArgument argument, const char **name,
			       int *minimum, int *maximum)
{
	*minimum = 0;
	*maximum = std::numeric_limits<int>::max();
	switch (argument) {
	case ToolRegistry::PathArgument::StreamId:
		*name = "stream_id";
		break;
	case ToolRegistry::PathArgument::ChannelId:
		*name = "channel_id";
		break;
	case ToolRegistry::PathArgument::NetworkId:
		*name = "id";
		break;
	case ToolRegistry::PathArgument::AlarmType:
		*name = "type";
		*minimum = 2;
		*maximum = 4;
		break;
	case ToolRegistry::PathArgument::StorageId:
		*name = "id";
		*maximum = 255;
		break;
	default:
		*name = "";
		break;
	}
}

static void add_required(cJSON *schema, const char *name)
{
	cJSON *required = cJSON_GetObjectItemCaseSensitive(schema, "required");
	if (!required) {
		Json created(cJSON_CreateArray());
		cJSON_AddItemToObject(schema, "required", created.release());
		required = cJSON_GetObjectItemCaseSensitive(schema, "required");
	}
	cJSON_AddItemToArray(required, cJSON_CreateString(name));
}
Json ToolRegistry::list() const
{
	Json tools(cJSON_CreateArray());

	for (const Definition &definition : definitions()) {
		Json tool(cJSON_CreateObject());
		Json schema(cJSON_CreateObject());
		Json properties(cJSON_CreateObject());
		Json annotations(cJSON_CreateObject());
		bool read_only = std::strcmp(definition.method, "GET") == 0;
		cJSON_AddStringToObject(tool.get(), "name", definition.name);
		cJSON_AddStringToObject(tool.get(), "description", definition.description);
		cJSON_AddStringToObject(schema.get(), "type", "object");
		if (definition.special == Special::AlarmEvents) {
			add_integer_property(properties.get(), "after_event_id", 0, -1);
			add_integer_property(properties.get(), "limit", 1, 100);
		} else if (definition.special == Special::AlarmSearch) {
			add_integer_property(properties.get(), "alarm_type", 0, 4);
			add_integer_property(properties.get(), "channel_id", 0, std::numeric_limits<int>::max());
			add_integer_property(properties.get(), "start_timestamp_us", 0, 9007199254740991.0);
			add_integer_property(properties.get(), "stop_timestamp_us", 0, 9007199254740991.0);
			add_integer_property(properties.get(), "page_no", 0, std::numeric_limits<int>::max());
			add_integer_property(properties.get(), "page_size", 0, std::numeric_limits<int>::max());
		} else if (definition.special == Special::Upgrade) {
			add_string_property(properties.get(), "file_path");
			add_required(schema.get(), "file_path");
		} else {
			if (definition.path_argument != PathArgument::None) {
				const char *name;
				int minimum;
				int maximum;
				path_argument_info(definition.path_argument, &name, &minimum, &maximum);
				add_integer_property(properties.get(), name, minimum, maximum);
				add_required(schema.get(), name);
			}
			if (definition.value_argument != ValueArgument::None) {
				Json value(cJSON_CreateObject());
				cJSON_AddStringToObject(value.get(), "type",
					definition.value_argument == ValueArgument::Array ? "array" : "object");
				cJSON_AddItemToObject(properties.get(), "value", value.release());
				add_required(schema.get(), "value");
			}
		}
		cJSON_AddItemToObject(schema.get(), "properties", properties.release());
		cJSON_AddBoolToObject(schema.get(), "additionalProperties", false);
		cJSON_AddItemToObject(tool.get(), "inputSchema", schema.release());
		cJSON_AddBoolToObject(annotations.get(), "readOnlyHint", read_only);
		cJSON_AddBoolToObject(annotations.get(), "destructiveHint", !read_only);
		cJSON_AddBoolToObject(annotations.get(), "idempotentHint", definition.idempotent);
		cJSON_AddBoolToObject(annotations.get(), "openWorldHint", false);
		cJSON_AddItemToObject(tool.get(), "annotations", annotations.release());
		cJSON_AddItemToArray(tools.get(), tool.release());
	}
	return tools;
}

ToolResult ToolRegistry::error(const std::string &kind, const std::string &message)
{
	ToolResult result;
	Json detail(cJSON_CreateObject());
	Json root(cJSON_CreateObject());

	result.is_error = true;
	cJSON_AddStringToObject(detail.get(), "kind", kind.c_str());
	cJSON_AddStringToObject(detail.get(), "message", message.c_str());
	cJSON_AddItemToObject(root.get(), "error", detail.release());
	result.structured = std::move(root);
	return result;
}

static void add_alarm_event(cJSON *events, const CursorAlarmEvent &record)
{
	const AlarmEvent &event = record.event;
	Json item(cJSON_CreateObject());
	Json alarmer(cJSON_CreateObject());
	Json source(cJSON_CreateObject());

	cJSON_AddNumberToObject(item.get(), "cursor", static_cast<double>(record.cursor));
	cJSON_AddNumberToObject(item.get(), "alarm_id", event.alarm_id);
	cJSON_AddNumberToObject(item.get(), "type", event.type);
	cJSON_AddNumberToObject(item.get(), "timestamp_us", static_cast<double>(event.timestamp_us));
	cJSON_AddStringToObject(item.get(), "message", event.message.c_str());
	cJSON_AddStringToObject(alarmer.get(), "serial_no", event.serial_no.c_str());
	cJSON_AddStringToObject(alarmer.get(), "device_name", event.device_name.c_str());
	cJSON_AddNumberToObject(alarmer.get(), "link_port", event.link_port);
	cJSON_AddStringToObject(alarmer.get(), "device_ip", event.device_ip.c_str());
	cJSON_AddItemToObject(item.get(), "alarmer", alarmer.release());
	cJSON_AddStringToObject(source.get(), "ip", event.source_ip.c_str());
	cJSON_AddNumberToObject(source.get(), "port_no", event.source_port);
	cJSON_AddNumberToObject(source.get(), "channel_id", event.channel_id);
	cJSON_AddItemToObject(item.get(), "source", source.release());
	if (event.type == 2) {
		cJSON_AddNumberToObject(item.get(), "motion_level", event.motion_level);
	} else if (event.type == 3) {
		cJSON_AddNumberToObject(item.get(), "temperature", event.temperature);
		cJSON_AddNumberToObject(item.get(), "threshold", event.threshold);
	} else if (event.type == 4) {
		cJSON_AddNumberToObject(item.get(), "temperature", event.temperature);
		cJSON_AddNumberToObject(item.get(), "baseline", event.baseline);
		cJSON_AddNumberToObject(item.get(), "slope", event.slope);
	}
	cJSON_AddItemToArray(events, item.release());
}

ToolResult ToolRegistry::alarm_events(const cJSON *arguments)
{
	uint64_t after_cursor = 0;
	int limit = 50;
	std::vector<CursorAlarmEvent> events;
	uint64_t next_cursor = 0;

	if (!cJSON_IsObject(arguments))
		return error("INVALID_ARGUMENT", "arguments must be an object");
	for (const cJSON *item = arguments->child; item; item = item->next) {
		if (!item->string || (std::strcmp(item->string, "after_event_id") != 0 &&
		    std::strcmp(item->string, "limit") != 0))
			return error("INVALID_ARGUMENT", "unsupported alarm event argument");
	}
	const cJSON *after = json_member(arguments, "after_event_id");
	const cJSON *count = json_member(arguments, "limit");
	if (after) {
		if (!json_is_integer(after) || after->valuedouble < 0)
			return error("INVALID_ARGUMENT", "after_event_id must be a non-negative integer");
		after_cursor = static_cast<uint64_t>(after->valuedouble);
	}
	if (count) {
		if (!json_is_integer(count) || count->valueint < 1 || count->valueint > 100)
			return error("INVALID_ARGUMENT", "limit must be an integer from 1 to 100");
		limit = count->valueint;
	}
	alarm_.list_events(after_cursor, static_cast<size_t>(limit), &events, &next_cursor);
	Json root(cJSON_CreateObject());
	Json event_array(cJSON_CreateArray());
	for (const CursorAlarmEvent &event : events)
		add_alarm_event(event_array.get(), event);
	cJSON_AddItemToObject(root.get(), "events", event_array.release());
	cJSON_AddNumberToObject(root.get(), "next_cursor", static_cast<double>(next_cursor));
	cJSON_AddNumberToObject(root.get(), "oldest_cursor", static_cast<double>(alarm_.oldest_cursor()));
	cJSON_AddNumberToObject(root.get(), "dropped", static_cast<double>(alarm_.dropped_events()));
	cJSON_AddItemToObject(root.get(), "stream", alarm_.status_json().release());

	ToolResult result;
	result.structured = std::move(root);
	return result;
}
static bool safe_query_integer(const cJSON *value, double maximum)
{
	return cJSON_IsNumber(value) && std::isfinite(value->valuedouble) &&
	       std::floor(value->valuedouble) == value->valuedouble &&
	       value->valuedouble >= 0 && value->valuedouble <= maximum;
}

static bool allowed_argument(const char *name, const char *path_name, bool has_value,
			     bool alarm_search)
{
	static const char *query_names[] = {
		"alarm_type", "channel_id", "start_timestamp_us",
		"stop_timestamp_us", "page_no", "page_size"
	};
	if (path_name && std::strcmp(name, path_name) == 0)
		return true;
	if (has_value && std::strcmp(name, "value") == 0)
		return true;
	if (alarm_search) {
		for (const char *query : query_names) {
			if (std::strcmp(name, query) == 0)
				return true;
		}
	}
	return false;
}

ToolResult ToolRegistry::upgrade_device(const cJSON *arguments)
{
	if (!cJSON_IsObject(arguments) || cJSON_GetArraySize(arguments) != 1)
		return error("INVALID_ARGUMENT", "upgrade requires only file_path");
	const cJSON *file_path = json_member(arguments, "file_path");
	if (!cJSON_IsString(file_path) || !file_path->valuestring[0])
		return error("INVALID_ARGUMENT", "file_path must be a non-empty string");
	if (health_.snapshot().state == HealthState::Down)
		return error("NET_APP_UNAVAILABLE", "net_app is DOWN");
	BackendResult backend = parse_backend_response(
		client_->upload_file("system/device_upgrade", file_path->valuestring));
	if (!backend.ok) {
		ToolResult result = error(backend.error_kind, backend.message);
		cJSON *detail = cJSON_GetObjectItemCaseSensitive(result.structured.get(), "error");
		cJSON_AddNumberToObject(detail, "httpStatus", backend.http_status);
		cJSON_AddNumberToObject(detail, "code", static_cast<double>(backend.code));
		if (backend.data)
			cJSON_AddItemToObject(detail, "data", backend.data.release());
		return result;
	}
	ToolResult result;
	Json root(cJSON_CreateObject());
	if (backend.data)
		cJSON_AddItemToObject(root.get(), "data", backend.data.release());
	else
		cJSON_AddNullToObject(root.get(), "data");
	result.structured = std::move(root);
	return result;
}

ToolResult ToolRegistry::call_backend(const Definition &definition, const cJSON *arguments)
{
	const char *path_name = nullptr;
	int minimum = 0;
	int maximum = 0;
	char path[256];
	std::string body;
	bool search = definition.special == Special::AlarmSearch;

	if (!cJSON_IsObject(arguments))
		return error("INVALID_ARGUMENT", "arguments must be an object");
	if (definition.path_argument != PathArgument::None)
		path_argument_info(definition.path_argument, &path_name, &minimum, &maximum);
	for (const cJSON *item = arguments->child; item; item = item->next) {
		if (!item->string || !allowed_argument(item->string, path_name,
		    definition.value_argument != ValueArgument::None, search))
			return error("INVALID_ARGUMENT", "additional or unsupported argument");
	}
	if (path_name) {
		const cJSON *value = json_member(arguments, path_name);
		if (!json_is_integer(value) || value->valueint < minimum || value->valueint > maximum)
			return error("INVALID_ARGUMENT", std::string(path_name) + " is outside the allowed integer range");
		std::snprintf(path, sizeof(path), definition.path, value->valueint);
	} else {
		std::snprintf(path, sizeof(path), "%s", definition.path);
	}
	if (definition.value_argument != ValueArgument::None) {
		const cJSON *value = json_member(arguments, "value");
		bool valid = definition.value_argument == ValueArgument::Array ?
			cJSON_IsArray(value) : cJSON_IsObject(value);
		if (!valid)
			return error("INVALID_ARGUMENT", "value is required with the declared JSON type");
		body = json_print(value);
	}
	if (search) {
		static const char *query_names[] = {
			"alarm_type", "channel_id", "start_timestamp_us",
			"stop_timestamp_us", "page_no", "page_size"
		};
		std::string query;
		for (const char *name : query_names) {
			const cJSON *value = json_member(arguments, name);
			if (!value)
				continue;
			double limit = std::strstr(name, "timestamp_us") ? 9007199254740991.0 :
				(std::strcmp(name, "alarm_type") == 0 ? 4 : std::numeric_limits<int>::max());
			if (!safe_query_integer(value, limit))
				return error("INVALID_ARGUMENT", std::string(name) + " must be a non-negative integer in range");
			char number[32];
			std::snprintf(number, sizeof(number), "%.0f", value->valuedouble);
			query += query.empty() ? "?" : "&";
			query += name;
			query += "=";
			query += number;
		}
		std::strncat(path, query.c_str(), sizeof(path) - std::strlen(path) - 1);
	}
	if (health_.snapshot().state == HealthState::Down)
		return error("NET_APP_UNAVAILABLE", "net_app is DOWN");
	BackendResult backend = parse_backend_response(client_->request(definition.method, path, body));
	if (!backend.ok) {
		ToolResult result = error(backend.error_kind, backend.message);
		cJSON *detail = cJSON_GetObjectItemCaseSensitive(result.structured.get(), "error");
		cJSON_AddNumberToObject(detail, "httpStatus", backend.http_status);
		cJSON_AddNumberToObject(detail, "code", static_cast<double>(backend.code));
		if (backend.data)
			cJSON_AddItemToObject(detail, "data", backend.data.release());
		return result;
	}
	ToolResult result;
	Json root(cJSON_CreateObject());
	if (backend.data)
		cJSON_AddItemToObject(root.get(), "data", backend.data.release());
	else
		cJSON_AddNullToObject(root.get(), "data");
	result.structured = std::move(root);
	return result;
}

ToolResult ToolRegistry::call(const std::string &name, const cJSON *arguments)
{
	const Definition *selected = nullptr;

	for (const Definition &definition : definitions()) {
		if (name == definition.name) {
			selected = &definition;
			break;
		}
	}
	if (!selected)
		return error("INVALID_ARGUMENT", "Unknown tool");
	if (selected->special == Special::AlarmEvents)
		return alarm_events(arguments);
	if (selected->special == Special::Status) {
		if (!cJSON_IsObject(arguments) || cJSON_GetArraySize(arguments) != 0)
			return error("INVALID_ARGUMENT", "status accepts no arguments");
		ToolResult result;
		result.structured = health_.status_json();
		cJSON_AddItemToObject(result.structured.get(), "alarm_stream", alarm_.status_json().release());
		return result;
	}
	if (selected->special == Special::Upgrade)
		return upgrade_device(arguments);
	return call_backend(*selected, arguments);
}
