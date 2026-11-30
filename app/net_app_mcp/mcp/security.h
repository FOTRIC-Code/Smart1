#ifndef NET_APP_MCP_SECURITY_H
#define NET_APP_MCP_SECURITY_H

#include <string>
#include <vector>

bool constant_time_equal(const std::string &left, const std::string &right);
bool bearer_token_valid(const std::string &authorization, const std::string &token);
bool host_header_allowed(const std::string &host, const std::string &listen_host,
			 int listen_port, const std::vector<std::string> &allowed_hosts);
bool origin_allowed(const std::string &origin, const std::string &listen_host,
		    int listen_port, const std::vector<std::string> &allowed_hosts);

#endif
