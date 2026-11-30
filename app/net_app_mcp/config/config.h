#ifndef NET_APP_MCP_CONFIG_H
#define NET_APP_MCP_CONFIG_H

#include <map>
#include <string>
#include <vector>

struct Config {
	std::string host = "0.0.0.0";
	int port = 12000;
	int rtp_port = 8001;
	std::string token;
	std::string base_url = "http://127.0.0.1";
	std::vector<std::string> allowed_hosts;
	int connect_timeout_ms = 250;
	int total_timeout_ms = 1200;
};

struct ConfigResult {
	bool ok = false;
	Config config;
	std::string error;
};

ConfigResult load_config(const std::map<std::string, std::string> &env);
ConfigResult load_config_from_env();

#endif
