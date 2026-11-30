#include "net_app/backend.h"

BackendResult parse_backend_response(HttpResponse response)
{
	BackendResult result;

	result.http_status = response.status;
	if (!response.transport_ok) {
		result.error_kind = response.error.find("timeout") != std::string::npos ?
			"NET_APP_TIMEOUT" : "NET_APP_UNAVAILABLE";
		result.message = response.error;
		return result;
	}
	if (response.status != 200) {
		result.error_kind = "NET_APP_HTTP_ERROR";
		result.message = "net_app returned HTTP " + std::to_string(response.status);
		return result;
	}
	Json envelope = json_parse(response.body);
	const cJSON *code = json_member(envelope.get(), "code");
	const cJSON *message = json_member(envelope.get(), "message");
	if (!envelope || !cJSON_IsObject(envelope.get()) || !cJSON_IsNumber(code)) {
		result.error_kind = "NET_APP_BACKEND_ERROR";
		result.message = "net_app returned an invalid JSON envelope";
		return result;
	}
	result.code = static_cast<long>(code->valuedouble);
	result.message = cJSON_IsString(message) ? message->valuestring : std::string();
	result.data = json_clone(json_member(envelope.get(), "data"));
	if (result.code != 0) {
		result.error_kind = "NET_APP_BACKEND_ERROR";
		return result;
	}
	result.ok = true;
	return result;
}
