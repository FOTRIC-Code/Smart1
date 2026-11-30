#include "mcp/security.h"

#include "net_app/http_client.h"

#include <algorithm>
#include <cctype>

static std::string lower(std::string value)
{
	std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return value;
}

static bool valid_authority(const std::string &authority)
{
	if (authority.empty())
		return false;
	for (unsigned char c : authority) {
		if (std::isspace(c) || c == '/' || c == '@' || c == '?' || c == '#')
			return false;
	}
	return true;
}

static std::string authority(const std::string &host, int port)
{
	std::string name = host.find(':') != std::string::npos ? "[" + host + "]" : host;
	return lower(name + ":" + std::to_string(port));
}

static bool private_ipv4(const std::string &host)
{
	unsigned parts[4] = {};
	size_t begin = 0;

	for (size_t i = 0; i < 4; ++i) {
		size_t end = host.find('.', begin);
		if ((i < 3 && end == std::string::npos) ||
		    (i == 3 && end != std::string::npos))
			return false;
		std::string item = host.substr(begin, end == std::string::npos ?
			std::string::npos : end - begin);
		if (item.empty() || item.size() > 3)
			return false;
		for (char ch : item) {
			if (ch < '0' || ch > '9')
				return false;
		}
		unsigned value = static_cast<unsigned>(std::stoul(item));
		if (value > 255)
			return false;
		parts[i] = value;
		if (end == std::string::npos)
			break;
		begin = end + 1;
	}
	if (parts[0] == 10 || parts[0] == 127)
		return true;
	if (parts[0] == 172 && parts[1] >= 16 && parts[1] <= 31)
		return true;
	if (parts[0] == 192 && parts[1] == 168)
		return true;
	return parts[0] == 169 && parts[1] == 254;
}

bool constant_time_equal(const std::string &left, const std::string &right)
{
	size_t i;
	size_t count = std::max(left.size(), right.size());
	size_t length_difference = left.size() ^ right.size();
	unsigned char content_difference = 0;

	for (i = 0; i < count; ++i) {
		unsigned char a = i < left.size() ? static_cast<unsigned char>(left[i]) : 0;
		unsigned char b = i < right.size() ? static_cast<unsigned char>(right[i]) : 0;
		content_difference |= static_cast<unsigned char>(a ^ b);
	}
	return length_difference == 0 && content_difference == 0;
}

bool bearer_token_valid(const std::string &authorization, const std::string &token)
{
	static const std::string prefix = "Bearer ";

	if (token.empty() || authorization.compare(0, prefix.size(), prefix) != 0)
		return false;
	return constant_time_equal(authorization.substr(prefix.size()), token);
}

bool host_header_allowed(const std::string &host, const std::string &listen_host,
			 int listen_port, const std::vector<std::string> &allowed_hosts)
{
	std::string normalized;
	HttpEndpoint endpoint;

	if (!valid_authority(host) || !parse_http_endpoint("http://" + host, &endpoint))
		return false;
	normalized = lower(host);
	if (constant_time_equal(normalized, authority(listen_host, listen_port)))
		return true;
	if (endpoint.port == listen_port && is_loopback_host_name(listen_host) &&
	    is_loopback_host_name(endpoint.host))
		return true;
	if (endpoint.port == listen_port &&
	    (listen_host == "0.0.0.0" || listen_host == "::") &&
	    private_ipv4(endpoint.host))
		return true;
	for (const std::string &allowed : allowed_hosts) {
		if (valid_authority(allowed) && constant_time_equal(normalized, lower(allowed)))
			return true;
	}
	return false;
}

bool origin_allowed(const std::string &origin, const std::string &listen_host,
		    int listen_port, const std::vector<std::string> &allowed_hosts)
{
	std::string normalized = lower(origin);
	size_t scheme_end = normalized.find("://");
	size_t authority_begin;
	std::string scheme;

	if (scheme_end == std::string::npos)
		return false;
	scheme = normalized.substr(0, scheme_end);
	if (scheme != "http" && scheme != "https")
		return false;
	authority_begin = scheme_end + 3;
	if (normalized.find('/', authority_begin) != std::string::npos ||
	    normalized.find('?', authority_begin) != std::string::npos ||
	    normalized.find('#', authority_begin) != std::string::npos)
		return false;
	return host_header_allowed(normalized.substr(authority_begin), listen_host,
		listen_port, allowed_hosts);
}
