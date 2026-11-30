#ifndef NET_APP_MCP_JSON_H
#define NET_APP_MCP_JSON_H

#include "cJSON.h"

#include <memory>
#include <string>

struct JsonDeleter {
	void operator()(cJSON *value) const;
};

using Json = std::unique_ptr<cJSON, JsonDeleter>;

Json json_parse(const std::string &text);
Json json_clone(const cJSON *value);
std::string json_print(const cJSON *value);
const cJSON *json_member(const cJSON *object, const char *name);
bool json_is_integer(const cJSON *value);

#endif
