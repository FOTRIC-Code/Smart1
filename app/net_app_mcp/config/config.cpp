#include "config/config.h"

#include "net_app/http_client.h"

#include <cstdlib>
#include <limits>

static bool parse_port(const std::string &text, int *port)
{
	char *end = nullptr;
	long value;

	if (text.empty())
		return false;
	value = std::strtol(text.c_str(), &end, 10);
	if (!end || *end != '\0' || value < 1 || value > 65535)
		return false;
	*port = static_cast<int>(value);
	return true;
}

static std::string env_value(const std::map<std::string, std::string> &env,
			     const char *name)
{
	auto it = env.find(name);
	return it == env.end() ? std::string() : it->second;
}

ConfigResult load_config(const std::map<std::string, std::string> &env)
{
	ConfigResult result;
	HttpEndpoint endpoint;
	std::string value;

	result.ok = false;
	value = env_value(env, "NET_APP_MCP_HOST");
	if (!value.empty())
		result.config.host = value;
	value = env_value(env, "NET_APP_MCP_PORT");
	if (!value.empty() && !parse_port(value, &result.config.port)) {
		result.error = "NET_APP_MCP_PORT must be an integer from 1 to 65535";
		return result;
	}
	value = env_value(env, "NET_APP_MCP_RTP_PORT");
	if (!value.empty() && !parse_port(value, &result.config.rtp_port)) {
		result.error = "NET_APP_MCP_RTP_PORT must be an integer from 1 to 65535";
		return result;
	}
	result.config.token = env_value(env, "NET_APP_MCP_TOKEN");
	value = env_value(env, "NET_APP_MCP_BASE_URL");
	if (!value.empty())
		result.config.base_url = value;
	while (!result.config.base_url.empty() && result.config.base_url.back() == '/')
		result.config.base_url.pop_back();
	if (!parse_http_endpoint(result.config.base_url, &endpoint) ||
	    !is_loopback_host_name(endpoint.host)) {
		result.error = "NET_APP_MCP_BASE_URL must be an HTTP loopback URL without a path";
		return result;
	}
	value = env_value(env, "NET_APP_MCP_ALLOWED_HOSTS");
	size_t begin = 0;
	while (begin <= value.size()) {
		size_t end = value.find(',', begin);
		std::string item = value.substr(begin, end == std::string::npos ?
			std::string::npos : end - begin);
		if (!item.empty())
			result.config.allowed_hosts.push_back(item);
		if (end == std::string::npos)
			break;
		begin = end + 1;
	}
	result.ok = true;
	return result;
}

ConfigResult load_config_from_env()
{
	static const char *names[] = {
		"NET_APP_MCP_HOST", "NET_APP_MCP_PORT", "NET_APP_MCP_RTP_PORT",
		"NET_APP_MCP_TOKEN", "NET_APP_MCP_BASE_URL", "NET_APP_MCP_ALLOWED_HOSTS"
	};
	std::map<std::string, std::string> env;

	for (const char *name : names) {
		const char *value = std::getenv(name);
		if (value)
			env[name] = value;
	}
	return load_config(env);
}
