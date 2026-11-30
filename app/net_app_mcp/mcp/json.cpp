#include "mcp/json.h"

#include <cmath>
#include <limits>

void JsonDeleter::operator()(cJSON *value) const
{
	cJSON_Delete(value);
}

Json json_parse(const std::string &text)
{
	return Json(cJSON_ParseWithLength(text.data(), text.size()));
}

Json json_clone(const cJSON *value)
{
	return value ? Json(cJSON_Duplicate(value, true)) : Json();
}

std::string json_print(const cJSON *value)
{
	char *printed;
	std::string result;

	if (!value)
		return "null";
	printed = cJSON_PrintUnformatted(value);
	if (!printed)
		return std::string();
	result = printed;
	cJSON_free(printed);
	return result;
}

const cJSON *json_member(const cJSON *object, const char *name)
{
	return cJSON_IsObject(object) ? cJSON_GetObjectItemCaseSensitive(object, name) : nullptr;
}

bool json_is_integer(const cJSON *value)
{
	return cJSON_IsNumber(value) && std::isfinite(value->valuedouble) &&
	       std::floor(value->valuedouble) == value->valuedouble &&
	       value->valuedouble >= std::numeric_limits<int>::min() &&
	       value->valuedouble <= std::numeric_limits<int>::max();
}
